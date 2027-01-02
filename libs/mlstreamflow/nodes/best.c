/*
 * Best: one result for each thing, from all the images it was on.
 *
 *   {"what": "text", "keep": "most", "when": "gone", "min": 3}
 *
 * The value `what` is on the thing itself (the kind of a car) or on what was
 * found inside it (the text of its plate); both count for the thing that has
 * the id. When it is time, the result becomes a new row: a copy of the thing
 * as it was at its best, the value, the other values it had last, "times" (how
 * often there was a value), "first seen" and "last seen" (seconds, like
 * video_time) and its picture. Only results go on, on images that have some.
 *
 * Until then "best text" on the thing is what looks best so far.
 */
#include "../mlflow-private.h"

#include <string.h>

/* Different values of one thing that are remembered. */
#define MAX_TRIES 8

typedef enum { KEEP_MOST, KEEP_SCORE, KEEP_BIG } Keep;
typedef enum { WHEN_GONE, WHEN_LINE, WHEN_TIME } When;

typedef struct {
  gchar *text;                  /* also of a number */
  gdouble number;
  gboolean is_text;
  guint times;
  gfloat score;                 /* the highest */
  gdouble size;                 /* of the thing at `score`, or the biggest */
  /* the thing when it was at its best with this value */
  MLRect rect;
  gfloat confidence;
  CVPixelBufferRef picture;
} Try;

typedef struct {
  MLFlowThing thing;
  gchar label[ML_MAX_LABEL_SIZE];
  gint class_id;
  GArray *tries;                /* Try */
  guint times;
  GstClockTime first, last;
  gboolean crossed, done;
  MLFlowKept *values;
} Thing;

typedef struct {
  MLFlowNode parent;
  gchar *what;
  gboolean chosen;              /* `what` was given */
  GQuark q_what, q_best;
  Keep keep;
  When when;
  GstClockTime wait;
  guint min, age;
  MLFlowThings *things;
  MLFlowLast *last;
  GPtrArray *ready;             /* Thing; while an image is worked on */
} MLFlowBest;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowBestClass;

G_DEFINE_TYPE (MLFlowBest, ml_flow_best, ML_TYPE_FLOW_NODE);

static const MLFlowOption keeps[] = {
  {"most", "the most common"}, {"score", "the highest score"},
  {"big", "the biggest"}, {NULL}
};
static const MLFlowOption whens[] = {
  {"gone", "the thing is gone"}, {"line", "it crosses a line"},
  {"time", "some time is over"}, {NULL}
};
static const MLFlowOption whats[] = {
  {"", "the last text or label before it"}, {NULL}
};
static const MLFlowSetting settings[] = {
  {"what", "Best of", ML_FLOW_SETTING_TEXT, "\"\"", .options = whats,
      .editor = "value"},
  {"keep", "Keep", ML_FLOW_SETTING_PICK, "\"most\"", .options = keeps},
  {"when", "Send it when", ML_FLOW_SETTING_PICK, "\"gone\"",
      .options = whens},
  {"sec", "After", ML_FLOW_SETTING_NUMBER, "5", 1, 60, 1, "s",
      .only = "when=time"},
  {"min", "Seen at least", ML_FLOW_SETTING_NUMBER, "3", 1, 30, 1, "times"},
  /* that of Track */
  {"age", "Gone after", ML_FLOW_SETTING_NUMBER, "30", 0, 10000, 1, "images",
      .hidden = TRUE},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "best", "Best", "One result for each thing", NULL, settings,
  .group = "Rule", .flags = ML_FLOW_NODE_NEEDS_THINGS |
      ML_FLOW_NODE_NEEDS_ID | ML_FLOW_NODE_PICKS_IMAGES |
      ML_FLOW_NODE_FOR_SHOW
};

static void
try_clear (gpointer p)
{
  Try *t = p;
  g_free (t->text);
  CVPixelBufferRelease (t->picture);
}

static void
thing_clear (gpointer p)
{
  Thing *t = p;
  if (t->tries)
    g_array_unref (t->tries);
  ml_flow_kept_free (t->values);
}

static void
forget_values (gpointer p, gpointer data)
{
  Thing *t = p;

  (void) data;
  g_array_set_size (t->tries, 0);
  t->times = 0;
}

static gboolean
best_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowBest *self = (MLFlowBest *) node;
  const gchar *what = json_object_get_string_member (set, "what");
  const gchar *keep = json_object_get_string_member (set, "keep");
  const gchar *when = json_object_get_string_member (set, "when");
  gchar *name;

  (void) error;
  self->chosen = *what != '\0';
  if (!*what)
    what = "text";
  /* The things that are followed stay, unless this is about something else. */
  if (g_strcmp0 (what, self->what) != 0) {
    ml_flow_things_each (self->things, forget_values, NULL);
    g_free (self->what);
    self->what = g_strdup (what);
    self->q_what = g_quark_from_string (what);
    name = g_strconcat ("best ", what, NULL);
    self->q_best = g_quark_from_string (name);
    g_free (name);
  }
  self->keep = g_str_equal (keep, "score") ? KEEP_SCORE :
      g_str_equal (keep, "big") ? KEEP_BIG : KEEP_MOST;
  self->when = g_str_equal (when, "line") ? WHEN_LINE :
      g_str_equal (when, "time") ? WHEN_TIME : WHEN_GONE;
  self->wait = (GstClockTime) (json_object_get_double_member (set, "sec") *
      GST_SECOND);
  self->min = (guint) json_object_get_int_member (set, "min");
  self->age = (guint) json_object_get_int_member (set, "age");
  return TRUE;
}

/* ---- the best so far -------------------------------------------------------- */

static gint
compare (const MLFlowBest *self, const Try *a, const Try *b)
{
  if (self->keep == KEEP_MOST && a->times != b->times)
    return a->times > b->times ? 1 : -1;
  if (self->keep == KEEP_BIG && a->size != b->size)
    return a->size > b->size ? 1 : -1;
  return a->score > b->score ? 1 : a->score < b->score ? -1 : 0;
}

static Try *
best_try (const MLFlowBest *self, const Thing *t)
{
  Try *best = NULL;

  for (guint i = 0; i < t->tries->len; i++) {
    Try *x = &g_array_index (t->tries, Try, i);
    if (!best || compare (self, x, best) > 0)
      best = x;
  }
  return best;
}

/* A place for a new value: when there are too many, that of the worst. */
static Try *
new_try (const MLFlowBest *self, Thing *t)
{
  Try empty = { 0 };
  guint worst = 0;

  if (t->tries->len >= MAX_TRIES) {
    for (guint i = 1; i < t->tries->len; i++)
      if (compare (self, &g_array_index (t->tries, Try, i),
              &g_array_index (t->tries, Try, worst)) < 0)
        worst = i;
    g_array_remove_index (t->tries, worst);
  }
  g_array_append_val (t->tries, empty);
  return &g_array_index (t->tries, Try, t->tries->len - 1);
}

static void
add_value (MLFlowBest *self, const MLFlowFrame *frame, Thing *t,
    const MLObjectMeta *owner, const MLValue *v)
{
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  const gchar *text = v->type == ML_VALUE_TEXT ? v->text :
      g_ascii_formatd (buf, sizeof (buf), "%.10g", v->number);
  gdouble size = (gdouble) owner->rect.width * owner->rect.height;
  Try *x = NULL;

  t->times++;
  for (guint i = 0; i < t->tries->len && !x; i++)
    if (g_str_equal (g_array_index (t->tries, Try, i).text, text))
      x = &g_array_index (t->tries, Try, i);
  if (!x) {
    x = new_try (self, t);
    x->text = g_strdup (text);
    x->number = v->number;
    x->is_text = v->type == ML_VALUE_TEXT;
  }
  if (x->times++ && (self->keep == KEEP_BIG ? size <= x->size :
          v->score <= x->score))
    return;
  x->score = v->score;
  x->size = size;
  x->rect = owner->rect;
  x->confidence = owner->confidence;
  if (frame->pixels) {
    CVPixelBufferRelease (x->picture);
    x->picture = ml_flow_picture_copy (frame->pixels, &owner->rect);
  }
}

/* ---- results ---------------------------------------------------------------- */

static void
add_result (MLFlowBest *self, MLFrameMeta *f, guint port, Thing *t)
{
  const Try *x = best_try (self, t);
  MLFlowFrame frame = { .meta = f, .port = port };
  MLObjectMeta *o = ml_batch_meta_acquire_object (f->batch);

  t->done = TRUE;
  ml_object_meta_set_label (o, t->label);
  o->class_id = t->class_id;
  o->unique_component_id = t->thing.node;
  o->object_id = t->thing.id;
  o->rect = o->detector_rect = x->rect;
  o->confidence = x->confidence;
  ml_frame_meta_add_object (f, o);
  ml_flow_kept_put (t->values, NULL, o, port);
  if (x->is_text)
    ml_object_meta_set_text (o, self->q_what, port, x->text, x->score);
  else
    ml_object_meta_set_number (o, self->q_what, port, x->number);
  ml_object_meta_set_number (o, g_quark_from_static_string ("times"), port,
      t->times);
  if (GST_CLOCK_TIME_IS_VALID (t->first))
    ml_object_meta_set_number (o, g_quark_from_static_string ("first seen"),
        port, ml_flow_seconds (t->first));
  if (GST_CLOCK_TIME_IS_VALID (t->last))
    ml_object_meta_set_number (o, g_quark_from_static_string ("last seen"),
        port, ml_flow_seconds (t->last));
  if (x->picture)
    ml_object_meta_set_image (o, ML_FLOW_PICTURE, port, x->picture);
  ml_flow_frame_event (&frame, o, self->what);
  ml_flow_frame_pass_row (&frame, o, 0);
  ml_flow_frame_pass (&frame, 0);
}

static gboolean
has_enough (const MLFlowBest *self, const Thing *t)
{
  return !t->done && t->times > 0 && t->times >= self->min;
}

/* It will not come back. */
static gboolean
last_chance (const MLFlowBest *self, const Thing *t)
{
  return has_enough (self, t) && (self->when != WHEN_LINE || t->crossed);
}

static gboolean
is_time (const MLFlowBest *self, const Thing *t)
{
  if (!has_enough (self, t))
    return FALSE;
  if (self->when == WHEN_LINE)
    return t->crossed;
  return self->when == WHEN_TIME && GST_CLOCK_TIME_IS_VALID (t->first) &&
      GST_CLOCK_TIME_IS_VALID (t->last) && t->last >= t->first + self->wait;
}

typedef struct {
  MLFlowBest *self;
  MLFrameMeta *f;               /* this image, or NULL: */
  MLBatchMeta *late;
  guint port;
} Ending;

static void
on_gone (gpointer p, gpointer data)
{
  Ending *e = data;
  Thing *t = p;
  MLFrameMeta *f = e->f;

  if (!last_chance (e->self, t))
    return;
  if (!f)
    f = ml_flow_last_frame (e->self->last, t->thing.source, e->late, e->port);
  if (f)
    add_result (e->self, f, e->port, t);
}

/* ---- an image ---------------------------------------------------------------- */

static Thing *
follow (MLFlowBest *self, const MLFlowFrame *frame, const MLObjectMeta *owner)
{
  Thing *t = ml_flow_things_get (self->things, frame->meta,
      owner->unique_component_id, owner->object_id, TRUE);

  if (!t->tries) {
    t->tries = g_array_new (FALSE, FALSE, sizeof (Try));
    g_array_set_clear_func (t->tries, try_clear);
    t->values = ml_flow_kept_new ();
    t->first = frame->video_time;
  }
  t->last = frame->video_time;
  g_strlcpy (t->label, owner->label, sizeof (t->label));
  t->class_id = owner->class_id;
  return t;
}

static gboolean
crosses (const MLFlowFrame *frame, const MLObjectMeta *owner)
{
  MLValue v;

  for (guint i = 0; i < ml_object_meta_get_num_values (owner); i++)
    if (ml_object_meta_get_nth_value (owner, i, &v) &&
        ml_flow_can_see (frame, &v) && ml_flow_is_crossing (v.name))
      return TRUE;
  return FALSE;
}

/* On the row itself: the text of a plate must not count for the plate and
 * for the car. */
static gboolean
own_value (const MLFlowBest *self, const MLFlowFrame *frame,
    const MLObjectMeta *row, MLValue *v)
{
  if (ml_object_meta_get_value (row, self->q_what, frame->upstream, v))
    return v->type != ML_VALUE_IMAGE;
  if (!g_str_equal (self->what, "name") || !row->label[0])
    return FALSE;
  *v = (MLValue) { .type = ML_VALUE_TEXT, .text = row->label,
    .score = row->confidence
  };
  return TRUE;
}

static void
best_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowBest *self = (MLFlowBest *) node;
  Ending ending = { self, frame->meta, NULL, frame->port };
  /* results are added at the end */
  guint n = ml_frame_meta_get_num_objects (frame->meta);

  ml_flow_last_take (self->last, frame);
  /* A thing is there while its box is, even if a Filter before this node
   * only lets its good plates through. */
  for (guint i = 0; i < n; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (frame->meta, i);
    Thing *t;

    if (o->object_id == ML_UNTRACKED_OBJECT_ID)
      continue;
    t = follow (self, frame, o);
    ml_flow_kept_take (t->values, frame, o);
    t->crossed |= crosses (frame, o);
  }
  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    const MLObjectMeta *owner = ml_flow_owner (row);
    Thing *t = owner ? follow (self, frame, owner) : NULL;
    MLValue v;

    if (t && !t->done && own_value (self, frame, row, &v))
      add_value (self, frame, t, owner, &v);
  }

  g_ptr_array_set_size (self->ready, 0);
  for (guint i = 0; i < n; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (frame->meta, i);
    const Try *x;
    Thing *t;

    if (o->object_id == ML_UNTRACKED_OBJECT_ID)
      continue;
    t = follow (self, frame, o);
    if (is_time (self, t))
      g_ptr_array_add (self->ready, t);
    x = best_try (self, t);
    if (x && x->is_text)
      ml_object_meta_set_text (o, self->q_best, frame->port, x->text,
          x->score);
  }
  for (guint i = 0; i < self->ready->len; i++)
    if (!((Thing *) g_ptr_array_index (self->ready, i))->done)
      add_result (self, frame->meta, frame->port,
          g_ptr_array_index (self->ready, i));
  ml_flow_things_age (self->things, frame->meta, self->age, on_gone,
      &ending);
}

static void
best_finish (MLFlowNode *node, MLBatchMeta *late, guint port)
{
  MLFlowBest *self = (MLFlowBest *) node;
  Ending ending = { self, NULL, late, port };

  ml_flow_things_each (self->things, on_gone, &ending);
}

static void
best_reset (MLFlowNode *node, guint source)
{
  MLFlowBest *self = (MLFlowBest *) node;

  ml_flow_things_forget (self->things, source);
  ml_flow_last_forget (self->last, source);
}

static void
best_gives (MLFlowNode *node, GArray *values)
{
  (void) node;
  /* `what` has been made before, and "best text" does not go on. */
  ml_flow_values_add (values, "times", ML_VALUE_NUMBER, FALSE);
  ml_flow_values_add (values, "first seen", ML_VALUE_NUMBER, FALSE);
  ml_flow_values_add (values, "last seen", ML_VALUE_NUMBER, FALSE);
}

static void
best_reads (MLFlowNode *node, GPtrArray *names)
{
  MLFlowBest *self = (MLFlowBest *) node;

  if (self->chosen && !g_str_equal (self->what, "name"))
    g_ptr_array_add (names, g_strdup (self->what));
}

static void
best_finalize (GObject *object)
{
  MLFlowBest *self = (MLFlowBest *) object;

  ml_flow_things_free (self->things);
  ml_flow_last_free (self->last);
  g_ptr_array_unref (self->ready);
  g_free (self->what);
  G_OBJECT_CLASS (ml_flow_best_parent_class)->finalize (object);
}

static void
ml_flow_best_class_init (MLFlowBestClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = best_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = best_configure;
  klass->parent_class.process = best_process;
  klass->parent_class.reset = best_reset;
  klass->parent_class.finish = best_finish;
  klass->parent_class.gives = best_gives;
  klass->parent_class.reads = best_reads;
}

static void
ml_flow_best_init (MLFlowBest *self)
{
  self->things = ml_flow_things_new (sizeof (Thing), thing_clear);
  self->last = ml_flow_last_new ();
  self->ready = g_ptr_array_new ();
}
