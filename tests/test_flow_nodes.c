/*
 * Nodes of a flow, without video: batches with metadata and no pictures.
 *
 *   - registry and settings: defaults, unknown and wrong ones
 *   - rules: every comparison, missing values, parent, frame
 *   - Filter and If on their own
 *   - places on the picture: reading them, where they are on a frame
 *   - mlnode in a pipeline: branches and joins by marks, only values from
 *     upstream, settings changed while running, late rows before EOS, restart
 *     of a source, errors at start
 */
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <mlstream/mlflownode.h>
#include <unistd.h>

static MLObjectMeta *
add_object (MLFrameMeta *f, const gchar *name, gfloat score,
    MLObjectMeta *parent)
{
  MLObjectMeta *o = ml_batch_meta_acquire_object (f->batch);
  ml_object_meta_set_label (o, name);
  o->confidence = score;
  o->parent = parent;
  o->rect = (MLRect) { 160, 90, 640, 360 };
  ml_frame_meta_add_object (f, o);
  return o;
}

/* car #12 (0.9), its plate, person (0.4). The source is 4:3 in a 16:9
 * pipeline: scale 1.5, 160 px on the left and right. */
static GstBuffer *
make_scene (gint64 frame_num)
{
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *batch = ml_buffer_add_batch_meta (buf, 4);
  MLFrameMeta *f = ml_batch_meta_acquire_frame (batch);
  MLObjectMeta *car;

  f->frame_num = frame_num;
  f->source_width = 640;
  f->source_height = 480;
  f->pipeline_width = 1280;
  f->pipeline_height = 720;
  ml_batch_meta_add_frame (batch, f);
  car = add_object (f, "car", 0.9f, NULL);
  car->object_id = 12;
  ml_object_meta_set_text (add_object (f, "plate", 0.7f, car),
      g_quark_from_string ("text"), 1, "30A-123.45", 0.9f);
  add_object (f, "person", 0.4f, NULL);
  ml_frame_meta_set_number (f, g_quark_from_string ("Gate in"), 2, 3);
  GST_BUFFER_PTS (buf) = frame_num * 40 * GST_MSECOND;
  return buf;
}

/* ---- registry, settings -------------------------------------------------- */

static void
expect_error (MLFlowNode *n, const gchar *json, gint code, const gchar *part)
{
  GError *err = NULL;

  g_assert_false (ml_flow_node_configure_json (n, json, &err));
  g_assert_error (err, ML_FLOW_ERROR, code);
  if (!strstr (err->message, part))
    g_error ("%s: \"%s\" is not in \"%s\"", json, part, err->message);
  g_error_free (err);
}

static void
test_settings (void)
{
  static const struct { const gchar *json, *part; } wrong[] = {
    {"[1]", "JSON object"}, {"{\"if\"", "JSON object"},
    {"{\"all\":\"some\"}", "one of all, any"}, {"{\"all\":3}", "one of"},
    {"{\"if\":3}", "list"}, {"{\"if\":[3]}", "test 1"},
    {"{\"if\":[{\"op\":\"=\",\"v\":1}]}", "f:"},
    {"{\"if\":[{\"f\":\"\",\"op\":\"=\",\"v\":1}]}", "f:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"~\",\"v\":1}]}", "op:"},
    {"{\"if\":[{\"f\":\"a\",\"v\":1}]}", "op:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\"}]}", "v:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":true}]}", "v:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":null}]}", "v:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\">=\",\"v\":\"x\"}]}", "number"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\">=\",\"v\":\"\"}]}", "number"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"has\",\"v\":\"\"}]}", "text"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"like\",\"v\":\"-.\"}]}", "pattern"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":1,\"x\":1}]}", "known"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":1,\"of\":\"me\"}]}", "of:"},
    {"{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":1},{\"f\":\"a\"}]}", "test 2"},
  };
  GError *err = NULL;
  gchar **names = ml_flow_node_list ();
  MLFlowNode *n;

  g_assert_true (g_strv_contains ((const gchar * const *) names, "filter"));
  g_assert_true (g_strv_contains ((const gchar * const *) names, "if"));
  /* every default is right */
  for (gchar **s = names; *s; s++) {
    n = ml_flow_node_new (*s, &err);
    g_assert_no_error (err);
    g_assert_cmpstr (ml_flow_node_get_info (n)->type, ==, *s);
    g_assert_true (ml_flow_node_configure (n, NULL, &err));
    g_assert_no_error (err);
    g_object_unref (n);
  }
  g_strfreev (names);

  g_assert_null (ml_flow_node_new ("filtre", &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_NODE);
  g_assert_nonnull (strstr (err->message, "filter"));
  g_clear_error (&err);

  n = ml_flow_node_new ("filter", NULL);
  expect_error (n, "{\"keep\":1}", ML_FLOW_ERROR_UNKNOWN_SETTING, "keep");
  for (guint i = 0; i < G_N_ELEMENTS (wrong); i++)
    expect_error (n, wrong[i].json, ML_FLOW_ERROR_BAD_SETTING, wrong[i].part);
  g_object_unref (n);

  n = ml_flow_node_new ("if", NULL);
  expect_error (n, "{\"if\":[{\"f\":\"a\",\"op\":\"=\",\"v\":1,"
      "\"of\":\"parent\"}]}", ML_FLOW_ERROR_BAD_SETTING, "whole image");
  g_object_unref (n);
}

/* ---- rules ---------------------------------------------------------------- */

static gboolean
match (MLFlowFrame *frame, const MLObjectMeta *row, const gchar *f,
    const gchar *op, const gchar *v, gboolean of_parent)
{
  gchar *json = g_strdup_printf ("[{\"f\":\"%s\",\"op\":\"%s\",\"v\":%s%s}]",
      f, op, v, of_parent ? ",\"of\":\"parent\"" : "");
  JsonNode *list = json_from_string (json, NULL);
  GError *err = NULL;
  MLFlowRules *r = ml_flow_rules_new (list, FALSE, row != NULL, &err);
  gboolean ok;

  g_assert_no_error (err);
  ok = ml_flow_rules_match (r, frame, row);
  ml_flow_rules_free (r);
  json_node_unref (list);
  g_free (json);
  return ok;
}

static void
frame_init (MLFlowFrame *frame, GstBuffer *buf)
{
  *frame = (MLFlowFrame) {
    .meta = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (buf), 0),
    .running_time = GST_CLOCK_TIME_NONE, .rows = g_ptr_array_new (),
  };
  for (guint i = 0; i < ml_frame_meta_get_num_objects (frame->meta); i++)
    g_ptr_array_add (frame->rows, ml_frame_meta_get_object (frame->meta, i));
}

static void
test_rules (void)
{
  GstBuffer *buf = make_scene (0);
  MLFlowFrame fr;
  MLObjectMeta *car, *plate, *person;
  GQuark note = g_quark_from_string ("note");

  frame_init (&fr, buf);
  car = g_ptr_array_index (fr.rows, 0);
  plate = g_ptr_array_index (fr.rows, 1);
  person = g_ptr_array_index (fr.rows, 2);

  /* numbers; 0.9f is not 0.9 */
  g_assert_true (match (&fr, car, "score", ">=", "0.9", FALSE));
  g_assert_true (match (&fr, car, "score", "<=", "\"0.9\"", FALSE));
  g_assert_true (match (&fr, car, "score", "=", "0.9", FALSE));
  g_assert_false (match (&fr, car, "score", "!=", "0.9", FALSE));
  g_assert_false (match (&fr, car, "score", ">=", "0.91", FALSE));
  g_assert_false (match (&fr, car, "score", "=", "\"x\"", FALSE));
  g_assert_true (match (&fr, car, "score", "!=", "\"x\"", FALSE));
  g_assert_true (match (&fr, car, "id", "=", "12", FALSE));

  /* pixels of the source */
  g_assert_true (match (&fr, car, "x", "=", "0", FALSE));
  g_assert_true (match (&fr, car, "y", "=", "60", FALSE));
  g_assert_true (match (&fr, car, "width", "=", "426.6667", FALSE));
  g_assert_true (match (&fr, car, "height", "=", "240", FALSE));

  /* texts */
  g_assert_true (match (&fr, car, "name", "=", "\"CAR\"", FALSE));
  g_assert_false (match (&fr, car, "name", "=", "\"ca\"", FALSE));
  g_assert_true (match (&fr, car, "name", "!=", "\"bus\"", FALSE));
  g_assert_true (match (&fr, plate, "text", "has", "\"a-1\"", FALSE));
  g_assert_false (match (&fr, plate, "text", "has", "\"B\"", FALSE));
  g_assert_true (match (&fr, plate, "text", "like", "\"##@#####\"", FALSE));
  g_assert_true (match (&fr, plate, "text", "like", "\"30a ###-##\"", FALSE));
  g_assert_false (match (&fr, plate, "text", "like", "\"##@####\"", FALSE));
  g_assert_false (match (&fr, plate, "text", "like", "\"##@######\"", FALSE));
  g_assert_false (match (&fr, plate, "text", "like", "\"########\"", FALSE));
  ml_object_meta_set_text (car, note, 1, "29L\xc4\x90 5", 1);   /* 29LĐ 5 */
  g_assert_true (match (&fr, car, "note", "like", "\"##@@#\"", FALSE));
  g_assert_true (match (&fr, car, "note", "=", "\"29l\xc4\x91 5\"", FALSE));
  /* an accent written as its own character; broken UTF-8 */
  ml_object_meta_set_text (car, note, 1, "e\xcc\x81", 1);
  g_assert_true (match (&fr, car, "note", "=", "\"\xc3\x89\"", FALSE));
  ml_object_meta_set_text (car, note, 1, "a\xff" "b", 1);
  g_assert_true (match (&fr, car, "note", "like", "\"@@\"", FALSE));
  /* a text that is a number */
  ml_object_meta_set_text (car, note, 1, " 12.5 ", 1);
  g_assert_true (match (&fr, car, "note", ">=", "12", FALSE));
  ml_object_meta_set_text (car, note, 1, "12 cm", 1);
  g_assert_false (match (&fr, car, "note", ">=", "1", FALSE));

  /* missing: only != */
  g_assert_false (match (&fr, person, "text", "=", "\"\"", FALSE));
  g_assert_false (match (&fr, person, "id", ">=", "0", FALSE));
  g_assert_true (match (&fr, person, "text", "!=", "\"a\"", FALSE));

  /* row, then parent, then frame */
  g_assert_true (match (&fr, plate, "id", "=", "12", FALSE));
  g_assert_true (match (&fr, plate, "name", "=", "\"plate\"", FALSE));
  g_assert_true (match (&fr, plate, "name", "=", "\"car\"", TRUE));
  g_assert_false (match (&fr, car, "name", "=", "\"car\"", TRUE));
  g_assert_true (match (&fr, plate, "Gate in", "=", "3", FALSE));
  g_assert_false (match (&fr, plate, "Gate in", "=", "3", TRUE));

  /* only values from upstream */
  fr.upstream = ML_PORT_MASK (2);
  g_assert_false (match (&fr, plate, "text", "has", "\"30\"", FALSE));
  g_assert_true (match (&fr, plate, "Gate in", "=", "3", FALSE));
  fr.upstream = 0;

  /* the whole frame */
  g_assert_true (match (&fr, NULL, "things", "=", "3", FALSE));
  g_assert_true (match (&fr, NULL, "car", "=", "1", FALSE));
  g_assert_true (match (&fr, NULL, "bus", "=", "0", FALSE));
  g_assert_true (match (&fr, NULL, "bus", "<=", "2", FALSE));
  g_assert_false (match (&fr, NULL, "bus", ">=", "1", FALSE));
  g_assert_true (match (&fr, NULL, "Gate in", ">=", "3", FALSE));
  g_assert_false (match (&fr, NULL, "label", "=", "\"open\"", FALSE));

  g_ptr_array_unref (fr.rows);
  gst_buffer_unref (buf);
}

/* ---- places on the picture ------------------------------------------------- */

static void
assert_point (const MLFrameMeta *f, gfloat px, gfloat py, gfloat x, gfloat y)
{
  MLFlowPoint p = ml_flow_point_to_frame (f, (MLFlowPoint) { px, py });

  g_assert_cmpfloat_with_epsilon (p.x, x, 0.01f);
  g_assert_cmpfloat_with_epsilon (p.y, y, 0.01f);
}

static void
test_places (void)
{
  static const struct { const gchar *json, *part; } wrong[] = {
    {"[[0,0],[1,1]]", "each source"}, {"{}", "each source"},
    {"{\"*\":[[0,0]]}", "2 to 3 points"}, {"{\"*\":3}", "2 to 3 points"},
    {"{\"*\":[[0,0],[1,1],[0,1],[1,0]]}", "2 to 3 points"},
    {"{\"*\":[[0,0],[1.01,1]]}", "point 2"},
    {"{\"*\":[[0,-0.1],[1,1]]}", "point 1"},
    {"{\"*\":[[0,0],[1]]}", "point 2"}, {"{\"*\":[[0,0],[\"1\",1]]}", "from 0"},
    {"{\"front\":[[0,0],[1,1]]}", "\"front\""},
    {"{\"*\":[[0,0],[1,1]],\"-1\":[[0,0],[1,1]]}", "\"-1\""},
  };
  GError *err = NULL;
  JsonNode *n;
  MLFlowPlaces *pl;
  GstBuffer *buf = make_scene (0);
  MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (buf), 0);
  const MLFlowPoint *p;
  MLRect r;
  guint count, w, h;

  for (guint i = 0; i < G_N_ELEMENTS (wrong); i++) {
    n = json_from_string (wrong[i].json, NULL);
    g_assert_null (ml_flow_places_new (n, 2, 3, &err));
    g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING);
    if (!strstr (err->message, wrong[i].part))
      g_error ("%s: \"%s\" is not in \"%s\"", wrong[i].json, wrong[i].part,
          err->message);
    g_clear_error (&err);
    json_node_unref (n);
  }

  n = json_from_string ("{\"*\":[[0,0.5],[1,0.25]],"
      "\"2\":[[0,0],[1,0],[1,1]]}", NULL);
  pl = ml_flow_places_new (n, 2, 3, &err);
  json_node_unref (n);
  g_assert_no_error (err);
  p = ml_flow_places_get (pl, 0, &count);
  g_assert_cmpuint (count, ==, 2);
  g_assert_cmpfloat (p[1].y, ==, 0.25f);
  ml_flow_places_get (pl, 2, &count);
  g_assert_cmpuint (count, ==, 3);
  ml_flow_places_unref (pl);
  n = json_from_string ("{\"1\":[[0,0],[1,1]]}", NULL);
  pl = ml_flow_places_new (n, 2, 2, NULL);
  json_node_unref (n);
  g_assert_null (ml_flow_places_get (pl, 0, &count));
  g_assert_cmpuint (count, ==, 0);
  ml_flow_places_unref (pl);

  /* 4:3 in the middle of 1280x720: 960 wide from x = 160 */
  assert_point (f, 0, 0, 160, 0);
  assert_point (f, 1, 1, 1120, 720);
  assert_point (f, 0.5f, 0.25f, 640, 180);
  r = ml_flow_rect_to_source (f, &(MLRect) { 640, 180, 15, 15 });
  g_assert_cmpfloat_with_epsilon (r.left, 320, 0.01f);
  g_assert_cmpfloat_with_epsilon (r.top, 120, 0.01f);

  /* the right half of a tiled 1920x1080: the picture is stretched into it */
  ml_frame_meta_get_picture_size (f, &w, &h);
  ml_frame_meta_set_picture_size (f, w, h);
  f->pipeline_width = 1920;
  f->pipeline_height = 1080;
  f->surface_rect = (MLRect) { 960, 0, 960, 1080 };
  ml_frame_meta_get_picture_size (f, &w, &h);
  g_assert_cmpuint (w, ==, 1280);
  g_assert_cmpuint (h, ==, 720);
  assert_point (f, 0, 0, 960 + 120, 0);
  assert_point (f, 1, 1, 960 + 840, 1080);
  gst_buffer_unref (buf);
}

/* ---- mlnode ---------------------------------------------------------------- */

/* Counts what it sees. At the end it has one more result, "late". */
typedef struct {
  MLFlowNode parent;
  guint frames, resets, reset_source;
} Counter;
typedef struct {
  MLFlowNodeClass parent_class;
} CounterClass;
static GType counter_get_type (void);
G_DEFINE_TYPE (Counter, counter, ML_TYPE_FLOW_NODE);

static const MLFlowNodeInfo counter_info = {
  "counter", "Counter", "For this test", NULL, NULL
};

static void
counter_process (MLFlowNode *node, MLFlowFrame *frame)
{
  ((Counter *) node)->frames++;
  ml_frame_meta_set_number (frame->meta, g_quark_from_string ("seen"),
      frame->port, ((Counter *) node)->frames);
  ml_flow_frame_pass_rows (frame, 0);
}

static void
counter_reset (MLFlowNode *node, guint source_id)
{
  ((Counter *) node)->resets++;
  ((Counter *) node)->reset_source = source_id;
}

static void
counter_finish (MLFlowNode *node, MLBatchMeta *late, guint port)
{
  MLFrameMeta *f = ml_batch_meta_acquire_frame (late);

  (void) node;
  ml_batch_meta_add_frame (late, f);
  ml_frame_meta_mark (f, port);
  ml_object_meta_mark (add_object (f, "late", 1, NULL), port);
  ml_object_meta_mark (add_object (f, "other", 1, NULL), port);
}

static void
counter_class_init (CounterClass *klass)
{
  klass->parent_class.info = &counter_info;
  klass->parent_class.process = counter_process;
  klass->parent_class.reset = counter_reset;
  klass->parent_class.finish = counter_finish;
}

static void
counter_init (Counter *self)
{
  (void) self;
}

static GstPadProbeReturn
keep_late (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  GstEvent *e = GST_PAD_PROBE_INFO_EVENT (info), **keep = data;

  (void) pad;
  if (GST_EVENT_TYPE (e) == GST_EVENT_EOS)
    g_assert_nonnull (*keep);   /* before EOS */
  if (gst_event_has_name (e, "ml-late-rows")) {
    g_assert_null (*keep);
    *keep = gst_event_ref (e);
  }
  return GST_PAD_PROBE_OK;
}

/* Between ' and ' in `nodes`: put into double quotes, the only ones that
 * GStreamer's descriptions know. */
static GstElement *
launch (const gchar *nodes, GstElement **src, GstElement **sink)
{
  gchar **parts = g_strsplit (nodes, "'", -1), *desc;
  GString *s = g_string_new ("appsrc name=src format=time "
      "caps=application/x-test ! ");
  GError *err = NULL;
  GstElement *pipe;

  for (guint i = 0; parts[i]; i++) {
    gchar *quoted = i % 2 ? g_strescape (parts[i], NULL) : NULL;
    g_string_append_printf (s, quoted ? "\"%s\"" : "%s", quoted ? quoted :
        parts[i]);
    g_free (quoted);
  }
  g_strfreev (parts);
  g_string_append (s, " ! appsink name=sink sync=false");
  desc = g_string_free (s, FALSE);
  pipe = gst_parse_launch (desc, &err);
  g_assert_no_error (err);
  *src = gst_bin_get_by_name (GST_BIN (pipe), "src");
  *sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  g_free (desc);
  return pipe;
}

static void
stop (GstElement *pipe, GstElement *src, GstElement *sink)
{
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (src);
  gst_object_unref (sink);
  gst_object_unref (pipe);
}

static MLFrameMeta *
run_one (GstElement *src, GstElement *sink, gint64 n, GstSample **s)
{
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (src),
          make_scene (n)), ==, GST_FLOW_OK);
  *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 * GST_SECOND);
  g_assert_nonnull (*s);
  return ml_batch_meta_get_frame (ml_buffer_get_batch_meta
      (gst_sample_get_buffer (*s)), 0);
}

/* What has a mark of the ports: "car plate " */
static gchar *
rows_at (MLFrameMeta *f, guint64 ports)
{
  GString *s = g_string_new (NULL);
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    if (ml_object_meta_has_mark (o, ports))
      g_string_append_printf (s, "%s ", o->label);
  }
  return g_string_free (s, FALSE);
}

static void
assert_rows (MLFrameMeta *f, guint64 ports, const gchar *expected)
{
  gchar *got = rows_at (f, ports);
  g_assert_cmpstr (got, ==, expected);
  g_free (got);
}

#define IS(name) "'{\"if\":[{\"f\":\"name\",\"op\":\"=\",\"v\":\"" name "\"}]}'"

/* first(0) -> cars(1) ----------------------> join(5) <- everything twice
 *         \-> check(2 yes, 3 no) -yes-> people(4) -/
 *                                 \-no-> never(6)                          */
static void
test_branches (void)
{
  GstElement *src, *sink, *cars, *pipe = launch ("mlnode type=filter ! "
      "mlnode name=cars type=filter in-marks=1 out-port=1 settings=" IS ("car")
      " ! mlnode type=if in-marks=1 out-port=2 settings="
      "'{\"if\":[{\"f\":\"things\",\"op\":\">=\",\"v\":3}]}' ! "
      "mlnode type=filter in-marks=4 out-port=4 settings=" IS ("person")
      " ! mlnode type=filter in-marks=18 out-port=5 ! "
      "mlnode type=filter in-marks=8 out-port=6", &src, &sink);
  GstMessage *msg;
  GstSample *s;
  MLFrameMeta *f;
  GstBus *bus = gst_element_get_bus (pipe);

  gst_element_set_state (pipe, GST_STATE_PLAYING);
  f = run_one (src, sink, 0, &s);
  g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 3); /* all there */
  assert_rows (f, ML_PORT_MASK (0), "car plate person ");
  assert_rows (f, ML_PORT_MASK (1), "car ");
  assert_rows (f, ML_PORT_MASK (2), "car plate person ");
  assert_rows (f, ML_PORT_MASK (3), "");
  assert_rows (f, ML_PORT_MASK (4), "person ");
  assert_rows (f, ML_PORT_MASK (5), "car person ");
  assert_rows (f, ML_PORT_MASK (6), "");
  /* the frame went everywhere but to "no" */
  g_assert_cmpuint (ml_frame_meta_get_marks (f), ==, 0x37);
  gst_sample_unref (s);

  /* other settings while running, from the next picture on */
  cars = gst_bin_get_by_name (GST_BIN (pipe), "cars");
  g_object_set (cars, "settings",
      "{\"if\":[{\"f\":\"name\",\"op\":\"=\",\"v\":\"plate\"}]}", NULL);
  f = run_one (src, sink, 1, &s);
  assert_rows (f, ML_PORT_MASK (1), "plate ");
  gst_sample_unref (s);

  /* wrong ones: a warning, and it goes on as before */
  g_object_set (cars, "settings", "{\"iff\":[]}", NULL);
  msg = gst_bus_timed_pop_filtered (bus, 0, GST_MESSAGE_WARNING |
      GST_MESSAGE_ERROR);
  g_assert_nonnull (msg);
  g_assert_cmpint (GST_MESSAGE_TYPE (msg), ==, GST_MESSAGE_WARNING);
  g_assert_true (GST_MESSAGE_SRC (msg) == GST_OBJECT (cars));
  gst_message_unref (msg);
  f = run_one (src, sink, 2, &s);
  assert_rows (f, ML_PORT_MASK (1), "plate ");
  gst_sample_unref (s);

  gst_object_unref (cars);
  gst_object_unref (bus);
  stop (pipe, src, sink);
}

static void
test_late_rows_and_restart (void)
{
  GstElement *src, *sink, *el, *pipe = launch ("mlnode name=c type=counter ! "
      "queue ! mlnode type=filter in-marks=1 out-port=1 settings=" IS ("late"),
      &src, &sink);
  GstPad *pad = gst_element_get_static_pad (sink, "sink");
  GstEvent *late = NULL;
  GstSample *s;
  GstBuffer *buf;
  MLFrameMeta *f;
  Counter *c;
  MLValue v;

  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, keep_late,
      &late, NULL);
  gst_object_unref (pad);
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (gint i = 0; i < 3; i++) {
    f = run_one (src, sink, i, &s);
    assert_rows (f, 1, "car plate person ");
    assert_rows (f, 2, "");
    g_assert_true (ml_frame_meta_get_value (f, g_quark_from_string ("seen"),
            0, &v));
    g_assert_cmpfloat (v.number, ==, i + 1);
    gst_sample_unref (s);
  }
  el = gst_bin_get_by_name (GST_BIN (pipe), "c");
  g_object_get (el, "node", &c, NULL);
  g_assert_cmpuint (c->resets, ==, 0);
  run_one (src, sink, 0, &s);
  gst_sample_unref (s);
  g_assert_cmpuint (c->resets, ==, 1);
  g_assert_cmpuint (c->reset_source, ==, 0);

  gst_app_src_end_of_stream (GST_APP_SRC (src));
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
          5 * GST_SECOND));
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  g_assert_nonnull (late);
  g_assert_true (gst_structure_get (gst_event_get_structure (late), "buffer",
          GST_TYPE_BUFFER, &buf, NULL));
  f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (buf), 0);
  assert_rows (f, ML_PORT_MASK (0), "late other ");
  assert_rows (f, ML_PORT_MASK (1), "late ");   /* the Filter took part */
  gst_buffer_unref (buf);
  gst_event_unref (late);

  g_object_unref (c);
  gst_object_unref (el);
  stop (pipe, src, sink);
}

/* Best says at the end what it knows; that crosses a queue and is in the file
 * before the pipeline is over. */
static void
test_best_into_file (void)
{
  gchar *file = NULL, *text, *nodes;
  gint fd = g_file_open_tmp ("mlbest-XXXXXX.csv", &file, NULL);
  GstElement *src, *sink, *pipe;
  GstSample *s;

  close (fd);
  nodes = g_strdup_printf ("mlnode type=best out-port=5 "
      "settings='{\"what\":\"text\"}' ! queue ! mlnode type=save "
      "in-marks=32 upstream=63 out-port=6 settings='{\"file\":\"%s\","
      "\"columns\":[\"text\",\"times\",\"Gate in\"]}'", file);
  pipe = launch (nodes, &src, &sink);
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (gint64 i = 0; i < 5; i++) {
    run_one (src, sink, i, &s);
    gst_sample_unref (s);
  }
  gst_app_src_end_of_stream (GST_APP_SRC (src));
  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 *
              GST_SECOND)))
    gst_sample_unref (s);
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  g_assert_true (g_file_get_contents (file, &text, NULL, NULL));
  g_assert_cmpstr (text, ==, "time,video_time,source,image,name,id,x,y,width,"
      "height,score,text,times,Gate in\n"
      ",,0,4,car,12,0,60,427,240,0.9,30A-123.45,5,3\n");
  g_free (text);
  stop (pipe, src, sink);
  g_unlink (file);
  g_free (file);
  g_free (nodes);
}

/* A node that cannot go on stops the pipeline with its words. */
static void
test_failure_while_running (void)
{
  gchar *python = g_find_program_in_path ("python3");
  GstElement *src, *sink, *pipe;
  GstBus *bus;
  GstMessage *msg;
  GError *err = NULL;

  if (!python) {
    g_test_skip ("no python3");
    return;
  }
  g_free (python);
  pipe = launch ("mlnode name=n type=python settings='{\"code\":\"def run("
      "rows, values):\\n    return rows[0]\"}'", &src, &sink);
  bus = gst_element_get_bus (pipe);
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  gst_app_src_push_buffer (GST_APP_SRC (src), make_scene (0));
  msg = gst_bus_timed_pop_filtered (bus, 5 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (msg);
  g_assert_cmpstr (GST_OBJECT_NAME (msg->src), ==, "n");
  gst_message_parse_error (msg, &err, NULL);
  g_assert_nonnull (strstr (err->message, "return rows"));
  g_error_free (err);
  gst_message_unref (msg);
  gst_object_unref (bus);
  stop (pipe, src, sink);
}

static void
test_errors_at_start (void)
{
  static const struct { const gchar *node, *part; } wrong[] = {
    {"mlnode name=n", "type"}, {"mlnode name=n type=no-such", "no-such"},
    {"mlnode name=n type=filter settings='{\"x\":1}'", "'x'"},
    {"mlnode name=n type=if out-port=63", "63"},
  };

  for (guint i = 0; i < G_N_ELEMENTS (wrong); i++) {
    GstElement *src, *sink, *pipe = launch (wrong[i].node, &src, &sink);
    GstBus *bus = gst_element_get_bus (pipe);
    GstMessage *msg;
    GError *err = NULL;

    g_assert_cmpint (gst_element_set_state (pipe, GST_STATE_PLAYING), ==,
        GST_STATE_CHANGE_FAILURE);
    msg = gst_bus_timed_pop_filtered (bus, GST_SECOND, GST_MESSAGE_ERROR);
    g_assert_nonnull (msg);
    g_assert_cmpstr (GST_OBJECT_NAME (msg->src), ==, "n");
    gst_message_parse_error (msg, &err, NULL);
    g_assert_nonnull (strstr (err->message, wrong[i].part));
    g_error_free (err);
    gst_message_unref (msg);
    gst_object_unref (bus);
    stop (pipe, src, sink);
  }
}

/* Settings from another thread while pictures come. */
static gpointer
change_settings (gpointer el)
{
  for (guint i = 0; i < 2000; i++)
    g_object_set (el, "settings", i % 2 ? "{}" :
        "{\"if\":[{\"f\":\"name\",\"op\":\"like\",\"v\":\"c@@\"}]}", NULL);
  return NULL;
}

static void
test_change_while_running (void)
{
  GstElement *src, *sink, *el, *pipe = launch ("mlnode name=n type=filter",
      &src, &sink);
  GThread *t;

  gst_element_set_state (pipe, GST_STATE_PLAYING);
  el = gst_bin_get_by_name (GST_BIN (pipe), "n");
  t = g_thread_new ("settings", change_settings, el);
  for (gint i = 0; i < 2000; i++) {
    GstSample *s;
    gchar *got = rows_at (run_one (src, sink, i, &s), 1);
    g_assert_true (g_str_equal (got, "car ") ||
        g_str_equal (got, "car plate person "));
    g_free (got);
    gst_sample_unref (s);
  }
  g_thread_join (t);
  gst_object_unref (el);
  stop (pipe, src, sink);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  ml_flow_node_register (counter_get_type ());
  g_test_add_func ("/flow/settings", test_settings);
  g_test_add_func ("/flow/rules", test_rules);
  g_test_add_func ("/flow/places", test_places);
  g_test_add_func ("/flow/branches", test_branches);
  g_test_add_func ("/flow/late-rows-and-restart", test_late_rows_and_restart);
  g_test_add_func ("/flow/best-into-file", test_best_into_file);
  g_test_add_func ("/flow/failure-while-running", test_failure_while_running);
  g_test_add_func ("/flow/errors-at-start", test_errors_at_start);
  g_test_add_func ("/flow/change-while-running", test_change_while_running);
  return g_test_run ();
}
