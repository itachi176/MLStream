/*
 * Multi-object tracker (ByteTrack, SORT, IOU), see mltrackercore.h.
 *
 * Kalman filter: the state is (position, velocity) for each of centre x,
 * centre y, width and height. With a diagonal process/measurement noise (as
 * in SORT/DeepSORT/ByteTrack) the four dimensions are independent, so the
 * filter is four 2x2 filters. Noise scales with the box size (x and width
 * with the width, y and height with the height).
 *
 * Matching is greedy by IoU (highest first) above a threshold, per model
 * (component id) and class.
 * With the few dozen objects per frame of a camera this is close to the
 * optimal assignment and far simpler.
 */
#include "mltrackercore.h"

#include <math.h>
#include <string.h>

#define STD_POS (1.0f / 20.0f)
#define STD_VEL (1.0f / 160.0f)

typedef enum {
  TRACK_TENTATIVE,              /* not confirmed yet: no id */
  TRACK_ACTIVE,                 /* confirmed, matched recently */
  TRACK_LOST,                   /* confirmed, unmatched for a few frames */
} TrackState;

typedef struct {
  gfloat x, v;                  /* position, velocity */
  gfloat p00, p01, p11;         /* covariance (symmetric) */
} Kf1;

/* What the detections of a track said it is. */
typedef struct {
  gint class_id;
  gfloat sum;                   /* of their scores */
  gchar label[ML_MAX_LABEL_SIZE];
} Vote;
#define MAX_VOTES 4

typedef struct {
  Kf1 kf[4];                    /* cx, cy, w, h */
  TrackState state;
  guint64 id;
  guint hits;                   /* consecutive matched frames */
  guint since_update;           /* frames since the last match */
  gfloat score;
  gint class_id;
  gint component_id;
  gchar label[ML_MAX_LABEL_SIZE];
  Vote votes[MAX_VOTES];        /* class_agnostic */
  guint n_votes;
  gboolean matched;             /* scratch, current frame */
  gboolean looked;              /* the same: its model saw this frame */
} Track;

typedef struct {
  GPtrArray *tracks;            /* Track* */
  guint64 next_id;
} Source;

struct _MLTrackerCore {
  MLTrackerParams p;
  GHashTable *sources;          /* source_id -> Source* */
  GArray *pairs;                /* scratch */
};

typedef struct {
  gfloat iou;
  guint t, d;
} Pair;

void
ml_tracker_params_init (MLTrackerParams *p)
{
  /* Ultralytics' ByteTrack defaults (bytetrack.yaml); the low round needs
   * the detector threshold below high_thresh to have anything to work on */
  p->algorithm = ML_TRACKER_BYTETRACK;
  p->high_thresh = 0.25f;
  p->low_thresh = 0.1f;
  p->new_track_thresh = 0.25f;
  p->match_iou = 0.2f;
  p->low_match_iou = 0.5f;
  p->tentative_match_iou = 0.3f;
  p->max_age = 30;
  p->min_hits = 2;
  p->class_agnostic = FALSE;
}

gfloat
ml_rect_iou (const MLRect *a, const MLRect *b)
{
  gfloat x0 = MAX (a->left, b->left), y0 = MAX (a->top, b->top);
  gfloat x1 = MIN (a->left + a->width, b->left + b->width);
  gfloat y1 = MIN (a->top + a->height, b->top + b->height);
  gfloat inter, uni;

  if (x1 <= x0 || y1 <= y0)
    return 0.0f;
  inter = (x1 - x0) * (y1 - y0);
  uni = a->width * a->height + b->width * b->height - inter;
  return uni > 0.0f ? inter / uni : 0.0f;
}

/* ---- Kalman filter -------------------------------------------------------- */

static void
kf_init (Kf1 *k, gfloat z, gfloat scale)
{
  gfloat sp = 2.0f * STD_POS * scale, sv = 10.0f * STD_VEL * scale;
  k->x = z;
  k->v = 0.0f;
  k->p00 = sp * sp;
  k->p01 = 0.0f;
  k->p11 = sv * sv;
}

static void
kf_predict (Kf1 *k, gfloat scale)
{
  gfloat qp = STD_POS * scale, qv = STD_VEL * scale;
  /* F = [1 1; 0 1]: P = F P F' + Q */
  k->x += k->v;
  k->p00 += 2.0f * k->p01 + k->p11 + qp * qp;
  k->p01 += k->p11;
  k->p11 += qv * qv;
}

static void
kf_update (Kf1 *k, gfloat z, gfloat scale)
{
  gfloat r = STD_POS * scale, s = k->p00 + r * r;
  gfloat k0 = k->p00 / s, k1 = k->p01 / s, y = z - k->x;
  gfloat p00 = k->p00, p01 = k->p01;

  k->x += k0 * y;
  k->v += k1 * y;
  k->p00 = (1.0f - k0) * p00;
  k->p01 = (1.0f - k0) * p01;
  k->p11 -= k1 * p01;
}

static MLRect
track_rect (const Track *t)
{
  gfloat w = MAX (t->kf[2].x, 1.0f), h = MAX (t->kf[3].x, 1.0f);
  MLRect r = { t->kf[0].x - w / 2.0f, t->kf[1].x - h / 2.0f, w, h };
  return r;
}

static void
track_predict (Track *t)
{
  gfloat w = MAX (t->kf[2].x, 1.0f), h = MAX (t->kf[3].x, 1.0f);

  /* a box that was shrinking would collapse while unmatched */
  if (t->kf[2].x + t->kf[2].v <= 1.0f)
    t->kf[2].v = 0.0f;
  if (t->kf[3].x + t->kf[3].v <= 1.0f)
    t->kf[3].v = 0.0f;
  kf_predict (&t->kf[0], w);
  kf_predict (&t->kf[1], h);
  kf_predict (&t->kf[2], w);
  kf_predict (&t->kf[3], h);
}

/* A van is a car on one image and a truck on the next: what it was most. */
static void
track_vote (Track *t, const MLTrackerDet *d)
{
  guint i, best = 0;

  for (i = 0; i < t->n_votes && t->votes[i].class_id != d->class_id; i++);
  if (i == MAX_VOTES)           /* no room: the least likely one goes */
    for (guint k = i = 0; k < MAX_VOTES; k++)
      if (t->votes[k].sum < t->votes[i].sum)
        i = k;
  if (i == t->n_votes || t->votes[i].class_id != d->class_id) {
    t->votes[i] = (Vote) { .class_id = d->class_id };
    t->n_votes = MAX (t->n_votes, i + 1);
  }
  t->votes[i].sum += d->score;
  g_strlcpy (t->votes[i].label, d->label ? d->label : "",
      sizeof (t->votes[i].label));
  for (guint k = 1; k < t->n_votes; k++)
    if (t->votes[k].sum > t->votes[best].sum)
      best = k;
  t->class_id = t->votes[best].class_id;
  g_strlcpy (t->label, t->votes[best].label, sizeof (t->label));
}

static void
track_take_det (Track *t, const MLTrackerDet *d, gboolean class_agnostic)
{
  t->score = d->score;
  t->component_id = d->component_id;
  if (class_agnostic) {
    track_vote (t, d);
    return;
  }
  t->class_id = d->class_id;
  g_strlcpy (t->label, d->label ? d->label : "", sizeof (t->label));
}

static void
track_update (Track *t, const MLTrackerDet *d, const MLTrackerParams *p)
{
  gfloat w = MAX (d->rect.width, 1.0f), h = MAX (d->rect.height, 1.0f);

  if (p->algorithm == ML_TRACKER_IOU) { /* the box is the detection */
    t->kf[0].x = d->rect.left + d->rect.width / 2.0f;
    t->kf[1].x = d->rect.top + d->rect.height / 2.0f;
    t->kf[2].x = d->rect.width;
    t->kf[3].x = d->rect.height;
    goto done;
  }
  kf_update (&t->kf[0], d->rect.left + d->rect.width / 2.0f, w);
  kf_update (&t->kf[1], d->rect.top + d->rect.height / 2.0f, h);
  kf_update (&t->kf[2], d->rect.width, w);
  kf_update (&t->kf[3], d->rect.height, h);
done:
  track_take_det (t, d, p->class_agnostic);
  t->since_update = 0;
  t->hits++;
  t->matched = TRUE;
}

static Track *
track_new (const MLTrackerDet *d, const MLTrackerParams *p)
{
  Track *t = g_new0 (Track, 1);
  gfloat w = MAX (d->rect.width, 1.0f), h = MAX (d->rect.height, 1.0f);

  kf_init (&t->kf[0], d->rect.left + d->rect.width / 2.0f, w);
  kf_init (&t->kf[1], d->rect.top + d->rect.height / 2.0f, h);
  kf_init (&t->kf[2], d->rect.width, w);
  kf_init (&t->kf[3], d->rect.height, h);
  track_take_det (t, d, p->class_agnostic);
  t->state = TRACK_TENTATIVE;
  t->id = ML_UNTRACKED_OBJECT_ID;
  t->hits = 1;
  t->matched = TRUE;
  return t;
}

/* ---- sources -------------------------------------------------------------- */

static void
source_free (gpointer p)
{
  Source *s = p;
  g_ptr_array_unref (s->tracks);
  g_free (s);
}

static Source *
get_source (MLTrackerCore *core, guint source_id)
{
  Source *s = g_hash_table_lookup (core->sources, GUINT_TO_POINTER (source_id));
  if (!s) {
    s = g_new0 (Source, 1);
    s->tracks = g_ptr_array_new_with_free_func (g_free);
    s->next_id = 1;
    g_hash_table_insert (core->sources, GUINT_TO_POINTER (source_id), s);
  }
  return s;
}

MLTrackerCore *
ml_tracker_core_new (const MLTrackerParams *params)
{
  MLTrackerCore *core = g_new0 (MLTrackerCore, 1);

  if (params)
    core->p = *params;
  else
    ml_tracker_params_init (&core->p);
  core->sources = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      source_free);
  core->pairs = g_array_new (FALSE, FALSE, sizeof (Pair));
  return core;
}

void
ml_tracker_core_free (MLTrackerCore *core)
{
  if (!core)
    return;
  g_hash_table_destroy (core->sources);
  g_array_unref (core->pairs);
  g_free (core);
}

void
ml_tracker_core_reset_source (MLTrackerCore *core, guint source_id)
{
  g_hash_table_remove (core->sources, GUINT_TO_POINTER (source_id));
}

void
ml_tracker_core_reset (MLTrackerCore *core)
{
  g_hash_table_remove_all (core->sources);
}

guint
ml_tracker_core_num_tracks (MLTrackerCore *core, guint source_id)
{
  Source *s = g_hash_table_lookup (core->sources, GUINT_TO_POINTER (source_id));
  return s ? s->tracks->len : 0;
}

/* ---- matching ------------------------------------------------------------- */

static gint
pair_cmp (gconstpointer a, gconstpointer b)
{
  gfloat x = ((const Pair *) a)->iou, y = ((const Pair *) b)->iou;
  return x < y ? 1 : x > y ? -1 : 0;
}

typedef gboolean (*TrackFilter) (const Track *t);

static gboolean
is_confirmed (const Track *t)
{
  return t->state != TRACK_TENTATIVE;
}

static gboolean
is_active (const Track *t)
{
  return t->state == TRACK_ACTIVE;
}

static gboolean
is_tentative (const Track *t)
{
  return t->state == TRACK_TENTATIVE;
}

static gboolean
is_any (const Track *t)
{
  (void) t;
  return TRUE;
}

/* Of a weak detection the score counts only as less than the high one. */
static gfloat
rank (const MLTrackerCore *core, const MLTrackerDet *d)
{
  return d->weak && d->score >= core->p.high_thresh ?
      nextafterf (core->p.high_thresh, 0.0f) : d->score;
}

/* Greedy IoU matching of unmatched tracks (passing `filter`) with unmatched
 * detections whose score is in [min_score, max_score). */
static void
match_round (MLTrackerCore *core, Source *src, const MLTrackerDet *dets,
    guint n, gint *det_track, TrackFilter filter, gfloat min_score,
    gfloat max_score, gfloat min_iou)
{
  GArray *pairs = core->pairs;

  g_array_set_size (pairs, 0);
  for (guint ti = 0; ti < src->tracks->len; ti++) {
    Track *t = g_ptr_array_index (src->tracks, ti);
    MLRect tr;
    if (t->matched || !filter (t))
      continue;
    tr = track_rect (t);
    for (guint di = 0; di < n; di++) {
      Pair p;
      if (det_track[di] >= 0 || rank (core, &dets[di]) < min_score ||
          rank (core, &dets[di]) >= max_score)
        continue;
      /* each model numbers its classes on its own: never across models */
      if (dets[di].component_id != t->component_id)
        continue;
      if (!core->p.class_agnostic && dets[di].class_id != t->class_id)
        continue;
      p.iou = ml_rect_iou (&tr, &dets[di].rect);
      if (p.iou < min_iou)
        continue;
      p.t = ti;
      p.d = di;
      g_array_append_val (pairs, p);
    }
  }
  g_array_sort (pairs, pair_cmp);
  for (guint i = 0; i < pairs->len; i++) {
    Pair *p = &g_array_index (pairs, Pair, i);
    Track *t = g_ptr_array_index (src->tracks, p->t);
    if (t->matched || det_track[p->d] >= 0)
      continue;
    track_update (t, &dets[p->d], &core->p);
    det_track[p->d] = (gint) p->t;
  }
}

void
ml_tracker_core_update_models (MLTrackerCore *core, guint source_id,
    const MLTrackerDet *dets, guint n, MLTrackerRanFunc ran,
    gpointer user_data, GArray *out)
{
  const MLTrackerParams *P = &core->p;
  Source *src = get_source (core, source_id);
  gint *det_track;

  g_array_set_size (out, 0);

  for (guint i = 0; i < src->tracks->len; i++) {
    Track *t = g_ptr_array_index (src->tracks, i);
    if (P->algorithm != ML_TRACKER_IOU)
      track_predict (t);
    t->since_update++;
    t->matched = FALSE;
    t->looked = ran (t->component_id, user_data);
  }

  det_track = g_newa (gint, MAX (n, 1));
  for (guint i = 0; i < n; i++)
    det_track[i] = -1;

  if (P->algorithm == ML_TRACKER_BYTETRACK) {
    /* 1: high-score detections with confirmed tracks (active or lost) */
    match_round (core, src, dets, n, det_track, is_confirmed, P->high_thresh,
        G_MAXFLOAT, P->match_iou);
    /* 2: low-score detections with the active tracks left */
    match_round (core, src, dets, n, det_track, is_active, P->low_thresh,
        P->high_thresh, P->low_match_iou);
    /* 3: high-score detections with unconfirmed tracks */
    match_round (core, src, dets, n, det_track, is_tentative, P->high_thresh,
        G_MAXFLOAT, P->tentative_match_iou);
  } else {
    /* SORT, IOU: one round, every track */
    match_round (core, src, dets, n, det_track, is_any, P->high_thresh,
        G_MAXFLOAT, P->match_iou);
  }

  /* states after matching; unmatched tentative tracks die */
  for (guint i = src->tracks->len; i-- > 0;) {
    Track *t = g_ptr_array_index (src->tracks, i);
    if (t->matched) {
      if (t->state == TRACK_TENTATIVE && t->hits >= P->min_hits) {
        t->state = TRACK_ACTIVE;
        t->id = src->next_id++;
      } else if (t->state == TRACK_LOST) {
        t->state = TRACK_ACTIVE;
      }
    } else if (!t->looked) {
      continue;                 /* nothing is known: neither lost nor dead */
    } else if (t->state == TRACK_TENTATIVE) {
      g_ptr_array_remove_index (src->tracks, i);
      /* det_track indices past i shifted: fix them */
      for (guint d = 0; d < n; d++)
        if (det_track[d] > (gint) i)
          det_track[d]--;
    } else {
      t->state = TRACK_LOST;
      t->hits = 0;
    }
  }

  /* 4: new tracks */
  for (guint d = 0; d < n; d++) {
    Track *t;
    if (det_track[d] >= 0 || dets[d].weak || dets[d].score <
        P->new_track_thresh)
      continue;
    t = track_new (&dets[d], P);
    if (P->min_hits <= 1) {
      t->state = TRACK_ACTIVE;
      t->id = src->next_id++;
    }
    g_ptr_array_add (src->tracks, t);
    det_track[d] = (gint) src->tracks->len - 1;
  }

  for (guint d = 0; d < n; d++) {
    MLTrackerOut o = { 0 };
    o.det_index = (gint) d;
    o.id = ML_UNTRACKED_OBJECT_ID;
    o.rect = dets[d].rect;
    o.score = dets[d].score;
    o.class_id = dets[d].class_id;
    o.label = dets[d].label;
    o.component_id = dets[d].component_id;
    if (det_track[d] >= 0) {
      Track *t = g_ptr_array_index (src->tracks, det_track[d]);
      if (t->state == TRACK_ACTIVE) {
        o.id = t->id;
        o.rect = track_rect (t);
        if (P->class_agnostic) {
          o.class_id = t->class_id;
          o.label = t->label;
        }
      }
    }
    g_array_append_val (out, o);
  }

  /* where the active tracks of the other models are expected to be (IOU:
   * where they were last seen) */
  for (guint i = 0; i < src->tracks->len; i++) {
    Track *t = g_ptr_array_index (src->tracks, i);
    MLTrackerOut o;
    if (t->matched || t->looked || t->state != TRACK_ACTIVE)
      continue;
    o.det_index = -1;
    o.id = t->id;
    o.rect = track_rect (t);
    o.score = t->score;
    o.class_id = t->class_id;
    o.label = t->label;
    o.component_id = t->component_id;
    g_array_append_val (out, o);
  }

  for (guint i = src->tracks->len; i-- > 0;) {
    Track *t = g_ptr_array_index (src->tracks, i);
    if (t->since_update > P->max_age)
      g_ptr_array_remove_index (src->tracks, i);
  }
}

static gboolean
same_answer (gint component_id, gpointer user_data)
{
  (void) component_id;
  return GPOINTER_TO_INT (user_data);
}

void
ml_tracker_core_update (MLTrackerCore *core, guint source_id,
    const MLTrackerDet *dets, guint n, gboolean has_detections, GArray *out)
{
  ml_tracker_core_update_models (core, source_id, dets,
      has_detections ? n : 0, same_answer,
      GINT_TO_POINTER (has_detections != FALSE), out);
}
