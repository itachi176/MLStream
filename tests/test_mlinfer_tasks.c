/*
 * mlinfer's factories and tasks without a real model: the test registers
 * its own backend ("fake", an MLInferBackend subclass returning fixed
 * scores) and parser, which is exactly how an application or a
 * custom-lib-path library extends mlinfer.
 *
 *   - task factory: built-ins, unknown names, a subclass of the classifier
 *   - classifier task: softmax / sigmoid, top-k, threshold, labels
 *   - malformed config values are errors
 *   - pipeline, secondary classifier: operate-on-gie-id / class ids / min
 *     size, results cached per tracked object (secondary-reinfer-interval)
 *   - pipeline, primary classifier: results on the frame
 *   - pipeline, secondary detector: child objects mapped into the crop
 */
#include <glib/gstdio.h>
#include <string.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlinferbackend.h>
#include <mlstream/mlinfertask.h>

/* ---- fake backend: 64x64 input, one float32 [3] output ------------------ */

static const gfloat fake_scores[3] = { 0.1f, 0.7f, 0.2f };
static const gchar *fake_labels[] = { "a", "b", "c", NULL };
static gint fake_inputs;        /* images predicted, all instances */
/* scores for each input in turn, over and over; 0 of them: fake_scores */
static gfloat fake_script[6][3];
static guint fake_script_len;

typedef struct {
  MLInferBackend parent;
  gboolean loaded;
} FakeBackend;

typedef struct {
  MLInferBackendClass parent_class;
} FakeBackendClass;

G_DEFINE_TYPE (FakeBackend, fake_backend, ML_TYPE_INFER_BACKEND);

static gboolean
fake_load (MLInferBackend *b, const gchar *path, GKeyFile *kf, GError **err)
{
  (void) path;
  (void) err;
  /* backend-specific keys come from the same config file */
  g_assert_true (g_key_file_has_group (kf, "model"));
  ((FakeBackend *) b)->loaded = TRUE;
  return TRUE;
}

static void
fake_input_info (MLInferBackend *b, MLInferInputInfo *info)
{
  (void) b;
  info->width = 64;
  info->height = 64;
}

static const gchar *const *
fake_get_labels (MLInferBackend *b)
{
  (void) b;
  return fake_labels;
}

static gboolean
fake_predict (MLInferBackend *b, const CVPixelBufferRef *inputs, guint n,
    MLInferOutputFunc func, gpointer user_data, GError **err)
{
  MLTensor t = { "scores", ML_TENSOR_FLOAT32, 2, {1, 3}, {3, 1},
    fake_scores
  };

  (void) inputs;
  (void) err;
  g_assert_true (((FakeBackend *) b)->loaded);
  g_assert_cmpuint (n, >=, 1);
  for (guint i = 0; i < n; i++) {
    guint k = (guint) g_atomic_int_add (&fake_inputs, 1);
    if (fake_script_len)
      t.data = fake_script[k % fake_script_len];
    func (i, &t, 1, user_data);
  }
  return TRUE;
}

static void
fake_backend_class_init (FakeBackendClass *k)
{
  k->parent_class.load = fake_load;
  k->parent_class.get_input_info = fake_input_info;
  k->parent_class.get_labels = fake_get_labels;
  k->parent_class.predict = fake_predict;
}

static void
fake_backend_init (FakeBackend *b)
{
  (void) b;
}

/* ---- a parser: one box covering the whole model input ------------------ */

static gboolean
parse_whole (const MLTensor *outputs, guint n, const MLNetworkInfo *net,
    const MLDetectorParams *params, MLDetectionList *out)
{
  MLDetection d = { {0, 0, (gfloat) net->width, (gfloat) net->height}, 0,
    0.9f
  };
  (void) outputs;
  (void) n;
  (void) params;
  ml_detection_list_add (out, &d);
  return TRUE;
}

/* ---- a classifier subclass (inheritance) -------------------------------- */

static gint sub_calls;

/* The classifier's structs are private: register the subclass with the
 * parent's sizes (what G_DEFINE_TYPE does with a public parent). */
static GType sub_classifier_get_type (void);

static gboolean
sub_process (MLInferTask *t, const MLTensor *o, guint n,
    const MLInferTaskInput *in, GError **err)
{
  MLInferTaskClass *parent = g_type_class_peek (ML_TYPE_CLASSIFIER_TASK);
  g_atomic_int_inc (&sub_calls);
  return parent->process (t, o, n, in, err);    /* chain up */
}

static void
sub_classifier_class_init (gpointer k, gpointer data)
{
  (void) data;
  ((MLInferTaskClass *) k)->process = sub_process;
}

static GType
sub_classifier_get_type (void)
{
  static gsize type = 0;
  if (g_once_init_enter (&type)) {
    GTypeQuery q;
    GType t;
    g_type_query (ML_TYPE_CLASSIFIER_TASK, &q);
    t = g_type_register_static_simple (ML_TYPE_CLASSIFIER_TASK,
        "TestSubClassifier", q.class_size, sub_classifier_class_init,
        q.instance_size, NULL, 0);
    g_once_init_leave (&type, t);
  }
  return type;
}

/* ======================================================================== */

static void
test_task_factory (void)
{
  GError *err = NULL;
  gchar **names = ml_infer_task_list ();
  MLInferTask *t;

  g_assert_true (g_strv_contains ((const gchar * const *) names, "detector"));
  g_assert_true (g_strv_contains ((const gchar * const *) names,
          "classifier"));
  g_strfreev (names);

  g_assert_null (ml_infer_task_new ("segmentation-x", &err));
  g_assert_nonnull (strstr (err->message, "known: "));
  g_clear_error (&err);

  g_assert_null (ml_infer_backend_new ("nope", &err));
  g_assert_nonnull (strstr (err->message, "unknown backend 'nope'"));
  g_clear_error (&err);

  t = ml_infer_task_new ("sub-classifier", NULL);
  g_assert_true (g_type_is_a (G_OBJECT_TYPE (t), ML_TYPE_CLASSIFIER_TASK));
  g_object_unref (t);
}

static MLInferTask *
classifier (const gchar *ini)
{
  GKeyFile *kf = g_key_file_new ();
  MLInferTask *t = ml_infer_task_new ("classifier", NULL);
  GError *err = NULL;

  g_assert_true (g_key_file_load_from_data (kf, ini, -1, 0, NULL));
  g_assert_true (ml_infer_task_configure (t, kf, "test.ini", &err));
  g_assert_no_error (err);
  g_key_file_unref (kf);
  return t;
}

static void
test_classifier_task (void)
{
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *b = ml_buffer_add_batch_meta (buf, 1);
  MLFrameMeta *f = ml_batch_meta_acquire_frame (b);
  MLObjectMeta *o = ml_batch_meta_acquire_object (b);
  MLNetworkInfo net = { 0 };
  const gfloat logits[4] = { 1.0f, 3.0f, 2.0f, -1.0f };
  MLTensor t = { "out", ML_TENSOR_FLOAT32, 4, {1, 4, 1, 1}, {4, 1, 1, 1},
    logits
  };
  const gfloat features[2 * 8 * 8] = { 0 };
  MLTensor map = { "features", ML_TENSOR_FLOAT32, 4, {1, 2, 8, 8},
    {128, 64, 8, 1}, features
  };
  MLTensor both[] = { map, t };
  const gchar *labels[] = { "w", "x", "y", "z", NULL };
  MLInferTaskInput in = { f, o, &net, 5, labels };
  const MLClassification *c;
  MLInferTask *task;
  GKeyFile *kf = g_key_file_new ();
  GError *err = NULL;

  ml_batch_meta_add_frame (b, f);
  ml_frame_meta_add_object (f, o);

  /* softmax, top-2 */
  task = classifier ("[classifier]\nactivation=softmax\ntop-k=2\n"
      "threshold=0.2\n");
  g_assert_true (ml_infer_task_process (task, &t, 1, &in, NULL));
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 2);
  c = ml_object_meta_get_classification (o, 0);
  g_assert_cmpint (c->class_id, ==, 1);
  g_assert_cmpstr (c->label, ==, "x");
  g_assert_cmpint (c->unique_component_id, ==, 5);
  g_assert_cmpfloat_with_epsilon (c->confidence, 0.6572f, 1e-3);
  g_assert_cmpstr (ml_object_meta_get_classification (o, 1)->label, ==, "y");
  g_object_unref (task);

  /* threshold cuts the second one; on the frame when there is no object */
  ml_object_meta_clear_classifications (o, -1);
  task = classifier ("[classifier]\nactivation=softmax\ntop-k=3\n"
      "threshold=0.5\n");
  in.object = NULL;
  g_assert_true (ml_infer_task_process (task, &t, 1, &in, NULL));
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 0);
  g_assert_cmpuint (ml_frame_meta_get_num_classifications (f), ==, 1);
  g_object_unref (task);

  /* sigmoid: multi-label */
  ml_frame_meta_clear_classifications (f, -1);
  task = classifier ("[classifier]\nactivation=sigmoid\ntop-k=4\n"
      "threshold=0.7\n");
  g_assert_true (ml_infer_task_process (task, &t, 1, &in, NULL));
  g_assert_cmpuint (ml_frame_meta_get_num_classifications (f), ==, 3);
  g_object_unref (task);

  /* a feature map is not a list of scores: the other output is, and alone it
   * is an error */
  ml_frame_meta_clear_classifications (f, -1);
  task = classifier ("[classifier]\nactivation=softmax\n");
  g_assert_true (ml_infer_task_process (task, both, 2, &in, NULL));
  g_assert_cmpuint (ml_frame_meta_get_num_classifications (f), ==, 1);
  g_assert_false (ml_infer_task_process (task, &map, 1, &in, &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_object_unref (task);
  task = classifier ("[classifier]\noutput-name=features\n");
  g_assert_false (ml_infer_task_process (task, both, 2, &in, &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_object_unref (task);

  /* errors: bad activation, missing output */
  task = ml_infer_task_new ("classifier", NULL);
  g_key_file_load_from_data (kf, "[classifier]\nactivation=relu\n", -1, 0,
      NULL);
  g_assert_false (ml_infer_task_configure (task, kf, "t.ini", &err));
  g_clear_error (&err);
  g_key_file_load_from_data (kf, "[classifier]\noutput-name=nope\n", -1, 0,
      NULL);
  g_assert_true (ml_infer_task_configure (task, kf, "t.ini", NULL));
  g_assert_false (ml_infer_task_process (task, &t, 1, &in, &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_object_unref (task);

  g_key_file_unref (kf);
  gst_buffer_unref (buf);
}

/* CTC: greedy decoding, repeats merged, blanks dropped, the class after
 * the dictionary is a space, confidence threshold, UTF-8 safe cut. */
static void
test_ctc_task (void)
{
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *b = ml_buffer_add_batch_meta (buf, 1);
  MLFrameMeta *f = ml_batch_meta_acquire_frame (b);
  MLObjectMeta *o = ml_batch_meta_acquire_object (b);
  MLNetworkInfo net = { 0 };
  const gchar *dict[] = { "a", "b", "c", NULL };
  /* classes: 0 blank, 1 a, 2 b, 3 c, 4 space; steps: a a _ b ' ' c c _ */
  const gint seq[8] = { 1, 1, 0, 2, 4, 3, 3, 0 };
  gfloat probs[8 * 5] = { 0 };
  MLTensor t = { "out", ML_TENSOR_FLOAT32, 3, {1, 8, 5}, {40, 5, 1}, probs };
  MLInferTaskInput in = { f, o, &net, 4, dict };
  GKeyFile *kf = g_key_file_new ();
  MLInferTask *task = ml_infer_task_new ("ctc", NULL);
  const MLClassification *c;

  ml_batch_meta_add_frame (b, f);
  ml_frame_meta_add_object (f, o);
  for (gint i = 0; i < 8; i++) {
    for (gint k = 0; k < 5; k++)
      probs[i * 5 + k] = 0.05f;
    probs[i * 5 + seq[i]] = 0.8f;
  }
  g_assert_true (ml_infer_task_configure (task, kf, "t.ini", NULL));
  g_assert_true (ml_infer_task_process (task, &t, 1, &in, NULL));
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 1);
  c = ml_object_meta_get_classification (o, 0);
  g_assert_cmpstr (c->label, ==, "ab c");
  g_assert_cmpint (c->unique_component_id, ==, 4);
  g_assert_cmpfloat_with_epsilon (c->confidence, 0.8f, 1e-6);

  /* under the threshold: nothing */
  g_key_file_load_from_data (kf, "[ctc]\nthreshold=0.9\n", -1, 0, NULL);
  ml_object_meta_clear_classifications (o, -1);
  g_assert_true (ml_infer_task_configure (task, kf, "t.ini", NULL));
  g_assert_true (ml_infer_task_process (task, &t, 1, &in, NULL));
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 0);
  g_object_unref (task);

  /* long multi-byte text: cut at a character boundary, valid UTF-8 */
  {
    const gchar *wide[] = { "\xe6\x96\x87", NULL };     /* 3-byte char */
    gfloat p2[60 * 2];
    MLTensor t2 = { "out", ML_TENSOR_FLOAT32, 3, {1, 60, 2}, {120, 2, 1}, p2 };
    MLInferTaskInput in2 = { f, NULL, &net, 4, wide };
    task = ml_infer_task_new ("ctc", NULL);
    g_key_file_load_from_data (kf, "[ctc]\nthreshold=0\n", -1, 0, NULL);
    g_assert_true (ml_infer_task_configure (task, kf, "t.ini", NULL));
    for (gint i = 0; i < 60; i++) {   /* alternate char / blank: 30 chars */
      p2[i * 2] = i % 2 ? 0.9f : 0.1f;
      p2[i * 2 + 1] = i % 2 ? 0.1f : 0.9f;
    }
    g_assert_true (ml_infer_task_process (task, &t2, 1, &in2, NULL));
    c = ml_frame_meta_get_classification (f, 0);
    g_assert_cmpuint (strlen (c->label), ==, 30 * 3);       /* fits */
    g_assert_true (g_utf8_validate (c->label, -1, NULL));
    {                                 /* 50 chars = 150 bytes > 127 */
      gfloat p3[100 * 2];
      MLTensor t3 = { "out", ML_TENSOR_FLOAT32, 3, {1, 100, 2}, {200, 2, 1},
        p3
      };
      for (gint i = 0; i < 100; i++) {
        p3[i * 2] = i % 2 ? 0.9f : 0.1f;
        p3[i * 2 + 1] = i % 2 ? 0.1f : 0.9f;
      }
      ml_frame_meta_clear_classifications (f, -1);
      g_assert_true (ml_infer_task_process (task, &t3, 1, &in2, NULL));
      c = ml_frame_meta_get_classification (f, 0);
      g_assert_cmpuint (strlen (c->label), ==, 42 * 3);     /* 126 <= 127 */
      g_assert_true (g_utf8_validate (c->label, -1, NULL));
    }
    g_object_unref (task);
  }

  g_key_file_unref (kf);
  gst_buffer_unref (buf);
}

/* A malformed value is an error, not silently the default (or a class 0);
 * spaces around a value are fine. */
static void
test_config_values (void)
{
  const struct {
    const gchar *task, *ini, *error;    /* error: NULL = accepted */
  } cases[] = {
    {"classifier", "[classifier]\nthreshold= 0.3 \ntop-k=2 \n", NULL},
    {"classifier", "[classifier]\nthreshold=\n", NULL},
    {"classifier", "[classifier]\nthreshold=0.3 ; note\n",
        "[classifier] threshold=0.3 ; note: expected a number (a comment"},
    {"classifier", "[classifier]\nthreshold=0,3\n", "expected a number"},
    {"classifier", "[classifier]\ntop-k=two\n", "[classifier] top-k=two"},
    {"classifier", "[classifier]\ntop-k=1 000\n",
        "[classifier] top-k=1 000: expected a whole number"},
    {"classifier", "[classifier]\nactivation=none ; or softmax\n",
        "expected none, softmax or sigmoid (a comment"},
    {"ctc", "[ctc]\nuse-space-char=true ; note\n", "expected true or false"},
    {"detector", "[detector]\nfilter-classes=2 ; 3;5;\n", NULL},
    {"detector", "[detector]\nfilter-classes=2;3 ; car, bus\n",
        "[detector] filter-classes=2;3 ; car, bus: expected whole numbers"},
    {"detector", "[parser]\nname=db\nunclip-ratio=1.5\n", NULL},
    {"detector", "[parser]\nname=db\nunclip-ratio=1.5 ; note\n",
        "[parser] unclip-ratio="},
  };

  for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
    GKeyFile *kf = g_key_file_new ();
    MLInferTask *t = ml_infer_task_new (cases[i].task, NULL);
    GError *err = NULL;
    gboolean ok;

    g_assert_true (g_key_file_load_from_data (kf, cases[i].ini, -1, 0, NULL));
    ok = ml_infer_task_configure (t, kf, "t.ini", &err);
    if (ok != (cases[i].error == NULL) ||
        (err && !strstr (err->message, cases[i].error)))
      g_error ("%s: %s", cases[i].ini, err ? err->message : "accepted");
    g_clear_error (&err);
    g_object_unref (t);
    g_key_file_unref (kf);
  }
}

/* ---- pipelines ---------------------------------------------------------- */

/* Objects injected on every frame, as a detector + tracker would leave
 * them (unique-id 1): 0 = car 128x96 tracked id 1, 1 = person (other
 * class), 2 = tiny car, 3 = square car 64x64 at (200, 100), id 4. */
/* to change what inject() made */
static void (*inject_more) (MLFrameMeta *f);

static GstPadProbeReturn
inject (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
  const struct {
    gint cls;
    MLRect r;
    guint64 id;
  } objs[] = {
    {2, {10, 10, 128, 96}, 1},
    {0, {150, 10, 60, 120}, 2},
    {2, {10, 150, 12, 10}, 3},
    {2, {200, 100, 64, 64}, 4},
  };

  (void) pad;
  (void) data;
  for (guint i = 0; i < G_N_ELEMENTS (objs); i++) {
    MLObjectMeta *o = ml_batch_meta_acquire_object (b);
    o->unique_component_id = 1;
    o->class_id = objs[i].cls;
    o->confidence = 0.9f;
    o->rect = o->detector_rect = objs[i].r;
    o->object_id = objs[i].id;
    ml_object_meta_set_label (o, objs[i].cls ? "car" : "person");
    ml_frame_meta_add_object (f, o);
  }
  f->infer_done = TRUE;
  if (inject_more)
    inject_more (f);
  return GST_PAD_PROBE_OK;
}

typedef void (*CheckFunc) (MLFrameMeta *f, gpointer data);

static gchar *
write_config (const gchar *body)
{
  gchar *path = g_build_filename (g_get_tmp_dir (), "mlinfer-tasks.ini",
      NULL);
  gchar *ini = g_strconcat ("[model]\nbackend=fake\n"
      "model-location=/nonexistent/fake.model\n", body, NULL);
  g_file_set_contents (path, ini, -1, NULL);
  g_free (ini);
  return path;
}

/* More properties for mlinfer; ' stands for \". */
static const gchar *infer_props = "";
/* A seek to the first image before the start, and one after the last. */
static gboolean play_twice;

static void
seek_to_start (GstElement *pipe, guint frames)
{
  g_assert_true (gst_element_seek (pipe, 1.0, GST_FORMAT_TIME,
          GST_SEEK_FLAG_FLUSH, GST_SEEK_TYPE_SET, 0, GST_SEEK_TYPE_SET,
          gst_util_uint64_scale (frames, GST_SECOND, 30)));
}

static guint
run (const gchar *config_body, guint frames, CheckFunc check, gpointer data)
{
  gchar **parts = g_strsplit (infer_props, "'", -1);
  gchar *props = g_strjoinv ("\\\"", parts);
  gchar *path = write_config (config_body);
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=%d ! "
      "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
      "mlupload ! m.sink_0 mlstreammux name=m width=320 height=240 ! "
      "identity name=inj ! mlinfer name=infer config-file=%s %s ! "
      "appsink name=sink sync=false", play_twice ? -1 : (gint) frames, path,
      props);
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch (desc, &err), *inj, *sink;
  GstBus *bus;
  GstPad *pad;
  GstSample *s;
  gboolean again = play_twice;
  guint n = 0;

  g_strfreev (parts);
  g_free (props);
  g_assert_no_error (err);
  inj = gst_bin_get_by_name (GST_BIN (pipe), "inj");
  pad = gst_element_get_static_pad (inj, "src");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, inject, NULL, NULL);
  gst_object_unref (pad);
  gst_object_unref (inj);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  bus = gst_element_get_bus (pipe);
  if (again) {
    gst_element_set_state (pipe, GST_STATE_PAUSED);
    gst_element_get_state (pipe, NULL, NULL, 5 * GST_SECOND);
    seek_to_start (pipe, frames);
  }
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (gint idle = 0; idle < 100;) {
    GstMessage *m;
    s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), GST_SECOND / 10);
    if (s) {
      MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
      check (ml_batch_meta_get_frame (b, 0), data);
      n++;
      gst_sample_unref (s);
      idle = 0;
      if (again && n == frames) {
        again = FALSE;
        seek_to_start (pipe, frames);
      }
      continue;
    }
    if (gst_app_sink_is_eos (GST_APP_SINK (sink)))
      break;
    m = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR);
    if (m) {                    /* expected by test_bad_configs */
      gst_message_unref (m);
      break;
    }
    idle++;
  }
  gst_object_unref (bus);
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_remove (path);
  g_free (path);
  g_free (desc);
  return n;
}

/* data: the label expected on the two selected cars */
static void
check_secondary (MLFrameMeta *f, gpointer data)
{
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    guint nc = ml_object_meta_get_num_classifications (o);
    if (o->object_id == 1 || o->object_id == 4) {
      const MLClassification *c;
      g_assert_cmpuint (nc, ==, 1);     /* replaced, never appended */
      c = ml_object_meta_get_classification (o, 0);
      g_assert_cmpstr (c->label, ==, data);
      g_assert_cmpint (c->unique_component_id, ==, 2);
      g_assert_cmpfloat_with_epsilon (c->confidence, 0.7f, 1e-6);
    } else {
      g_assert_cmpuint (nc, ==, 0);     /* other class, too small */
    }
  }
}

#define SECONDARY_AS(task) "[inference]\nnetwork-type=" task "\n" \
    "process-mode=secondary\nunique-id=2\noperate-on-gie-id=1\n" \
    "operate-on-class-ids=2\ninput-object-min-width=32\n" \
    "input-object-min-height=32\n"
#define SECONDARY SECONDARY_AS ("classifier")

static void
test_secondary_classifier (void)
{
  /* every frame: 2 objects classified per frame */
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (SECONDARY "[classifier]\nthreshold=0.5\n", 30,
          check_secondary, "b"), ==, 30);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 60);

  /* tracked objects: inferred on frames 0, 10, 20 only, results reused */
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (SECONDARY "secondary-reinfer-interval=10\n"
          "[classifier]\nthreshold=0.5\n", 30, check_secondary, "b"), ==, 30);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 6);

  /* with interval=4 the cache still labels the skipped batches */
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (SECONDARY "interval=4\n"
          "secondary-reinfer-interval=10\n[classifier]\nthreshold=0.5\n", 30,
          check_secondary, "b"), ==, 30);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 6);

  /* a subclass, by name */
  ml_infer_task_register ("sub-classifier", sub_classifier_get_type ());
  g_atomic_int_set (&sub_calls, 0);
  run ("[inference]\nnetwork-type=sub-classifier\nprocess-mode=secondary\n"
      "unique-id=2\noperate-on-class-ids=2\ninput-object-min-width=32\n"
      "input-object-min-height=32\n", 5, check_secondary, "b");
  g_assert_cmpint (g_atomic_int_get (&sub_calls), ==, 10);
}

/* Text recognition reuses its results the same way. The fake scores read as
 * one CTC step: class 1 = line 0 of the labels. */
static void
check_turn (MLFrameMeta *f, gpointer data)
{
  MLObjectMeta *o = ml_frame_meta_get_object (f, 0);

  /* one image in five, from the first on */
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==,
      f->frame_num % 5 == 0);
  g_assert_cmpint (f->frame_num, ==, (*(gint *) data)++ % 18);
}

/* After a seek the interval begins again. */
static void
test_seek (void)
{
  gint n = 0;

  play_twice = TRUE;
  g_assert_cmpuint (run (SECONDARY "interval=4\n[classifier]\nthreshold=0.5\n",
          18, check_turn, &n), ==, 36);
  play_twice = FALSE;
}

static void
test_secondary_ctc (void)
{
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (SECONDARY_AS ("ctc")
          "secondary-reinfer-interval=10\n", 30, check_secondary, "a"), ==,
      30);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 6);
}

static void
check_primary (MLFrameMeta *f, gpointer data)
{
  (void) data;
  g_assert_cmpuint (ml_frame_meta_get_num_classifications (f), ==, 1);
  g_assert_cmpstr (ml_frame_meta_get_classification (f, 0)->label, ==, "b");
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++)
    g_assert_cmpuint (ml_object_meta_get_num_classifications
        (ml_frame_meta_get_object (f, i)), ==, 0);
}

static void
test_primary_classifier (void)
{
  g_assert_cmpuint (run ("[inference]\nnetwork-type=classifier\n"
          "[classifier]\nthreshold=0.5\n", 10, check_primary, NULL), ==, 10);
}

static void
check_secondary_detector (MLFrameMeta *f, gpointer data)
{
  guint children = 0;

  (void) data;
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    if (!o->parent)
      continue;
    children++;
    /* a box covering the whole (letterboxed) crop maps back onto the
     * object it was cropped from */
    g_assert_true (o->parent->object_id == 1 || o->parent->object_id == 4);
    g_assert_cmpint (o->unique_component_id, ==, 3);
    g_assert_cmpstr (o->label, ==, "a");
    g_assert_cmpfloat_with_epsilon (o->rect.left, o->parent->rect.left, 0.01f);
    g_assert_cmpfloat_with_epsilon (o->rect.top, o->parent->rect.top, 0.01f);
    g_assert_cmpfloat_with_epsilon (o->rect.width, o->parent->rect.width,
        0.01f);
    g_assert_cmpfloat_with_epsilon (o->rect.height, o->parent->rect.height,
        0.01f);
  }
  g_assert_cmpuint (children, ==, 2);   /* cars 1 and 4, not tiny 3 */
}

static void
test_secondary_detector (void)
{
  ml_infer_register_detector_parser ("whole", parse_whole);
  g_assert_cmpuint (run ("[inference]\nnetwork-type=detector\n"
          "process-mode=secondary\nunique-id=3\noperate-on-gie-id=1\n"
          "operate-on-class-ids=2\ninput-object-min-width=60\n"
          "input-object-min-height=60\n[parser]\nname=whole\n", 5,
          check_secondary_detector, NULL), ==, 5);
}

static void
check_nothing (MLFrameMeta *f, gpointer data)
{
  (void) f;
  (void) data;
}

static void
test_bad_configs (void)
{
  /* each fails at start: no frame comes out */
  const gchar *bad[] = {
    "[inference]\nnetwork-type=pose-x\n",
    "[inference]\nprocess-mode=tertiary\n",
    "[inference]\nprocess-mode=secondary\n[preprocess]\nscaler=vt\n",
    "[inference]\nnetwork-type=classifier\n[classifier]\nactivation=x\n",
    ("[inference]\nprocess-mode=secondary\n"
        "operate-on-class-ids=2;3 ; car, bus\n"),
    "[inference]\ninterval=often\n",
    "[preprocess]\nscaling=letterbox ; or stretch\n",
  };
  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    g_assert_cmpuint (run (bad[i], 3, check_nothing, NULL), ==, 0);
}

/* ---- as a node of a flow ------------------------------------------------ */

static GQuark
q (const gchar *s)
{
  return g_quark_from_string (s);
}

/* Port 0: images 0, 4, 8, 12 with cars 1 and 3 and the person. */
static void
mark_some (MLFrameMeta *f)
{
  if (f->frame_num % 4)
    return;
  ml_frame_meta_mark (f, 0);
  for (guint i = 0; i < 3; i++)
    ml_object_meta_mark (ml_frame_meta_get_object (f, i), 0);
}

static void
check_unmarked (MLFrameMeta *f, gpointer data)
{
  (void) data;
  g_assert_cmpuint (ml_frame_meta_get_marks (f), ==, 0);
  g_assert_cmpuint (ml_frame_meta_get_num_values (f), ==, 0);
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    g_assert_cmpuint (ml_object_meta_get_marks (o), ==, 0);
    g_assert_cmpuint (ml_object_meta_get_num_values (o), ==, 0);
  }
}

static void
check_flow_classifier (MLFrameMeta *f, gpointer data)
{
  gboolean in = f->frame_num % 4 == 0;
  /* interval=1 counts the images that came in: runs on 0 and 8 */
  gboolean ran = f->frame_num % 8 == 0;

  (void) data;
  g_assert_cmpuint (ml_frame_meta_get_marks (f), ==, in ? 1 | 1 << 5 : 0);
  g_assert_true (ml_frame_meta_has_ran (f, ML_PORT_MASK (2)) == ran);
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    MLValue v;
    gboolean has = ml_object_meta_get_value (o, q ("kind"), 0, &v);

    /* everything that came in goes on, looked at or not */
    g_assert_true (ml_object_meta_has_mark (o, 1 << 5) == (in && i < 3));
    g_assert_true (has == (ran && i == 0));
    g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, has);
    if (has) {
      g_assert_cmpstr (v.text, ==, "b");
      g_assert_cmpfloat_with_epsilon (v.score, 0.7f, 1e-6);
      g_assert_cmpuint (v.node, ==, 5);
    }
  }
}

static void
test_marks_and_values (void)
{
  run (SECONDARY "[classifier]\nthreshold=0.5\n", 4, check_unmarked, NULL);

  inject_more = mark_some;
  infer_props = "in-marks=1 out-port=5 value-name=kind interval=1";
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (SECONDARY "[classifier]\nthreshold=0.5\n", 16,
          check_flow_classifier, NULL), ==, 16);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 2);
  inject_more = NULL;
  infer_props = "";
}

static void
check_flow_frame (MLFrameMeta *f, gpointer data)
{
  MLValue v;

  (void) data;
  g_assert_true (ml_frame_meta_get_value (f, q ("scene"), ML_PORT_MASK (3),
          &v));
  g_assert_cmpstr (v.text, ==, "b");
  for (guint i = 0; i < 4; i++)
    g_assert_cmpuint (ml_object_meta_get_num_values (ml_frame_meta_get_object
            (f, i)), ==, 0);
}

/* The camera's own picture is twice as large: the tiny car is 24x20 there. */
static void
large_source (MLFrameMeta *f)
{
  f->source_width = 640;
  f->source_height = 480;
}

static void
test_sizes (void)
{
#define SMALL "[inference]\nnetwork-type=classifier\nprocess-mode=secondary\n" \
    "unique-id=2\ninput-object-min-width=20\ninput-object-min-height=20\n"
  inject_more = large_source;
  g_atomic_int_set (&fake_inputs, 0);
  run (SMALL, 5, check_nothing, NULL);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 5 * 3);
  infer_props = "out-port=0";   /* in a flow: pixels of the source */
  g_atomic_int_set (&fake_inputs, 0);
  run (SMALL, 5, check_nothing, NULL);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 5 * 4);
  inject_more = NULL;
  infer_props = "";
}

/* data: the region expected, in the 320x240 picture */
static void
check_region (MLFrameMeta *f, gpointer data)
{
  const MLRect *r = data;
  MLObjectMeta *o;

  g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 5);
  o = ml_frame_meta_get_object (f, 4);
  g_assert_null (o->parent);
  g_assert_cmpfloat_with_epsilon (o->rect.left, r->left, 0.01f);
  g_assert_cmpfloat_with_epsilon (o->rect.top, r->top, 0.01f);
  g_assert_cmpfloat_with_epsilon (o->rect.width, r->width, 0.01f);
  g_assert_cmpfloat_with_epsilon (o->rect.height, r->height, 0.01f);
}

/* data: the padding in percent */
static void
check_padded (MLFrameMeta *f, gpointer data)
{
  gfloat pad = *(gfloat *) data / 100;
  guint children = 0;

  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    const MLRect *p = o->parent ? &o->parent->rect : NULL;
    gfloat x0, x1;

    if (!p)
      continue;
    children++;
    x0 = MAX (p->left - pad * p->width, 0);     /* stays in the picture */
    x1 = MIN (p->left + p->width + pad * p->width, 320);
    g_assert_cmpfloat_with_epsilon (o->rect.left, x0, 0.01f);
    g_assert_cmpfloat_with_epsilon (o->rect.width, x1 - x0, 0.01f);
  }
  g_assert_cmpuint (children, ==, 4);
}

/* A bus whose box reaches down to the car before it, and a car far away: the
 * model finds the whole crop of each, so that of the first car twice. */
static void
one_behind (MLFrameMeta *f)
{
  static const MLRect at[] = {
    {60, 20, 150, 150}, {70, 60, 120, 120}, {250, 60, 60, 40}, {72, 62, 116,
          122}
  };
  for (guint i = 0; i < 4; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    o->rect = at[i];
    ml_object_meta_mark (o, 0);
  }
  ml_frame_meta_mark (f, 0);
}

static void
check_nearer (MLFrameMeta *f, gpointer data)
{
  gboolean out[4] = { FALSE };

  (void) data;
  for (guint i = 4; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    for (guint k = 0; k < 4; k++)
      if (o->parent == ml_frame_meta_get_object (f, k))
        out[k] = ml_object_meta_has_mark (o, ML_PORT_MASK (5));
  }
  g_assert_false (out[0]);
  g_assert_false (out[1]);      /* ends as low as 3, but is larger */
  g_assert_true (out[2]);
  g_assert_true (out[3]);
}

#define WHOLE "[inference]\nnetwork-type=detector\n[parser]\nname=whole\n"

static void
check_sure (MLFrameMeta *f, gpointer data)
{
  g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 5);
  g_assert_true (ml_object_meta_has_mark (ml_frame_meta_get_object (f, 4),
          ML_PORT_MASK (5)) == GPOINTER_TO_INT (data));
}

/* What the model is less sure of stays without a mark; what is in two crops
 * goes to one. */
static void
test_marks_of_detector (void)
{
  infer_props = "out-port=5 mark-threshold=0.95";       /* it says 0.9 */
  g_assert_cmpuint (run (WHOLE, 3, check_sure, GINT_TO_POINTER (FALSE)), ==,
      3);
  infer_props = "out-port=5 mark-threshold=0.8";
  g_assert_cmpuint (run (WHOLE, 3, check_sure, GINT_TO_POINTER (TRUE)), ==,
      3);
  inject_more = one_behind;
  infer_props = "in-marks=1 out-port=5";
  g_assert_cmpuint (run ("[inference]\nnetwork-type=detector\n"
          "process-mode=secondary\nunique-id=5\n[parser]\nname=whole\n", 3,
          check_nearer, NULL), ==, 3);
  inject_more = NULL;
  infer_props = "";
}

static void
test_where_to_look (void)
{
  MLRect all = { 0, 0, 320, 240 }, part = { 32, 60, 128, 120 };
  gfloat pad = 20;

  infer_props = "out-port=3 value-name=scene";
  g_assert_cmpuint (run ("[inference]\nnetwork-type=classifier\n", 3,
          check_flow_frame, NULL), ==, 3);
  infer_props = "";
  g_assert_cmpuint (run (WHOLE, 3, check_region, &all), ==, 3);
  /* corners in any order; for another source: the whole picture */
  infer_props = "roi=\"{'*':[[0.5,0.25],[0.1,0.75]]}\"";
  g_assert_cmpuint (run (WHOLE, 3, check_region, &part), ==, 3);
  infer_props = "roi=\"{'0':[[0.1,0.25],[0.5,0.75]],'*':[[0,0],[1,1]]}\"";
  g_assert_cmpuint (run (WHOLE, 3, check_region, &part), ==, 3);
  infer_props = "roi=\"{'1':[[0.1,0.25],[0.5,0.75]]}\"";
  g_assert_cmpuint (run (WHOLE, 3, check_region, &all), ==, 3);
  infer_props = "crop-pad=20";
  g_assert_cmpuint (run ("[inference]\nnetwork-type=detector\n"
          "process-mode=secondary\nunique-id=3\n[parser]\nname=whole\n", 3,
          check_padded, &pad), ==, 3);
  infer_props = "";
}

static void
check_labels (MLFrameMeta *f, gpointer data)
{
  guint found = 0;

  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++)
    found += ml_frame_meta_get_object (f, i)->unique_component_id == 9;
  g_assert_cmpuint (found, ==, *(guint *) data);
}

static void
test_overrides (void)
{
  guint one = 1, none = 0;

  /* a detector by the file, a secondary classifier by the overrides */
  infer_props = "overrides=\"{'inference':{'network-type':'classifier',"
      "'process-mode':'secondary','unique-id':2,'operate-on-class-ids':[2],"
      "'input-object-min-width':32},'classifier':{'threshold':0.5},"
      "'preprocess':{'scaler':null}}\"";
  g_assert_cmpuint (run ("[inference]\nnetwork-type=detector\n"
          "[preprocess]\nscaler=vt\n", 3, check_secondary, "b"), ==, 3);

  /* classes by name: the fake labels are a, b, c, and a is found */
  infer_props = "overrides=\"{'inference':{'unique-id':9},"
      "'detector':{'filter-class-names':['c','a']}}\"";
  g_assert_cmpuint (run (WHOLE, 3, check_labels, &one), ==, 3);
  infer_props = "overrides=\"{'inference':{'unique-id':9},"
      "'detector':{'filter-class-names':['c']}}\"";
  g_assert_cmpuint (run (WHOLE, 3, check_labels, &none), ==, 3);
  infer_props = "";
}

/* What one input reads as: class 1 is "a", 2 is "b", 0 is nothing. */
static void
script (guint i, guint cls, gfloat score)
{
  for (guint k = 0; k < 3; k++)
    fake_script[i][k] = k == cls ? score : 0.1f;
}

typedef struct {
  const gchar *text;            /* of the square car; NULL: none */
  gfloat score;
} Reading;

static void
check_reading (MLFrameMeta *f, gpointer data)
{
  const Reading *r = data;
  MLObjectMeta *o = ml_frame_meta_get_object (f, 3);
  const MLClassification *c;

  g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 4);
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==,
      r->text != NULL);
  if (!r->text)
    return;
  c = ml_object_meta_get_classification (o, 0);
  g_assert_cmpstr (c->label, ==, r->text);
  g_assert_cmpfloat_with_epsilon (c->confidence, r->score, 1e-6);
  g_assert_cmpint (c->unique_component_id, ==, 2);
}

static void
only_square_car (MLFrameMeta *f)
{
  for (guint i = 0; i < 3; i++)
    ml_frame_meta_get_object (f, i)->unique_component_id = 7;
}

static void
test_text_rows (void)
{
#define ROWS(n) SECONDARY_AS ("ctc") "text-rows=" n "\n"
  Reading two = { "a b", 0.6f }, one = { "b", 0.7f }, none = { NULL, 0 };

  inject_more = only_square_car;
  fake_script_len = 3;          /* whole, top, bottom */
  script (0, 2, 0.55f);
  script (1, 1, 0.9f);
  script (2, 2, 0.6f);          /* two lines: as sure as the worse one */
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("auto"), 4, check_reading, &two), ==, 4);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 12);
  script (0, 2, 0.7f);
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("auto"), 4, check_reading, &one), ==, 4);
  script (2, 0, 0.9f);          /* nothing on the lower line */
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("auto"), 4, check_reading, &one), ==, 4);

  /* tracked: read once in 10 images */
  script (0, 2, 0.55f);
  script (2, 2, 0.6f);
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("auto") "secondary-reinfer-interval=10\n", 20,
          check_reading, &two), ==, 20);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 6);

  fake_script_len = 2;          /* top, bottom */
  script (0, 1, 0.9f);
  script (1, 2, 0.6f);
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("2"), 4, check_reading, &two), ==, 4);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 8);
  script (1, 0, 0.9f);
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("2"), 4, check_reading, &none), ==, 4);

  fake_script_len = 0;
  inject_more = NULL;
}

/* More crops than fit into one run, some of them cut in two. */
static void
many_cars (MLFrameMeta *f)
{
  only_square_car (f);
  for (guint i = 0; i < 9; i++) {
    MLObjectMeta *o = ml_batch_meta_acquire_object (f->batch);
    o->unique_component_id = 1;
    o->class_id = 2;
    o->rect = (MLRect) { 10, 10, i % 2 ? 200 : 60, 40 };
    ml_frame_meta_add_object (f, o);
  }
}

static void
check_many (MLFrameMeta *f, gpointer data)
{
  (void) data;
  for (guint i = 3; i < 13; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 1);
    g_assert_cmpstr (ml_object_meta_get_classification (o, 0)->label, ==,
        "a");
  }
}

static void
test_text_rows_many (void)
{
  guint frames0, objects0, frames1, objects1;
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *b = ml_buffer_add_batch_meta (buf, 1);
  MLFrameMeta *f = ml_batch_meta_acquire_frame (b);

  /* enough in the pool for all pictures at once: no new ones are made */
  ml_batch_meta_add_frame (b, f);
  for (guint i = 0; i < 2000; i++)
    ml_frame_meta_add_object (f, ml_batch_meta_acquire_object (b));
  gst_buffer_unref (buf);
  inject_more = many_cars;
  ml_meta_pool_get_stats (&frames0, &objects0);
  g_atomic_int_set (&fake_inputs, 0);
  g_assert_cmpuint (run (ROWS ("auto"), 10, check_many, NULL), ==, 10);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 10 * (6 * 3 + 4));
  /* the objects of the readings went back to the pool */
  ml_meta_pool_get_stats (&frames1, &objects1);
  g_assert_cmpuint (objects1, ==, objects0);
  inject_more = NULL;
}

/* Car 1 of another model is another car; and after a restart ids mean new
 * objects. */
static void
same_id_other_model (MLFrameMeta *f)
{
  MLObjectMeta *o = ml_frame_meta_get_object (f, 3);
  o->object_id = 1;
  o->unique_component_id = 6;
}

static void
check_two_cars (MLFrameMeta *f, gpointer data)
{
  (void) data;
  for (guint i = 0; i < 4; i += 3)
    g_assert_cmpstr (ml_object_meta_get_classification
        (ml_frame_meta_get_object (f, i), 0)->label, ==, i ? "c" : "b");
}

static void
restart (MLFrameMeta *f)
{
  if (f->frame_num >= 5)
    f->frame_num -= 5;
  /* new ids 1 and 4 come only after the image at which the old were read */
  if (GST_CLOCK_TIME_IS_VALID (f->pts) && f->pts > 160 * GST_MSECOND)
    f->frame_num += 1;
}

static void
test_cache_keys (void)
{
  inject_more = same_id_other_model;
  fake_script_len = 2;
  script (0, 1, 0.8f);
  script (1, 2, 0.9f);
  g_atomic_int_set (&fake_inputs, 0);
  run ("[inference]\nnetwork-type=classifier\nprocess-mode=secondary\n"
      "unique-id=2\noperate-on-class-ids=2\ninput-object-min-width=32\n"
      "secondary-reinfer-interval=100\n", 10, check_two_cars, NULL);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 2);

  inject_more = restart;
  g_atomic_int_set (&fake_inputs, 0);
  run (SECONDARY "secondary-reinfer-interval=100\n", 10, check_nothing, NULL);
  g_assert_cmpint (g_atomic_int_get (&fake_inputs), ==, 4);
  inject_more = NULL;
  fake_script_len = 0;
}

static void
test_bad_properties (void)
{
  const struct {
    const gchar *props, *body;
  } bad[] = {
    {"overrides=\"[1]\"", WHOLE}, {"overrides=\"{'model':3}\"", WHOLE},
    {"overrides=\"{'model':{'x':{}}}\"", WHOLE},
    {"overrides=\"{'detector':{'filter-classes':[1.5]}}\"", WHOLE},
    {"overrides=\"{'inference':{'interval':'often'}}\"", WHOLE},
    {"overrides=\"{'detector':{'filter-class-names':['a','zebra']}}\"", WHOLE},
    {"value-name=x", WHOLE}, {"roi=\"{'*':[[0,0]]}\"", WHOLE},
    {"roi=\"{\"", WHOLE},
    {"roi=\"{'*':[[0,0],[1,1]]}\"", WHOLE "[preprocess]\nscaler=vt\n"},
    {"", "[inference]\nnetwork-type=ctc\ntext-rows=2\n"},
    {"", ROWS ("3")}, {"", SECONDARY "text-rows=2\n"},
  };

  for (guint i = 0; i < G_N_ELEMENTS (bad); i++) {
    infer_props = bad[i].props;
    if (run (bad[i].body, 3, check_nothing, NULL) != 0)
      g_error ("accepted: %s %s", bad[i].props, bad[i].body);
  }
  infer_props = "";
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  /* plugin loaded (and "coreml" registered) before ours */
  gst_object_unref (gst_element_factory_make ("mlinfer", NULL));
  ml_infer_backend_register ("fake", fake_backend_get_type ());
  ml_infer_task_register ("sub-classifier", sub_classifier_get_type ());

  g_test_add_func ("/tasks/factory", test_task_factory);
  g_test_add_func ("/tasks/classifier", test_classifier_task);
  g_test_add_func ("/tasks/ctc", test_ctc_task);
  g_test_add_func ("/tasks/config-values", test_config_values);
  g_test_add_func ("/tasks/secondary-classifier", test_secondary_classifier);
  g_test_add_func ("/tasks/seek", test_seek);
  g_test_add_func ("/tasks/secondary-ctc", test_secondary_ctc);
  g_test_add_func ("/tasks/primary-classifier", test_primary_classifier);
  g_test_add_func ("/tasks/secondary-detector", test_secondary_detector);
  g_test_add_func ("/tasks/bad-configs", test_bad_configs);
  g_test_add_func ("/tasks/marks-and-values", test_marks_and_values);
  g_test_add_func ("/tasks/marks-of-detector", test_marks_of_detector);
  g_test_add_func ("/tasks/where-to-look", test_where_to_look);
  g_test_add_func ("/tasks/sizes", test_sizes);
  g_test_add_func ("/tasks/overrides", test_overrides);
  g_test_add_func ("/tasks/text-rows", test_text_rows);
  g_test_add_func ("/tasks/text-rows-many", test_text_rows_many);
  g_test_add_func ("/tasks/cache-keys", test_cache_keys);
  g_test_add_func ("/tasks/bad-properties", test_bad_properties);
  return g_test_run ();
}
