/*
 * Unit tests for the tracker core (mltrackercore.c) on synthetic scenes with
 * known ground truth: id stability, crossing objects, occlusion, interval
 * prediction, low-score round, classes and sources kept apart; SORT and
 * IOU algorithms.
 */
#include <glib.h>

#include "mltrackercore.h"

static MLTrackerDet
det (gfloat x, gfloat y, gfloat w, gfloat h, gfloat score, gint cls)
{
  MLTrackerDet d = { {x, y, w, h}, score, cls, cls ? "car" : "person", 1 };
  return d;
}

static guint64
id_of (GArray *out, guint i)
{
  return g_array_index (out, MLTrackerOut, i).id;
}

/* One object moving right: untracked on the first frame (min-hits 2), then
 * a single id for the whole run, filtered box close to the truth. */
static void
test_single_object (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  guint64 id = 0;

  for (gint f = 0; f < 100; f++) {
    MLTrackerDet d = det (10 + 4 * f, 100, 50, 100, 0.9f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
    g_assert_cmpuint (out->len, ==, 1);
    if (f == 0) {
      g_assert_cmpuint (id_of (out, 0), ==, ML_UNTRACKED_OBJECT_ID);
      continue;
    }
    if (f == 1)
      id = id_of (out, 0);
    g_assert_cmpuint (id_of (out, 0), ==, id);
    MLRect r = g_array_index (out, MLTrackerOut, 0).rect;
    if (f > 10)
      g_assert_cmpfloat (ABS (r.left - d.rect.left), <, 3.0f);
  }
  g_assert_cmpuint (id, ==, 1);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* Two people walking towards each other and crossing (boxes overlap for a
 * few frames): the Kalman velocity keeps each id on its own object. */
static void
test_crossing (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  guint64 id_a = 0, id_b = 0;

  for (gint f = 0; f < 60; f++) {
    MLTrackerDet d[2] = {
      det (0 + 8 * f, 100, 40, 100, 0.9f, 0),   /* A: left -> right */
      det (472 - 8 * f, 110, 40, 100, 0.8f, 0), /* B: right -> left */
    };
    ml_tracker_core_update (c, 0, d, 2, TRUE, out);
    if (f == 2) {
      id_a = id_of (out, 0);
      id_b = id_of (out, 1);
      g_assert_cmpuint (id_a, !=, id_b);
    } else if (f > 2) {
      g_assert_cmpuint (id_of (out, 0), ==, id_a);
      g_assert_cmpuint (id_of (out, 1), ==, id_b);
    }
  }
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* Missing for a few frames (occluded): the same id comes back. Missing
 * longer than max-age: a new id. */
static void
test_occlusion (void)
{
  MLTrackerParams p;
  MLTrackerCore *c;
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  guint64 id = 0;
  gint f;

  ml_tracker_params_init (&p);
  p.max_age = 10;
  c = ml_tracker_core_new (&p);
  for (f = 0; f < 20; f++) {
    MLTrackerDet d = det (100 + 3 * f, 100, 60, 120, 0.9f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
  }
  id = id_of (out, 0);
  for (; f < 28; f++)           /* 8 frames hidden */
    ml_tracker_core_update (c, 0, NULL, 0, TRUE, out);
  {
    MLTrackerDet d = det (100 + 3 * f, 100, 60, 120, 0.9f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
    g_assert_cmpuint (id_of (out, 0), ==, id);
  }
  for (f++; f < 45; f++)        /* 16 frames hidden > max-age */
    ml_tracker_core_update (c, 0, NULL, 0, TRUE, out);
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 0), ==, 0);
  for (gint k = 0; k < 2; k++) {
    MLTrackerDet d = det (100 + 3 * f, 100, 60, 120, 0.9f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
    f++;
  }
  g_assert_cmpuint (id_of (out, 0), ==, id + 1);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* Detections on 1 frame out of 3 (mlinfer interval=2): frames in between
 * report the track at its predicted position, with the same id. */
static void
test_interval_prediction (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  guint64 id = ML_UNTRACKED_OBJECT_ID;

  for (gint f = 0; f < 60; f++) {
    gfloat x = 50 + 5 * f;
    if (f % 3 == 0) {
      MLTrackerDet d = det (x, 200, 40, 80, 0.9f, 0);
      ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
      g_assert_cmpuint (out->len, ==, 1);
      if (f >= 3) {
        if (id == ML_UNTRACKED_OBJECT_ID)
          id = id_of (out, 0);
        g_assert_cmpuint (id_of (out, 0), ==, id);
      }
    } else {
      ml_tracker_core_update (c, 0, NULL, 0, FALSE, out);
      if (id == ML_UNTRACKED_OBJECT_ID) {
        g_assert_cmpuint (out->len, ==, 0);     /* not confirmed yet */
        continue;
      }
      g_assert_cmpuint (out->len, ==, 1);
      const MLTrackerOut *o = &g_array_index (out, MLTrackerOut, 0);
      g_assert_cmpint (o->det_index, ==, -1);
      g_assert_cmpuint (o->id, ==, id);
      g_assert_cmpstr (o->label, ==, "person");
      if (f > 20)               /* velocity learnt: follows the object */
        g_assert_cmpfloat (ABS (o->rect.left - x), <, 6.0f);
    }
  }
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* Confidence drops (partial occlusion): low-score detections keep the
 * track (second round) but never start one. */
static void
test_low_score_round (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  guint64 id;

  for (gint f = 0; f < 10; f++) {
    MLTrackerDet d = det (100 + 2 * f, 100, 50, 100, 0.8f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
  }
  id = id_of (out, 0);
  for (gint f = 10; f < 20; f++) {
    MLTrackerDet d[2] = {
      det (100 + 2 * f, 100, 50, 100, 0.15f, 0),        /* weak, same object */
      det (400, 300, 50, 100, 0.15f, 0),                /* weak, new place */
    };
    ml_tracker_core_update (c, 0, d, 2, TRUE, out);
    g_assert_cmpuint (id_of (out, 0), ==, id);
    g_assert_cmpuint (id_of (out, 1), ==, ML_UNTRACKED_OBJECT_ID);
  }
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 0), ==, 1);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* `weak` detections are for the low round whatever their score. */
static void
test_weak (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));

  for (gint f = 0; f < 30; f++) {
    MLTrackerDet d[2] = {
      det (100 + 2 * f, 100, 50, 100, f < 10 ? 0.8f : 0.45f, 0),
      det (400, 300, 50, 100, 0.45f, 0),
    };
    d[0].weak = f >= 10;
    d[1].weak = TRUE;
    ml_tracker_core_update (c, 0, d, 2, TRUE, out);
    if (f >= 1)
      g_assert_cmpuint (id_of (out, 0), ==, 1);
    g_assert_cmpuint (id_of (out, 1), ==, ML_UNTRACKED_OBJECT_ID);
  }
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 0), ==, 1);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* A van: class 2 on most images, 7 on every third and 5, 3 and 1 now and then.
 * One id, and one name as soon as one leads. */
static void
test_class_agnostic (void)
{
  static const gchar *const names[] = { "", "bike", "car", "motor", "", "bus",
    "", "truck"
  };
  MLTrackerParams p;
  MLTrackerCore *c;
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));

  ml_tracker_params_init (&p);
  p.class_agnostic = TRUE;
  c = ml_tracker_core_new (&p);
  for (gint f = 0; f < 60; f++) {
    gint cls = f % 3 == 0 ? 7 : f == 20 ? 5 : f == 25 ? 3 : f == 31 ? 1 : 2;
    MLTrackerDet d = det (100 + 3 * f, 100, 80, 80, 0.8f, cls);
    MLTrackerOut *o;

    d.label = names[cls];
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
    if (!f)
      continue;
    o = &g_array_index (out, MLTrackerOut, 0);
    g_assert_cmpuint (o->id, ==, 1);
    if (f >= 4) {
      g_assert_cmpint (o->class_id, ==, 2);
      g_assert_cmpstr (o->label, ==, "car");
    }
  }
  /* the same on images without the model */
  ml_tracker_core_update (c, 0, NULL, 0, FALSE, out);
  g_assert_cmpuint (out->len, ==, 1);
  g_assert_cmpstr (g_array_index (out, MLTrackerOut, 0).label, ==, "car");
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* A car and a person on the same spot are separate tracks; another source
 * has its own tracks and ids. */
static void
test_classes_and_sources (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));

  for (gint f = 0; f < 5; f++) {
    MLTrackerDet d[2] = {
      det (100, 100, 80, 80, 0.9f, 0),
      det (102, 101, 80, 80, 0.9f, 2),
    };
    ml_tracker_core_update (c, 0, d, 2, TRUE, out);
    ml_tracker_core_update (c, 1, d, 1, TRUE, out);
  }
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 0), ==, 2);
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 1), ==, 1);
  g_assert_cmpuint (id_of (out, 0), ==, 1);     /* source 1 counts from 1 */
  ml_tracker_core_update (c, 0, (MLTrackerDet[]) {
      det (100, 100, 80, 80, 0.9f, 0), det (102, 101, 80, 80, 0.9f, 2)}, 2,
      TRUE, out);
  g_assert_cmpuint (id_of (out, 0), !=, id_of (out, 1));

  ml_tracker_core_reset_source (c, 0);
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 0), ==, 0);
  g_assert_cmpuint (ml_tracker_core_num_tracks (c, 1), ==, 1);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

/* Many objects at random, some dropped out: no id is ever given to two
 * objects in one frame, and ids per object stay constant. */
static void
test_many_objects (void)
{
  MLTrackerCore *c = ml_tracker_core_new (NULL);
  GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  GRand *rnd = g_rand_new_with_seed (7);
  enum { N = 25 };
  gfloat x[N], y[N], vx[N], vy[N];
  guint64 ids[N];
  guint switches = 0;

  for (gint i = 0; i < N; i++) {
    x[i] = (i % 5) * 300 + 20;
    y[i] = (i / 5) * 200 + 20;
    vx[i] = g_rand_double_range (rnd, -3, 3);
    vy[i] = g_rand_double_range (rnd, -2, 2);
    ids[i] = ML_UNTRACKED_OBJECT_ID;
  }
  for (gint f = 0; f < 200; f++) {
    MLTrackerDet d[N];
    gint map[N], n = 0;
    for (gint i = 0; i < N; i++) {
      x[i] += vx[i];
      y[i] += vy[i];
      if (g_rand_double (rnd) < 0.05)   /* missed detection */
        continue;
      d[n] = det (x[i] + g_rand_double_range (rnd, -1, 1),
          y[i] + g_rand_double_range (rnd, -1, 1), 60, 120,
          g_rand_double_range (rnd, 0.3, 0.95), 0);
      map[n++] = i;
    }
    ml_tracker_core_update (c, 0, d, n, TRUE, out);
    GHashTable *seen = g_hash_table_new (g_int64_hash, g_int64_equal);
    for (gint k = 0; k < n; k++) {
      MLTrackerOut *o = &g_array_index (out, MLTrackerOut, k);
      if (o->id == ML_UNTRACKED_OBJECT_ID)
        continue;
      g_assert_false (g_hash_table_contains (seen, &o->id));
      g_hash_table_add (seen, &o->id);
      if (ids[map[k]] == ML_UNTRACKED_OBJECT_ID)
        ids[map[k]] = o->id;
      else if (ids[map[k]] != o->id) {
        switches++;
        ids[map[k]] = o->id;
      }
    }
    g_hash_table_destroy (seen);
  }
  g_assert_cmpuint (switches, ==, 0);
  g_rand_free (rnd);
  g_array_unref (out);
  ml_tracker_core_free (c);
}

static MLTrackerCore *
core_with (MLTrackerAlgorithm algo)
{
  MLTrackerParams p;
  ml_tracker_params_init (&p);
  p.algorithm = algo;
  return ml_tracker_core_new (&p);
}

/* SORT and IOU: stable id on a moving object, crossing objects keep their
 * ids with SORT (velocity), low-score detections never extend a track (no
 * ByteTrack second round), frames without detections report the predicted
 * box (SORT) or the last one (IOU). */
static void
test_sort_and_iou (void)
{
  const MLTrackerAlgorithm algos[] = { ML_TRACKER_SORT, ML_TRACKER_IOU };

  for (guint a = 0; a < G_N_ELEMENTS (algos); a++) {
    MLTrackerCore *c = core_with (algos[a]);
    GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
    MLTrackerDet d;
    MLRect r;

    for (gint f = 0; f < 30; f++) {
      d = det (10 + 4 * f, 100, 50, 100, 0.9f, 0);
      ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
      if (f > 0)
        g_assert_cmpuint (id_of (out, 0), ==, 1);
    }
    /* IOU: the box is the detection itself */
    r = g_array_index (out, MLTrackerOut, 0).rect;
    if (algos[a] == ML_TRACKER_IOU)
      g_assert_cmpfloat (r.left, ==, d.rect.left);

    /* frame skipped by interval */
    ml_tracker_core_update (c, 0, NULL, 0, FALSE, out);
    g_assert_cmpuint (out->len, ==, 1);
    g_assert_cmpuint (id_of (out, 0), ==, 1);
    r = g_array_index (out, MLTrackerOut, 0).rect;
    if (algos[a] == ML_TRACKER_IOU)
      g_assert_cmpfloat (r.left, ==, d.rect.left);
    else
      g_assert_cmpfloat (ABS (r.left - (d.rect.left + 4)), <, 1.0f);

    /* low score: not matched (ByteTrack would keep the id) */
    d = det (10 + 4 * 31, 100, 50, 100, 0.15f, 0);
    ml_tracker_core_update (c, 0, &d, 1, TRUE, out);
    g_assert_cmpuint (id_of (out, 0), ==, ML_UNTRACKED_OBJECT_ID);
    g_array_unref (out);
    ml_tracker_core_free (c);
  }

  {
    MLTrackerCore *c = core_with (ML_TRACKER_SORT);
    GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
    guint64 id_a = 0, id_b = 0;

    for (gint f = 0; f < 60; f++) {
      MLTrackerDet dd[2] = {
        det (0 + 8 * f, 100, 40, 100, 0.9f, 0),
        det (472 - 8 * f, 110, 40, 100, 0.8f, 0),
      };
      ml_tracker_core_update (c, 0, dd, 2, TRUE, out);
      if (f == 2) {
        id_a = id_of (out, 0);
        id_b = id_of (out, 1);
      } else if (f > 2) {
        g_assert_cmpuint (id_of (out, 0), ==, id_a);
        g_assert_cmpuint (id_of (out, 1), ==, id_b);
      }
    }
    g_array_unref (out);
    ml_tracker_core_free (c);
  }
}

static void
test_iou (void)
{
  MLRect a = { 0, 0, 10, 10 }, b = { 5, 0, 10, 10 }, c = { 20, 20, 5, 5 };
  g_assert_cmpfloat_with_epsilon (ml_rect_iou (&a, &a), 1.0f, 1e-6);
  g_assert_cmpfloat_with_epsilon (ml_rect_iou (&a, &b), 50.0f / 150.0f, 1e-6);
  g_assert_cmpfloat (ml_rect_iou (&a, &c), ==, 0.0f);
}

/* Two models in front of the tracker: class 0 of one is a person, of the
 * other a text. A text found where the person was must not take over the
 * person's id, not even with class-agnostic. */
static void
test_models_apart (void)
{
  for (guint agnostic = 0; agnostic < 2; agnostic++) {
    MLTrackerParams p;
    MLTrackerCore *c;
    GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
    guint64 person = ML_UNTRACKED_OBJECT_ID, text = ML_UNTRACKED_OBJECT_ID;

    ml_tracker_params_init (&p);
    p.class_agnostic = agnostic;
    c = ml_tracker_core_new (&p);
    for (gint f = 0; f < 30; f++) {
      MLTrackerDet d[2] = {
        det (100 + 2 * f, 100, 60, 120, 0.9f, 0),
        det (102 + 2 * f, 104, 56, 112, 0.95f, 0),
      };
      gboolean has_person = f < 10 || f >= 15, has_text = f >= 10;

      d[1].component_id = 3;
      ml_tracker_core_update (c, 0, has_person ? d : d + 1,
          has_person + has_text, TRUE, out);
      if (f == 9)
        person = id_of (out, 0);
      if (f == 14)
        text = id_of (out, 0);
      if (f >= 15) {
        g_assert_cmpuint (id_of (out, 0), ==, person);
        g_assert_cmpuint (id_of (out, 1), ==, text);
      }
    }
    g_assert_cmpuint (person, ==, 1);
    g_assert_cmpuint (text, ==, 2);
    g_array_unref (out);
    ml_tracker_core_free (c);
  }
}

/* The answer of ran() for model N is bit N. */
static gboolean
ran_bit (gint component_id, gpointer user_data)
{
  return (GPOINTER_TO_UINT (user_data) >> component_id) & 1;
}

/* A person (model 1) and a text (model 3), each model on its own images: the
 * silence of one says nothing about the objects of the other. */
static void
test_models_take_turns (void)
{
  const MLTrackerAlgorithm algorithms[] = { ML_TRACKER_BYTETRACK,
    ML_TRACKER_SORT, ML_TRACKER_IOU
  };

  for (guint a = 0; a < G_N_ELEMENTS (algorithms); a++) {
    MLTrackerParams p;
    MLTrackerCore *c;
    GArray *out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));

    ml_tracker_params_init (&p);
    p.algorithm = algorithms[a];
    c = ml_tracker_core_new (&p);
    for (gint f = 0; f < 60; f++) {
      MLTrackerDet d[2] = {
        det (100 + 2 * f, 100, 60, 120, 0.9f, 0),
        det (400, 100 + f, 90, 30, 0.8f, 0),
      };
      gboolean person = f % 5 == 0, text = f % 2 == 0;
      guint n = 0, seen = 0;
      MLTrackerDet in[2];

      d[1].component_id = 3;
      if (person)
        in[n++] = d[0];
      if (text)
        in[n++] = d[1];
      ml_tracker_core_update_models (c, 0, in, n, ran_bit,
          GUINT_TO_POINTER ((person ? 2 : 0) | (text ? 8 : 0)), out);
      if (f < 6)                /* until both have their id */
        continue;
      g_assert_cmpuint (out->len, ==, 2);
      for (guint i = 0; i < 2; i++) {
        const MLTrackerOut *o = &g_array_index (out, MLTrackerOut, i);
        const MLTrackerDet *truth = o->component_id == 1 ? &d[0] : &d[1];

        seen |= 1u << o->component_id;
        /* detections first, in their order */
        g_assert_cmpint (o->det_index, ==, i < n ? (gint) i : -1);
        g_assert_cmpuint (o->id, ==, o->component_id == 1 ? 2 : 1);
        if (f > 20)
          g_assert_cmpfloat (ml_rect_iou (&o->rect, &truth->rect), >, 0.6f);
      }
      g_assert_cmpuint (seen, ==, 2 | 8);
    }
    /* the person's model looks and finds nobody: only that one is lost */
    ml_tracker_core_update_models (c, 0, NULL, 0, ran_bit,
        GUINT_TO_POINTER (2), out);
    g_assert_cmpuint (out->len, ==, 1);
    g_assert_cmpint (g_array_index (out, MLTrackerOut, 0).component_id, ==,
        3);
    g_array_unref (out);
    ml_tracker_core_free (c);
  }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/tracker/iou", test_iou);
  g_test_add_func ("/tracker/single-object", test_single_object);
  g_test_add_func ("/tracker/crossing", test_crossing);
  g_test_add_func ("/tracker/occlusion", test_occlusion);
  g_test_add_func ("/tracker/interval-prediction", test_interval_prediction);
  g_test_add_func ("/tracker/low-score-round", test_low_score_round);
  g_test_add_func ("/tracker/weak", test_weak);
  g_test_add_func ("/tracker/class-agnostic", test_class_agnostic);
  g_test_add_func ("/tracker/classes-and-sources", test_classes_and_sources);
  g_test_add_func ("/tracker/models-apart", test_models_apart);
  g_test_add_func ("/tracker/models-take-turns", test_models_take_turns);
  g_test_add_func ("/tracker/many-objects", test_many_objects);
  g_test_add_func ("/tracker/sort-and-iou", test_sort_and_iou);
  return g_test_run ();
}
