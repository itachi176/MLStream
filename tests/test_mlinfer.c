/*
 * Integration tests for mlinfer with a real model.
 * Needs models/yolov8n.mlpackage (tools/export_yolo.sh) and
 * samples/deepstream/sample_720p.mp4 (tools/fetch_deepstream_samples.sh);
 * tests are skipped when they are missing.
 */
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>

static gchar *root;             /* source tree (MLSTREAM_ROOT) */
static gchar *config;           /* configs/yolov8n.ini */
static gchar *clip;             /* sample_720p.mp4 */

static gboolean
have_assets (void)
{
  if (g_file_test (config, G_FILE_TEST_EXISTS) &&
      g_file_test (clip, G_FILE_TEST_EXISTS)) {
    gchar *model = g_build_filename (root, "models", "yolov8n.mlpackage",
        NULL);
    gboolean ok = g_file_test (model, G_FILE_TEST_IS_DIR);
    g_free (model);
    if (ok)
      return TRUE;
  }
  g_test_skip ("needs models/yolov8n.mlpackage and samples/deepstream "
      "(tools/export_yolo.sh, tools/fetch_deepstream_samples.sh)");
  return FALSE;
}

typedef struct {
  guint frames, inferred, objects;
  guint cars, persons;
  guint bad_boxes;
  guint bad_component;
  guint classified;             /* objects with a gie 2 classification */
  guint bad_classified;         /* ... of a class not operated on */
  /* per batch: object count of each source (to compare sources) */
  gboolean sources_agree;
} Stats;

/* n_src copies of the clip, each cut to `frames`, batched and inferred. */
static void
run (guint n_src, guint frames, const gchar *infer_props, Stats *st,
    gboolean expect_error)
{
  GString *d = g_string_new (NULL);
  GError *err = NULL;
  GstElement *pipe, *sink;
  GstBus *bus;

  memset (st, 0, sizeof (*st));
  st->sources_agree = TRUE;
  g_string_append_printf (d, "mlstreammux name=m batch-size=%u width=1280 "
      "height=720 ! mlinfer %s ! appsink name=sink sync=false", n_src,
      infer_props);
  for (guint i = 0; i < n_src; i++)
    g_string_append_printf (d, " filesrc location=%s ! qtdemux ! h264parse ! "
        "mldec ! identity eos-after=%u ! queue ! m.sink_%u", clip, frames, i);

  pipe = gst_parse_launch (d->str, &err);
  g_assert_no_error (err);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  bus = gst_element_get_bus (pipe);
  gst_element_set_state (pipe, GST_STATE_PLAYING);

  for (;;) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
        30 * GST_SECOND);
    if (!s)
      break;
    MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
    gint first_count = -1;

    for (guint i = 0; i < ml_batch_meta_get_num_frames (b); i++) {
      MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
      guint n = ml_frame_meta_get_num_objects (f);

      st->frames++;
      if (f->infer_done)
        st->inferred++;
      if (first_count < 0)
        first_count = (gint) n;
      else if ((gint) n != first_count)
        st->sources_agree = FALSE;

      for (guint k = 0; k < n; k++) {
        MLObjectMeta *o = ml_frame_meta_get_object (f, k);
        st->objects++;
        for (guint c = 0; c < ml_object_meta_get_num_classifications (o);
            c++) {
          const MLClassification *cl = ml_object_meta_get_classification (o,
              c);
          if (cl->unique_component_id != 2 || !cl->label[0] ||
              cl->confidence < 0.3f)
            continue;
          st->classified++;
          if (o->class_id != 2 && o->class_id != 3 && o->class_id != 5 &&
              o->class_id != 7)
            st->bad_classified++;
        }
        if (g_str_equal (o->label, "car"))
          st->cars++;
        if (g_str_equal (o->label, "person"))
          st->persons++;
        if (o->unique_component_id != 1)
          st->bad_component++;
        if (o->rect.left < 0 || o->rect.top < 0 || o->rect.width <= 0 ||
            o->rect.height <= 0 ||
            o->rect.left + o->rect.width > f->pipeline_width + 0.5f ||
            o->rect.top + o->rect.height > f->pipeline_height + 0.5f ||
            o->confidence < 0.25f || o->confidence > 1.0f)
          st->bad_boxes++;
      }
    }
    gst_sample_unref (s);
  }

  GstMessage *msg = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR);
  if (expect_error) {
    g_assert_nonnull (msg);
  } else if (msg) {
    gst_message_parse_error (msg, &err, NULL);
    g_error ("pipeline error: %s", err->message);
  }
  if (msg)
    gst_message_unref (msg);

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (bus);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_string_free (d, TRUE);
}

static void
test_detects_cars_and_people (void)
{
  Stats st;
  gchar *props;

  if (!have_assets ())
    return;
  props = g_strdup_printf ("config-file=%s", config);
  run (1, 60, props, &st, FALSE);
  g_assert_cmpuint (st.frames, >=, 60);
  g_assert_cmpuint (st.inferred, ==, st.frames);
  g_assert_cmpuint (st.cars, >, 60);    /* traffic in every frame */
  g_assert_cmpuint (st.persons, >, 60); /* pedestrians in every frame */
  g_assert_cmpuint (st.bad_boxes, ==, 0);
  g_assert_cmpuint (st.bad_component, ==, 0);
  g_free (props);
}

/* 8 identical streams in one batch: every frame gets the same objects,
 * i.e. results land on the right frame. */
static void
test_batch8_consistent (void)
{
  Stats st;
  gchar *props;

  if (!have_assets ())
    return;
  props = g_strdup_printf ("config-file=%s", config);
  run (8, 20, props, &st, FALSE);
  g_assert_cmpuint (st.frames, >=, 160);
  g_assert_cmpuint (st.frames % 8, ==, 0);
  g_assert_cmpuint (st.inferred, ==, st.frames);
  g_assert_true (st.sources_agree);
  g_assert_cmpuint (st.bad_boxes, ==, 0);
  g_free (props);
}

static void
test_interval (void)
{
  Stats st;
  gchar *props;

  if (!have_assets ())
    return;
  props = g_strdup_printf ("config-file=%s interval=2", config);
  run (1, 60, props, &st, FALSE);
  g_assert_cmpuint (st.frames, >=, 60);
  g_assert_cmpuint (st.inferred, ==, (st.frames + 2) / 3);   /* 1 of 3 */
  g_free (props);
}

static void
test_filter_classes (void)
{
  Stats st;
  gchar *ini, *text, *path, *props;

  if (!have_assets ())
    return;
  g_file_get_contents (config, &text, NULL, NULL);
  /* same model, only class 2 (car); absolute paths since it lives in tmp */
  gchar *models = g_build_filename (root, "models", NULL);
  gchar *t1 = g_strjoinv (models, g_strsplit (text, "../models", -1));
  ini = g_strconcat (t1, "\nfilter-classes=2\n", NULL);
  path = g_build_filename (g_get_tmp_dir (), "mlinfer-filter-test.ini", NULL);
  g_file_set_contents (path, ini, -1, NULL);

  props = g_strdup_printf ("config-file=%s", path);
  run (1, 30, props, &st, FALSE);
  g_assert_cmpuint (st.cars, >, 0);
  g_assert_cmpuint (st.cars, ==, st.objects);   /* nothing else */

  g_remove (path);
  g_free (props);
  g_free (path);
  g_free (ini);
  g_free (t1);
  g_free (models);
  g_free (text);
}

/* Detector -> tracker -> secondary classifier (configs/yolov8n_cls.ini):
 * vehicles get an ImageNet label from the classifier, nothing else does. */
static void
test_secondary_classifier (void)
{
  Stats st;
  gchar *cls_cfg = g_build_filename (root, "configs", "yolov8n_cls.ini",
      NULL);
  gchar *cls_model = g_build_filename (root, "models",
      "yolov8n-cls.mlpackage", NULL);
  gchar *props;

  if (!have_assets ())
    goto out;
  if (!g_file_test (cls_model, G_FILE_TEST_IS_DIR)) {
    g_test_skip ("needs models/yolov8n-cls.mlpackage "
        "(tools/export_yolo.sh yolov8n-cls)");
    goto out;
  }
  props = g_strdup_printf ("config-file=%s ! mltracker ! mlinfer "
      "config-file=%s", config, cls_cfg);
  run (1, 60, props, &st, FALSE);
  g_free (props);
  g_assert_cmpuint (st.cars, >, 0);
  g_assert_cmpuint (st.classified, >, st.cars / 4);
  g_assert_cmpuint (st.bad_classified, ==, 0);
out:
  g_free (cls_cfg);
  g_free (cls_model);
}

/* DETR-style detectors through the same element (parser rtdetr, no NMS,
 * stretch): RT-DETR-L and DEIM-N, skipped when not exported. */
static void
run_detr (const gchar *ini, const gchar *model_dir, const gchar *export)
{
  Stats st;
  gchar *cfg = g_build_filename (root, "configs", ini, NULL);
  gchar *model = g_build_filename (root, "models", model_dir, NULL);
  gchar *props;

  if (!have_assets ())
    goto out;
  if (!g_file_test (model, G_FILE_TEST_IS_DIR)) {
    gchar *why = g_strdup_printf ("needs models/%s (%s)", model_dir, export);
    g_test_skip (why);
    g_free (why);
    goto out;
  }
  props = g_strdup_printf ("config-file=%s", cfg);
  run (1, 10, props, &st, FALSE);
  g_free (props);
  g_assert_cmpuint (st.inferred, ==, st.frames);
  g_assert_cmpuint (st.cars, >=, 10);           /* several per frame */
  g_assert_cmpuint (st.persons, >=, 10);
  g_assert_cmpuint (st.bad_boxes, ==, 0);
  g_assert_cmpuint (st.bad_component, ==, 0);
out:
  g_free (cfg);
  g_free (model);
}

static void
test_rtdetr (void)
{
  run_detr ("rtdetr_l.ini", "rtdetr-l.mlpackage",
      "tools/export_yolo.sh rtdetr-l");
}

static void
test_deim (void)
{
  run_detr ("deim_n.ini", "deim-n.mlpackage", "tools/export_deim.sh n");
}

static gint
by_left (gconstpointer a, gconstpointer b)
{
  const MLObjectMeta *x = *(MLObjectMeta * const *) a;
  const MLObjectMeta *y = *(MLObjectMeta * const *) b;
  return x->rect.left < y->rect.left ? -1 : x->rect.left > y->rect.left;
}

/* PP-OCRv5 det (primary) + rec (secondary, ctc): text rendered by
 * textoverlay is found and read. */
static void
test_ocr (void)
{
  gchar *det = g_build_filename (root, "configs", "ppocrv5_det.ini", NULL);
  gchar *rec = g_build_filename (root, "configs", "ppocrv5_rec_en.ini", NULL);
  gchar *m1 = g_build_filename (root, "models", "ppocrv5_det.mlpackage", NULL);
  gchar *m2 = g_build_filename (root, "models", "ppocrv5_rec_en.mlpackage",
      NULL);
  gchar *desc;
  GError *err = NULL;
  GstElement *pipe, *sink;
  GstSample *s;
  guint frames = 0, read_ok = 0, texts = 0;

  if (!g_file_test (m1, G_FILE_TEST_IS_DIR) ||
      !g_file_test (m2, G_FILE_TEST_IS_DIR)) {
    g_test_skip ("needs models/ppocrv5_det.mlpackage and "
        "ppocrv5_rec_en.mlpackage (tools/export_ppocr.sh)");
    goto out;
  }
  desc = g_strdup_printf ("videotestsrc num-buffers=10 pattern=white ! "
      "video/x-raw,width=1280,height=720,framerate=30/1 ! textoverlay "
      "text=\"MLStream 2026\" font-desc=\"Sans Bold 64\" color=0xff000000 "
      "shaded-background=false ! videoconvert ! video/x-raw,format=NV12 ! "
      "mlupload ! m.sink_0 mlstreammux name=m width=1280 height=720 ! "
      "mlinfer config-file=%s ! mlinfer config-file=%s ! appsink name=sink "
      "sync=false", det, rec);
  pipe = gst_parse_launch (desc, &err);
  g_free (desc);
  g_assert_no_error (err);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
              30 * GST_SECOND))) {
    MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta
        (gst_sample_get_buffer (s)), 0);
    GPtrArray *objs = g_ptr_array_new ();
    GString *line = g_string_new (NULL);

    frames++;
    for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
      MLObjectMeta *o = ml_frame_meta_get_object (f, i);
      g_assert_cmpstr (o->label, ==, "text");
      g_assert_cmpint (o->unique_component_id, ==, 3);
      g_ptr_array_add (objs, o);
      texts++;
    }
    /* a wide word gap may split the line in two boxes: read left to right */
    g_ptr_array_sort (objs, by_left);
    for (guint i = 0; i < objs->len; i++) {
      MLObjectMeta *o = g_ptr_array_index (objs, i);
      if (ml_object_meta_get_num_classifications (o))
        g_string_append_printf (line, "%s%s", i ? " " : "",
            ml_object_meta_get_classification (o, 0)->label);
    }
    if (g_str_equal (line->str, "MLStream 2026"))
      read_ok++;
    g_string_free (line, TRUE);
    g_ptr_array_unref (objs);
    gst_sample_unref (s);
  }
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_assert_cmpuint (frames, ==, 10);
  g_assert_cmpuint (texts, >=, 10);
  g_assert_cmpuint (read_ok, ==, 10);
out:
  g_free (det);
  g_free (rec);
  g_free (m1);
  g_free (m2);
}

static void
test_bad_config (void)
{
  Stats st;

  if (!have_assets ())
    return;
  run (1, 5, "config-file=/nonexistent/x.ini", &st, TRUE);
  g_assert_cmpuint (st.frames, ==, 0);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  root = g_strdup (g_getenv ("MLSTREAM_ROOT") ? g_getenv ("MLSTREAM_ROOT") :
      ".");
  config = g_build_filename (root, "configs", "yolov8n.ini", NULL);
  clip = g_build_filename (root, "samples", "deepstream", "sample_720p.mp4",
      NULL);

  g_test_add_func ("/mlinfer/detects-cars-and-people",
      test_detects_cars_and_people);
  g_test_add_func ("/mlinfer/batch8-consistent", test_batch8_consistent);
  g_test_add_func ("/mlinfer/interval", test_interval);
  g_test_add_func ("/mlinfer/filter-classes", test_filter_classes);
  g_test_add_func ("/mlinfer/secondary-classifier",
      test_secondary_classifier);
  g_test_add_func ("/mlinfer/rtdetr", test_rtdetr);
  g_test_add_func ("/mlinfer/deim", test_deim);
  g_test_add_func ("/mlinfer/ocr", test_ocr);
  g_test_add_func ("/mlinfer/bad-config", test_bad_config);
  return g_test_run ();
}
