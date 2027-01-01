/*
 * The nodes Zone, Line, Count, Best, Save, Send and Python on their own: made
 * up things on made up images, no pipeline, no model.
 *
 *   - Zone: edges, feet or middle, an area for each source, 4:3 in 16:9
 *   - Line: both ways, beside its ends, trembling, coming back, what counts,
 *     another line, a source that starts again
 *   - Count: now, different ids in a minute, changes, the clock of cameras
 *   - Best: the most common, the highest score, the biggest; when gone, at a
 *     line, after a time; plates behind a Filter; one result for each id
 *   - Save: lines, columns, changes, going on, other columns, pictures, a disk
 *     that is full
 *   - Send: arrives, tries again, server off, too many
 *   - Python: values, rows left out, errors, a script that hangs or dies
 */
#include <CoreVideo/CoreVideo.h>
#include <arpa/inet.h>
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <mlstream/mlflownode.h>
#include <netinet/in.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

static gchar *tmp;

/* ---- images -------------------------------------------------------------------- */

#define IN 1                    /* port of what comes in */
#define OUT 5                   /* port of the node */
#define Q(name) g_quark_from_static_string (name)

typedef struct {
  GstBuffer *buf;
  MLFlowFrame f;
} Image;

/* 1000 x 1000, 10 images a second. */
static Image
image_new (guint source, gint64 num)
{
  Image im;
  MLBatchMeta *b;
  MLFrameMeta *f;

  im.buf = gst_buffer_new ();
  b = ml_buffer_add_batch_meta (im.buf, 4);
  f = ml_batch_meta_acquire_frame (b);
  f->source_id = source;
  f->frame_num = num;
  f->source_width = f->pipeline_width = 1000;
  f->source_height = f->pipeline_height = 1000;
  f->pts = num * 100 * GST_MSECOND;
  ml_batch_meta_add_frame (b, f);
  im.f = (MLFlowFrame) { .meta = f, .running_time = f->pts,
    .video_time = f->pts, .rows = g_ptr_array_new (), .port = OUT,
    .upstream = ML_PORT_MASK (IN) | ML_PORT_MASK (IN + 1)
  };
  return im;
}

static void
image_free (Image *im)
{
  g_ptr_array_unref (im->f.rows);
  gst_buffer_unref (im->buf);
}

/* 100 x 100, with its feet at (x, y). id 0: none. */
static MLObjectMeta *
put (Image *im, const gchar *name, guint64 id, gfloat x, gfloat y)
{
  MLObjectMeta *o = ml_batch_meta_acquire_object (im->f.meta->batch);

  ml_object_meta_set_label (o, name);
  o->confidence = 0.8f;
  o->rect = (MLRect) { x - 50, y - 100, 100, 100 };
  o->unique_component_id = IN;
  if (id)
    o->object_id = id;
  ml_frame_meta_add_object (im->f.meta, o);
  g_ptr_array_add (im->f.rows, o);
  return o;
}

static MLObjectMeta *
put_plate (Image *im, MLObjectMeta *car, const gchar *text, gfloat score)
{
  MLObjectMeta *o = put (im, "plate", 0, car->rect.left + 50,
      car->rect.top + 90);

  o->parent = car;
  o->unique_component_id = IN + 1;
  if (text)
    ml_object_meta_set_text (o, Q ("text"), IN + 1, text, score);
  return o;
}

static const gchar *
text_of (const MLObjectMeta *o, const gchar *name)
{
  MLValue v;
  return ml_object_meta_get_value (o, g_quark_from_string (name),
      ML_PORT_MASK (OUT), &v) ? v.text : NULL;
}

static gdouble
number_of (const MLObjectMeta *o, const gchar *name)
{
  MLValue v;
  return ml_object_meta_get_value (o, g_quark_from_string (name),
      ML_PORT_MASK (OUT), &v) ? v.number : -1;
}

static gdouble
total_of (const Image *im, const gchar *name)
{
  MLValue v;
  return ml_frame_meta_get_value (im->f.meta, g_quark_from_string (name),
      ML_PORT_MASK (OUT), &v) ? v.number : -1;
}

static guint
passed (const Image *im)
{
  guint n = 0;
  for (guint i = 0; i < ml_frame_meta_get_num_objects (im->f.meta); i++)
    n += ml_object_meta_has_mark (ml_frame_meta_get_object (im->f.meta, i),
        ML_PORT_MASK (OUT));
  return n;
}

/* ---- a node ---------------------------------------------------------------------- */

typedef struct {
  GMutex lock;
  GString *said;                /* "warning: ...\nfailed: ...\n" */
  guint warnings, failures;
  const gchar *code;            /* of the last one */
} Reports;
static Reports reports;

static void
on_report (MLFlowNode *n, gboolean failed, const gchar *code,
    const gchar *text, gpointer data)
{
  (void) n;
  (void) data;
  g_test_message ("%s: %s [%s]", failed ? "failed" : "warning", text, code);
  g_mutex_lock (&reports.lock);
  reports.code = g_intern_string (code);
  g_string_append_printf (reports.said, "%s\n", text);
  reports.failures += failed;
  reports.warnings += !failed;
  g_mutex_unlock (&reports.lock);
}

static gboolean
was_said (const gchar *part)
{
  gboolean yes;
  g_mutex_lock (&reports.lock);
  yes = strstr (reports.said->str, part) != NULL;
  g_mutex_unlock (&reports.lock);
  return yes;
}

/* ' for ". */
static gboolean
set (MLFlowNode *n, const gchar *json, GError **error)
{
  gchar *text = g_strdelimit (g_strdup (json), "'", '"');
  gboolean ok = ml_flow_node_configure_json (n, text, error);
  g_free (text);
  return ok;
}

static MLFlowNode *
node_new (const gchar *type, const gchar *json)
{
  GError *err = NULL;
  MLFlowNode *n = ml_flow_node_new (type, &err);

  g_assert_no_error (err);
  if (!reports.said)
    reports.said = g_string_new (NULL);
  g_string_truncate (reports.said, 0);
  reports.warnings = reports.failures = 0;
  set (n, json, &err);
  g_assert_no_error (err);
  ml_flow_node_set_report (n, on_report, NULL);
  ml_flow_node_start (n, &err);
  g_assert_no_error (err);
  return n;
}

static void
node_end (MLFlowNode *n)
{
  ml_flow_node_stop (n);
  g_object_unref (n);
}

static void
bad (const gchar *type, const gchar *json, const gchar *part)
{
  MLFlowNode *n = ml_flow_node_new (type, NULL);
  GError *err = NULL;

  g_assert_false (set (n, json, &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING);
  if (!strstr (err->message, part))
    g_error ("%s: \"%s\" is not in \"%s\"", json, part, err->message);
  g_error_free (err);
  g_object_unref (n);
}

/* ---- Zone ------------------------------------------------------------------------- */

static void
test_zone (void)
{
  MLFlowNode *n = node_new ("zone", "{'at': {'*': [[0.2, 0.2], [0.6, 0.2], "
      "[0.6, 0.6], [0.4, 0.4], [0.2, 0.6]], '3': [[0, 0], [1, 0], [0, 1]]}, "
      "'name': 'Yard'}");
  static const struct { gfloat x, y; const gchar *where; } at[] = {
    {300, 300, "inside"}, {100, 300, "outside"}, {700, 300, "outside"},
    {300, 100, "outside"},
    {400, 500, "outside"},      /* in the notch at the bottom */
    {230, 500, "inside"}, {570, 500, "inside"},
  };
  Image im = image_new (0, 0);
  MLObjectMeta *o;

  for (guint i = 0; i < G_N_ELEMENTS (at); i++)
    put (&im, "car", i, at[i].x, at[i].y);
  ml_flow_node_process (n, &im.f);
  for (guint i = 0; i < G_N_ELEMENTS (at); i++)
    g_assert_cmpstr (text_of (g_ptr_array_index (im.f.rows, i), "Yard"), ==,
        at[i].where);
  g_assert_cmpfloat (total_of (&im, "in Yard"), ==, 3);
  g_assert_cmpfloat (total_of (&im, "outside Yard"), ==, 4);
  g_assert_cmpuint (passed (&im), ==, 7);
  g_assert_true (ml_frame_meta_has_mark (im.f.meta, ML_PORT_MASK (OUT)));
  image_free (&im);

  im = image_new (3, 0);        /* its own area */
  o = put (&im, "car", 1, 100, 850);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpstr (text_of (o, "Yard"), ==, "inside");
  image_free (&im);

  /* the middle of the box, at once */
  g_assert_true (set (n, "{'at': {'0': [[0, 0], [1, 0], [1, 0.5], [0, "
          "0.5]]}, 'spot': 'mid'}", NULL));
  im = image_new (0, 1);
  o = put (&im, "car", 1, 500, 540);    /* feet at 0.54, middle at 0.49 */
  ml_flow_node_process (n, &im.f);
  g_assert_cmpstr (text_of (o, "Area 1"), ==, "inside");
  image_free (&im);
  im = image_new (1, 1);        /* no area for this one */
  o = put (&im, "car", 1, 500, 540);
  ml_flow_node_process (n, &im.f);
  g_assert_null (text_of (o, "Area 1"));
  g_assert_cmpfloat (total_of (&im, "in Area 1"), ==, -1);
  g_assert_cmpuint (passed (&im), ==, 1);
  image_free (&im);

  /* a source of 4:3 in the middle of 16:9: 0.1 of it is at 256 of 1280 */
  g_assert_true (set (n, "{'at': {'*': [[0, 0], [0.1, 0], [0.1, 1], "
          "[0, 1]]}}", NULL));
  im = image_new (0, 2);
  im.f.meta->source_width = 640;
  im.f.meta->source_height = 480;
  im.f.meta->pipeline_width = 1280;
  im.f.meta->pipeline_height = 720;
  o = put (&im, "car", 1, 250, 500);
  put (&im, "car", 2, 262, 500);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpstr (text_of (o, "Area 1"), ==, "inside");
  g_assert_cmpfloat (total_of (&im, "in Area 1"), ==, 1);
  image_free (&im);
  node_end (n);

  bad ("zone", "{'at': {'*': [[0, 0], [1, 1]]}}", "at: ");
  bad ("zone", "{'at': {'*': [[0, 0], [1, 1], [2, 0]]}}", "at: ");
}

/* ---- Line -------------------------------------------------------------------------- */

/* One thing goes through these places (feet), one for each image; -1: it is
 * not seen. What crossed, and when: "3:in 9:out ". */
static gchar *
walk (MLFlowNode *n, guint source, guint64 id, const gfloat (*at)[2],
    guint len, gint64 from, gdouble *in, gdouble *out)
{
  GString *s = g_string_new (NULL);

  for (guint i = 0; i < len; i++) {
    Image im = image_new (source, from + i);
    MLObjectMeta *o = at[i][0] < 0 ? NULL : put (&im, "car", id, at[i][0],
        at[i][1]);
    MLValue v;

    ml_flow_node_process (n, &im.f);
    if (o && text_of (o, "Door crossed")) {
      g_string_append_printf (s, "%u:%s ", i, text_of (o, "Door crossed"));
      /* and it is an event */
      g_assert_true (ml_object_meta_get_value (o, Q (".event"), 0, &v));
      g_assert_cmpstr (v.text, ==, "Door crossed");
    }
    *in = total_of (&im, "Door in");
    *out = total_of (&im, "Door out");
    image_free (&im);
  }
  return g_string_free (s, FALSE);
}

#define WALK(id, expected, n_in, n_out, ...) \
  G_STMT_START { \
    static const gfloat at_[][2] = { __VA_ARGS__ }; \
    gdouble in_, out_; \
    gchar *got_ = walk (n, 0, id, at_, G_N_ELEMENTS (at_), num, &in_, &out_); \
    num += G_N_ELEMENTS (at_); \
    g_assert_cmpstr (got_, ==, expected); \
    g_assert_cmpfloat (in_, ==, n_in); \
    g_assert_cmpfloat (out_, ==, n_out); \
    g_free (got_); \
  } G_STMT_END

static void
test_line (void)
{
  /* from left to right in the middle: down is "in" */
  MLFlowNode *n = node_new ("line", "{'at': {'*': [[0.2, 0.5], [0.8, "
      "0.5]]}}");
  gint64 num = 0;
  Image im;
  MLObjectMeta *o, *p;

  WALK (1, "4:in ", 1, 0, {500, 400}, {500, 480}, {500, 520}, {500, 560},
      {500, 600}, {500, 700});
  WALK (2, "3:out ", 1, 1, {500, 600}, {500, 490}, {500, 480}, {500, 470});
  /* its first image is behind the line: that is no crossing */
  WALK (3, "", 1, 1, {500, 600}, {500, 610}, {500, 620}, {500, 630});
  /* beside the line; and through it, but only seen there for two images */
  WALK (4, "", 1, 1, {100, 400}, {100, 600}, {100, 610}, {100, 620});
  WALK (5, "", 1, 1, {500, 400}, {500, 600}, {500, 610});
  /* trembling, exactly on the line, then over it: once */
  WALK (6, "10:in ", 2, 1, {500, 490}, {500, 505}, {500, 495}, {500, 505},
      {500, 510}, {500, 495}, {500, 500}, {500, 500}, {500, 505}, {500, 506},
      {500, 507}, {500, 508});
  /* not seen for a while in the middle of it */
  WALK (7, "6:in ", 3, 1, {500, 400}, {500, 510}, {-1, 0}, {-1, 0}, {500,
          550}, {-1, 0}, {500, 580});
  /* there, back and there again */
  WALK (8, "3:in 6:out 9:in ", 5, 2, {500, 400}, {500, 600}, {500, 600},
      {500, 600}, {500, 400}, {500, 400}, {500, 400}, {500, 600}, {500, 600},
      {500, 600});
  /* a fast one: the way goes through the line, no image is near it */
  WALK (9, "3:in ", 6, 2, {500, 100}, {600, 900}, {600, 900}, {600, 900});
  WALK (10, "", 6, 2, {100, 100}, {150, 990}, {150, 990}, {150, 990});

  /* sides; things without an id say nothing, but go on */
  im = image_new (0, num++);
  o = put (&im, "car", 9, 600, 900);
  p = put (&im, "car", 0, 600, 100);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpstr (text_of (o, "Door"), ==, "right side");
  g_assert_null (text_of (p, "Door"));
  g_assert_cmpuint (passed (&im), ==, 2);
  image_free (&im);

  /* only one way: the numbers go on, the other one is not there */
  g_assert_true (set (n, "{'at': {'*': [[0.2, 0.5], [0.8, 0.5]]}, 'dir': "
          "'in'}", NULL));
  WALK (11, "3:in ", 7, -1, {500, 400}, {500, 600}, {500, 600}, {500, 600},
      {500, 400}, {500, 400}, {500, 400});
  /* turned round, so another line: from 0 */
  g_assert_true (set (n, "{'at': {'*': [[0.8, 0.5], [0.2, 0.5]]}}", NULL));
  WALK (12, "3:out ", 0, 1, {500, 400}, {500, 600}, {500, 600}, {500, 600});

  /* the video starts again */
  ml_flow_node_reset (n, 0);
  WALK (12, "", 0, 0, {500, 400}, {500, 400});
  node_end (n);
  bad ("line", "{'at': {'*': [[0, 0]]}}", "at: ");
}

/* Two sources, and two Detects with the same ids, do not mix. */
static void
test_line_apart (void)
{
  MLFlowNode *n = node_new ("line", "{'at': {'*': [[0, 0.5], [1, 0.5]]}}");

  for (gint64 i = 0; i < 5; i++) {
    Image a = image_new (0, i), b = image_new (1, i);
    MLObjectMeta *up = put (&a, "car", 1, 500, 400);
    MLObjectMeta *other = put (&a, "person", 1, 500, i < 1 ? 400 : 600);

    put (&b, "car", 1, 500, 600);
    other->unique_component_id = IN + 1;
    ml_flow_node_process (n, &a.f);
    ml_flow_node_process (n, &b.f);
    g_assert_null (text_of (up, "Door crossed"));
    g_assert_cmpfloat (total_of (&a, "Door in"), ==, i >= 3);
    g_assert_cmpfloat (total_of (&b, "Door in"), ==, 0);
    image_free (&a);
    image_free (&b);
  }
  node_end (n);
}

/* ---- Count -------------------------------------------------------------------------- */

static void
test_count_now (void)
{
  MLFlowNode *n = node_new ("count", "{}");
  Image im = image_new (0, 0);

  put (&im, "car", 0, 100, 100);
  put (&im, "car", 0, 200, 100);
  put (&im, "bus", 0, 300, 100);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpfloat (total_of (&im, "count"), ==, 3);
  g_assert_cmpfloat (total_of (&im, "count car"), ==, 2);
  g_assert_cmpfloat (total_of (&im, "count bus"), ==, 1);
  g_assert_cmpuint (passed (&im), ==, 3);
  image_free (&im);

  im = image_new (0, 1);        /* and nothing stays */
  ml_flow_node_process (n, &im.f);
  g_assert_cmpfloat (total_of (&im, "count"), ==, 0);
  g_assert_cmpfloat (total_of (&im, "count car"), ==, -1);
  image_free (&im);

  g_assert_true (set (n, "{'by': 'all', 'name': 'busy'}", NULL));
  im = image_new (0, 2);
  put (&im, "car", 0, 100, 100);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpfloat (total_of (&im, "busy"), ==, 1);
  g_assert_cmpfloat (total_of (&im, "busy car"), ==, -1);
  image_free (&im);
  node_end (n);

  bad ("count", "{'by': ''}", "by: ");
  bad ("count", "{'how': 'turn', 'by': 'all'}", "by: ");
}

static const gchar *
ended_text (const MLFrameMeta *f)
{
  MLValue v;
  gboolean event = ml_frame_meta_get_value (f, Q (".event"), 0, &v);
  gboolean ended = ml_frame_meta_get_value (f, Q ("count ended"), 0, &v);

  g_assert_true (event == ended);
  return ended ? v.text : NULL;
}

/* 10 images a second. In each minute ids 1 to 5 come, and 10 more in the
 * first; each is there for 20 images. */
static void
test_count_minute (void)
{
  MLFlowNode *n = node_new ("count", "{'over': 'min'}");
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *late = ml_buffer_add_batch_meta (buf, 16);
  MLFrameMeta *f;
  MLValue v;

  for (gint64 i = 0; i < 1300; i++) {
    Image im = image_new (0, i);
    guint in_minute = (guint) (i % 600) / 20;

    if (in_minute < 5)
      put (&im, "car", in_minute + 1, 100, 100);
    else if (i < 600 && in_minute < 15)
      put (&im, "bus", in_minute + 1, 100, 100);
    ml_flow_node_process (n, &im.f);
    if (i == 0)
      g_assert_cmpfloat (total_of (&im, "count"), ==, 1);
    if (i == 599)
      g_assert_cmpfloat (total_of (&im, "count"), ==, 15);
    if (i == 600) {             /* tells the end of the first minute */
      g_assert_cmpfloat (total_of (&im, "count"), ==, 15);
      g_assert_cmpfloat (total_of (&im, "count car"), ==, 5);
      g_assert_cmpfloat (total_of (&im, "count bus"), ==, 10);
      g_assert_cmpstr (ended_text (im.f.meta), ==, "0:00:00");
    } else if (i == 1200) {
      g_assert_cmpfloat (total_of (&im, "count"), ==, 5);
      g_assert_cmpstr (ended_text (im.f.meta), ==, "0:01:00");
    } else {
      g_assert_null (ended_text (im.f.meta));
    }
    if (i == 601)               /* the thing on image 600 counts, too */
      g_assert_cmpfloat (total_of (&im, "count"), ==, 1);
    image_free (&im);
  }
  /* the video ends 10 s into the third minute */
  ml_flow_node_finish (n, late, OUT);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (late), ==, 1);
  f = ml_batch_meta_get_frame (late, 0);
  g_assert_cmpint (f->frame_num, ==, 1299);
  g_assert_true (ml_frame_meta_has_mark (f, ML_PORT_MASK (OUT)));
  g_assert_true (ml_frame_meta_get_value (f, Q ("count"), 0, &v));
  g_assert_cmpfloat (v.number, ==, 5);
  g_assert_cmpstr (ended_text (f), ==, "0:02:00");
  gst_buffer_unref (buf);
  /* once */
  buf = gst_buffer_new ();
  late = ml_buffer_add_batch_meta (buf, 16);
  ml_flow_node_finish (n, late, OUT);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (late), ==, 0);
  gst_buffer_unref (buf);
  node_end (n);
}

/* Track finds out that a car is a truck: it is counted once. Another value of
 * a thing can really have been two. */
static void
test_count_renamed (void)
{
  MLFlowNode *n = node_new ("count", "{'over': 'min'}");
  MLFlowNode *p = node_new ("count", "{'over': 'min', 'by': 'place'}");

  for (gint64 i = 0; i < 40; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *a = put (&im, i < 20 ? "car" : "truck", 1, 100, 100);

    put (&im, "car", 2, 400, 100);
    ml_object_meta_set_text (a, Q ("place"), IN, i < 20 ? "left" : "right",
        1);
    ml_flow_node_process (n, &im.f);
    g_assert_cmpfloat (total_of (&im, "count"), ==, 2);
    g_assert_cmpfloat (total_of (&im, "count car"), ==, i < 20 ? 2 : 1);
    g_assert_cmpfloat (total_of (&im, "count truck"), ==, i < 20 ? -1 : 1);
    image_free (&im);
  }
  for (gint64 i = 0; i < 40; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *a = put (&im, "car", 1, 100, 100);

    ml_object_meta_set_text (a, Q ("place"), IN, i < 20 ? "left" : "right",
        1);
    ml_flow_node_process (p, &im.f);
    g_assert_cmpfloat (total_of (&im, "count left"), ==, 1);
    g_assert_cmpfloat (total_of (&im, "count right"), ==, i < 20 ? -1 : 1);
    image_free (&im);
  }
  node_end (n);
  node_end (p);
}

/* A camera: the hours of the clock on the wall, here from 08:59:59. */
static void
test_count_clock (void)
{
  MLFlowNode *n = node_new ("count", "{'over': 'hour', 'by': 'all'}");
  GDateTime *t = g_date_time_new_local (2026, 12, 31, 8, 59, 59);
  gint64 wall = g_date_time_to_unix (t) * G_USEC_PER_SEC;

  for (guint i = 0; i < 20; i++) {
    Image im = image_new (0, i);
    im.f.wall_time = wall + i * 100000;
    put (&im, "car", i + 1, 100, 100);
    ml_flow_node_process (n, &im.f);
    g_assert_cmpstr (ended_text (im.f.meta), ==, i == 10 ?
        "2026-12-31 08:00" : NULL);
    g_assert_cmpfloat (total_of (&im, "count"), ==, i <= 9 ? i + 1 : i == 10 ?
        10 : i - 9);
    image_free (&im);
  }
  g_date_time_unref (t);
  node_end (n);
}

/* How often a light changes; not when it is not seen. */
static void
test_count_turn (void)
{
  static const gchar *const light[] = { "red", "red", "green", NULL, "green",
    "red", NULL, "green", "yellow"
  };
  static const guint turns[] = { 0, 0, 1, 1, 1, 2, 2, 3, 4 };
  MLFlowNode *n = node_new ("count", "{'how': 'turn', 'by': 'label'}");

  for (guint i = 0; i < G_N_ELEMENTS (light); i++) {
    Image im = image_new (0, i);
    MLObjectMeta *o = put (&im, "light", 7, 100, 100);
    MLObjectMeta *still = put (&im, "light", 8, 300, 100);

    if (light[i])
      ml_object_meta_set_text (o, Q ("label"), IN, light[i], 0.9f);
    ml_object_meta_set_text (still, Q ("label"), IN, "off", 0.9f);
    ml_flow_node_process (n, &im.f);
    g_assert_cmpfloat (number_of (o, "count"), ==, turns[i]);
    g_assert_cmpfloat (number_of (still, "count"), ==, 0);
    g_assert_cmpfloat (total_of (&im, "count"), ==, turns[i]);
    image_free (&im);
  }
  node_end (n);
}

static void
test_count_needs (void)
{
  static const struct { const gchar *set; gboolean id; } tries[] = {
    {"{}", FALSE}, {"{'over': 'min'}", TRUE}, {"{'how': 'turn'}", TRUE},
  };
  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    MLFlowNode *n = node_new ("count", tries[i].set);
    g_assert_cmpint ((ml_flow_node_needs (n) & ML_FLOW_NODE_NEEDS_ID) != 0,
        ==, tries[i].id);
    node_end (n);
  }
}

/* ---- Best --------------------------------------------------------------------------- */

/* "id:text:times:first-last " of the results on this image, or late. */
static void
add_results (GString *s, const MLFrameMeta *f)
{
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    if (ml_object_meta_has_mark (o, ML_PORT_MASK (OUT)))
      g_string_append_printf (s, "%" G_GUINT64_FORMAT ":%s:%g:%g-%g ",
          o->object_id, text_of (o, "text"), number_of (o, "times"),
          number_of (o, "first seen"), number_of (o, "last seen"));
  }
  /* an image goes on only with a result */
  g_assert_cmpint (ml_frame_meta_has_mark (f, ML_PORT_MASK (OUT)), ==,
      s->len > 0);
}

static gchar *
process_best (MLFlowNode *n, Image *im)
{
  GString *s = g_string_new (NULL);
  ml_flow_node_process (n, &im->f);
  add_results (s, im->f.meta);
  return g_string_free (s, FALSE);
}

static gchar *
finish_best (MLFlowNode *n)
{
  GString *s = g_string_new (NULL);
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *late = ml_buffer_add_batch_meta (buf, 16);

  ml_flow_node_finish (n, late, OUT);
  for (guint i = 0; i < ml_batch_meta_get_num_frames (late); i++)
    add_results (s, ml_batch_meta_get_frame (late, i));
  gst_buffer_unref (buf);
  return g_string_free (s, FALSE);
}

#define SAME(call, expected) \
  G_STMT_START { \
    gchar *same_ = call; \
    g_assert_cmpstr (same_, ==, expected); \
    g_free (same_); \
  } G_STMT_END

/* Car 1 from image 0 to 9: its plate is found on every second image, and read
 * wrong once with a high score. Car 2 is there all the time. */
static void
test_best_gone (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text', 'age': 5}");
  static const gchar *const read[] = { "AB1", "A81", "AB1", "AB1", "ABI" };

  for (gint64 i = 0; i < 30; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *two = put (&im, "car", 2, 800, 500), *one = NULL;
    const gchar *so_far = i < 2 ? "AB1" : i < 4 ? "A81" : "AB1";

    if (i < 10) {
      one = put (&im, "car", 1, 200, 500);
      if (i % 2 == 0)
        put_plate (&im, one, read[i / 2], i == 2 ? 0.99f : 0.6f + i / 100.f);
    }
    if (i == 20 || i == 21)
      put_plate (&im, two, "XY9", 0.5f);
    /* last seen on image 9: gone after 5 more, on the 15th */
    SAME (process_best (n, &im), i == 15 ? "1:AB1:5:0-0.9 " : "");
    if (one)
      g_assert_cmpstr (text_of (one, "best text"), ==, so_far);
    g_assert_cmpstr (text_of (two, "best text"), ==, i < 20 ? NULL : "XY9");
    if (i == 15) {
      MLObjectMeta *r = ml_frame_meta_get_object (im.f.meta, 1);
      MLValue v;
      g_assert_cmpstr (r->label, ==, "car");
      g_assert_cmpfloat (r->rect.left, ==, 150);
      g_assert_true (ml_object_meta_get_value (r, Q ("text"), 0, &v));
      g_assert_cmpfloat_with_epsilon (v.score, 0.66, 1e-4);     /* its best */
      g_assert_true (ml_object_meta_get_value (r, Q (".event"), 0, &v));
    }
    image_free (&im);
  }
  SAME (finish_best (n), "");   /* car 2 was read twice only */
  SAME (finish_best (n), "");
  node_end (n);
}

/* The end of the video, with less asked for: late rows, one for each id. */
static void
test_best_late (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text', 'min': 1}");
  Image im;

  for (gint64 i = 0; i < 3; i++)
    for (guint s = 0; s < 2; s++) {
      im = image_new (s, i);
      ml_frame_meta_set_number (im.f.meta, Q ("Gate in"), IN, i + s);
      put_plate (&im, put (&im, "car", 4, 200, 500), s ? "B" : "A", 0.9f);
      SAME (process_best (n, &im), "");
      image_free (&im);
    }
  {
    GstBuffer *buf = gst_buffer_new ();
    MLBatchMeta *late = ml_buffer_add_batch_meta (buf, 16);
    MLValue v;

    ml_flow_node_finish (n, late, OUT);
    g_assert_cmpuint (ml_batch_meta_get_num_frames (late), ==, 2);
    for (guint i = 0; i < 2; i++) {
      MLFrameMeta *f = ml_batch_meta_get_frame (late, i);
      MLObjectMeta *o = ml_frame_meta_get_object (f, 0);

      g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 1);
      g_assert_cmpstr (text_of (o, "text"), ==, f->source_id ? "B" : "A");
      g_assert_cmpint (f->frame_num, ==, 2);
      /* what was known about the last image */
      g_assert_true (ml_frame_meta_get_value (f, Q ("Gate in"), 0, &v));
      g_assert_cmpfloat (v.number, ==, 2 + f->source_id);
    }
    gst_buffer_unref (buf);
  }
  SAME (finish_best (n), "");
  node_end (n);
}

/* At the line, or as soon as there is enough after it; never without one. */
static void
test_best_line (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text', 'when': 'line', "
      "'age': 5}");

  for (gint64 i = 0; i < 40; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *a = i < 20 ? put (&im, "car", 1, 200, 500) : NULL;
    MLObjectMeta *b = i < 20 ? put (&im, "car", 2, 500, 500) : NULL;
    MLObjectMeta *c = i < 20 ? put (&im, "car", 3, 800, 500) : NULL;
    MLObjectMeta *d = i < 20 ? put (&im, "car", 4, 900, 500) : NULL;

    if (i < 20) {
      put_plate (&im, a, "A", 0.9f);
      if (i >= 8)               /* read for the first time after the line */
        put_plate (&im, b, "B", 0.9f);
      put_plate (&im, c, "C", 0.9f);    /* never crosses */
      if (i < 2)                /* crosses, but is read twice only */
        put_plate (&im, d, "D", 0.9f);
    }
    if (i == 5)
      for (guint k = 0; k < 3; k++)
        ml_object_meta_set_text (k == 0 ? a : k == 1 ? b : d,
            Q ("Gate crossed"), IN, "in", 1);
    SAME (process_best (n, &im), i == 5 ? "1:A:6:0-0.5 " : i == 10 ?
        "2:B:3:0-1 " : "");
    if (i == 10) {              /* the result still knows the way */
      MLObjectMeta *r = ml_frame_meta_get_object (im.f.meta,
          ml_frame_meta_get_num_objects (im.f.meta) - 1);
      g_assert_cmpstr (text_of (r, "Gate crossed"), ==, "in");
    }
    image_free (&im);
  }
  SAME (finish_best (n), "");
  node_end (n);
}

static void
test_best_time (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text', 'when': 'time', "
      "'sec': 2, 'age': 5}");

  for (gint64 i = 0; i < 40; i++) {
    Image im = image_new (0, i);

    if (i >= 3)
      put_plate (&im, put (&im, "car", 1, 200, 500), "A", 0.9f);
    if (i < 10)                 /* gone before its time is over */
      put_plate (&im, put (&im, "car", 2, 500, 500), "B", 0.9f);
    SAME (process_best (n, &im), i == 15 ? "2:B:10:0-0.9 " : i == 23 ?
        "1:A:21:0.3-2.3 " : "");
    image_free (&im);
  }
  node_end (n);
}

static void
test_best_keep (void)
{
  static const struct { const gchar *keep, *best; } tries[] = {
    {"most", "often"}, {"score", "clear"}, {"big", "near"},
  };

  for (guint k = 0; k < G_N_ELEMENTS (tries); k++) {
    gchar *json = g_strdup_printf ("{'what': 'label', 'keep': '%s'}",
        tries[k].keep);
    MLFlowNode *n = node_new ("best", json);
    GstBuffer *buf = gst_buffer_new ();
    MLBatchMeta *late = ml_buffer_add_batch_meta (buf, 16);

    for (gint64 i = 0; i < 6; i++) {
      Image im = image_new (0, i);
      MLObjectMeta *o = put (&im, "car", 1, 500, 500);

      o->rect.width = i == 4 ? 300 : 100;
      /* on the thing itself */
      ml_object_meta_set_text (o, Q ("label"), IN, i == 4 ? "near" : i == 5 ?
          "clear" : "often", i == 5 ? 0.95f : 0.6f);
      ml_flow_node_process (n, &im.f);
      image_free (&im);
    }
    ml_flow_node_finish (n, late, OUT);
    g_assert_cmpstr (text_of (ml_frame_meta_get_object
            (ml_batch_meta_get_frame (late, 0), 0), "label"), ==,
        tries[k].best);
    gst_buffer_unref (buf);
    g_free (json);
    node_end (n);
  }
}

/* A Filter lets only good plates through: the car is there all the same. And
 * settings that change keep what is known. */
static void
test_best_filtered (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text', 'age': 5, 'min': 3}");

  for (gint64 i = 0; i < 60; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *car = i < 40 ? put (&im, "car", 1, 200, 500) : NULL;

    if (car && i % 12 == 0)
      put_plate (&im, car, "A", 0.9f);
    if (car)
      g_ptr_array_remove (im.f.rows, car);
    if (i == 20)
      g_assert_true (set (n, "{'what': 'text', 'age': 5, 'min': 4}", NULL));
    SAME (process_best (n, &im), i == 45 ? "1:A:4:0-3.9 " : "");
    image_free (&im);
  }
  node_end (n);
}

/* Many different readings: what is kept has an end, and the one that comes
 * often wins. */
static void
test_best_many (void)
{
  MLFlowNode *n = node_new ("best", "{'what': 'text'}");

  for (gint64 i = 0; i < 300; i++) {
    Image im = image_new (0, i);
    gchar *text = i % 3 == 0 ? g_strdup ("GOOD") : g_strdup_printf ("X%d",
        (gint) i);
    put_plate (&im, put (&im, "car", 1, 200, 500), text, 0.9f);
    ml_flow_node_process (n, &im.f);
    image_free (&im);
    g_free (text);
  }
  SAME (finish_best (n), "1:GOOD:300:0-29.9 ");
  node_end (n);
}

/* ---- Save --------------------------------------------------------------------------- */

static gchar *
in_tmp (const gchar *name)
{
  return g_build_filename (tmp, name, NULL);
}

static gchar *
contents (const gchar *name)
{
  gchar *path = in_tmp (name), *text = NULL;
  g_file_get_contents (path, &text, NULL, NULL);
  g_free (path);
  return text;
}

static guint
n_lines (const gchar *name)
{
  gchar *text = contents (name);
  guint n = 0;
  for (gchar *p = text; p && *p; p++)
    n += *p == '\n';
  g_free (text);
  return n;
}

static MLFlowNode *
save_new (const gchar *file, const gchar *more)
{
  gchar *json = g_strdup_printf ("{'file': '%s/%s'%s}", tmp, file, more);
  MLFlowNode *n = node_new ("save", json);
  g_free (json);
  return n;
}

static void
end_save (MLFlowNode *n)
{
  GstBuffer *buf = gst_buffer_new ();
  ml_flow_node_finish (n, ml_buffer_add_batch_meta (buf, 16), OUT);
  gst_buffer_unref (buf);
}

static void
save_scene (MLFlowNode *n, gint64 num)
{
  Image im = image_new (2, num);
  MLObjectMeta *car = put (&im, "car", 12, 500, 500);

  put_plate (&im, car, "30A, \"1\"", 0.97f);
  ml_object_meta_set_number (car, Q ("speed"), IN, 3.5);
  ml_object_meta_set_text (car, Q ("Yard"), IN, "inside", ML_NO_SCORE);
  ml_frame_meta_set_number (im.f.meta, Q ("Door in"), IN, 4);
  ml_frame_meta_set_number (im.f.meta, Q ("count bus"), IN, 1);
  ml_frame_meta_set_number (im.f.meta, Q ("count car"), IN, 2);
  ml_object_meta_set_text (car, Q (".event"), IN, "x", 1);
  /* of a node in another branch */
  ml_object_meta_set_number (car, Q ("secret"), 40, 1);
  ml_flow_node_process (n, &im.f);
  image_free (&im);
}

static void
test_save_json (void)
{
  MLFlowNode *n = save_new ("a.jsonl", "");
  Image im = image_new (0, 5);

  save_scene (n, 3);
  ml_flow_node_process (n, &im.f);      /* nothing on it: its numbers */
  end_save (n);
  SAME (contents ("a.jsonl"),
      "{\"video_time\":0.3,\"source\":2,\"image\":3,\"name\":\"car\","
      "\"id\":12,\"box\":[450,400,100,100],\"score\":0.8,\"speed\":3.5,\"Yard\":\"inside\","
      "\"Door in\":4,\"count bus\":1,\"count car\":2}\n"
      "{\"video_time\":0.3,\"source\":2,\"image\":3,\"name\":\"plate\","
      "\"id\":12,\"box\":[450,390,100,100],\"score\":0.8,"
      "\"text\":\"30A, \\\"1\\\"\",\"text score\":0.97,"
      "\"parent\":{\"name\":\"car\",\"id\":12},\"speed\":3.5,\"Yard\":\"inside\","
      "\"Door in\":4,\"count bus\":1,\"count car\":2}\n"
      "{\"video_time\":0.5,\"source\":0,\"image\":5}\n");
  image_free (&im);

  /* a camera has the time of day */
  im = image_new (0, 6);
  im.f.wall_time = G_GINT64_CONSTANT (1798700000123456);
  ml_flow_node_process (n, &im.f);
  image_free (&im);
  node_end (n);
  {
    gchar *text = contents ("a.jsonl");
    gchar *line = g_strrstr (text, "{\"time\":\"2026-12-");
    GDateTime *t;
    gchar *when;

    g_assert_nonnull (line);
    when = g_strndup (line + 9, strcspn (line + 9, "\""));
    t = g_date_time_new_from_iso8601 (when, NULL);
    g_assert_nonnull (t);
    g_assert_cmpint (g_date_time_to_unix (t), ==, 1798700000);
    g_assert_cmpint (g_date_time_get_microsecond (t), ==, 123000);
    g_date_time_unref (t);
    g_free (when);
    g_free (text);
  }

  /* again: it goes on, also after a line that was cut off */
  {
    gchar *path = in_tmp ("a.jsonl");
    FILE *fp = g_fopen (path, "a");
    fputs ("{\"half", fp);
    fclose (fp);
    g_free (path);
  }
  n = save_new ("a.jsonl", "");
  im = image_new (0, 7);
  ml_flow_node_process (n, &im.f);
  image_free (&im);
  node_end (n);
  {
    gchar *text = contents ("a.jsonl");
    g_assert_nonnull (strstr (text, "{\"half\n{\"video_time\":0.7"));
    g_free (text);
  }
  g_assert_cmpuint (n_lines ("a.jsonl"), ==, 6);
}

static void
test_save_csv (void)
{
  const gchar *columns = ", 'columns': ['text', 'text score', 'Door in', "
      "'count'], 'groups': ['count']";
  MLFlowNode *n = save_new ("b.csv", columns);
  const gchar *expected = "time,video_time,source,image,name,id,x,y,width,"
      "height,score,text,text score,Door in,count,count each\n"
      ",0.3,2,3,car,12,450,400,100,100,0.8,,,4,,bus 1; car 2\n"
      ",0.3,2,3,plate,12,450,390,100,100,0.8,\"30A, \"\"1\"\"\",0.97,4,,"
      "bus 1; car 2\n";

  save_scene (n, 3);
  node_end (n);
  SAME (contents ("b.csv"), expected);

  /* the same columns: no second header */
  n = save_new ("b.csv", columns);
  save_scene (n, 4);
  g_assert_cmpuint (reports.warnings, ==, 0);

  /* other columns while it runs: another file, and nothing is lost */
  g_assert_cmpuint (n_lines ("b_2.csv"), ==, 0);
  {
    gchar *json = g_strdup_printf ("{'file': '%s/b.csv', 'columns': "
        "['speed']}", tmp);
    g_assert_true (set (n, json, NULL));
    g_free (json);
  }
  save_scene (n, 5);
  node_end (n);
  g_assert_cmpuint (n_lines ("b.csv"), ==, 5);
  SAME (contents ("b_2.csv"), "time,video_time,source,image,name,id,x,y,"
      "width,height,score,speed\n"
      ",0.5,2,5,car,12,450,400,100,100,0.8,3.5\n"
      ",0.5,2,5,plate,12,450,390,100,100,0.8,3.5\n");

  /* and when it starts: it says so; the second file fits */
  n = save_new ("b.csv", ", 'columns': ['speed']");
  g_assert_true (was_said ("b_2.csv"));
  node_end (n);
  g_assert_cmpuint (n_lines ("b_2.csv"), ==, 3);
}

/* Lines when something changes: "image name id text; ". */
static void
test_save_change (void)
{
  MLFlowNode *n = save_new ("c.csv", ", 'when': 'change', 'columns': "
      "['Door in', 'text']");
  /* image: car 1 on 0..9; its plate is read on 2 and 4 (the same), 6 (other)
   * and 7; car 2 from 5 on, never read; Door in goes up on 8 */
  const gchar *expected =
      "0,car,1,,0\n" "2,plate,1,A,0\n" "5,car,2,,0\n" "6,plate,1,B,0\n"
      "8,,,,1\n" "11,car,2,,1\n";
  GString *got = g_string_new (NULL);
  gchar *text, **lines;

  for (gint64 i = 0; i < 14; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *car = i < 10 ? put (&im, "car", 1, 100 + i, 500) : NULL;
    MLObjectMeta *two = i >= 5 ? put (&im, "car", 2, 800 - i, 500) : NULL;

    if (i == 2 || i == 4 || i == 6 || i == 7)
      put_plate (&im, car, i < 6 ? "A" : "B", 0.5f + i / 20.f);
    if (i == 11) {              /* an event counts even so */
      ml_object_meta_set_text (two, Q ("Door crossed"), IN, "in", 1);
      ml_object_meta_set_text (two, Q (".event"), IN, "Door crossed", 1);
    }
    ml_frame_meta_set_number (im.f.meta, Q ("Door in"), IN, i >= 8);
    ml_frame_meta_set_number (im.f.meta, Q ("light"), IN, 0.5 + i);
    ml_flow_node_process (n, &im.f);
    image_free (&im);
  }
  node_end (n);
  text = contents ("c.csv");
  lines = g_strsplit (text, "\n", -1);
  for (guint i = 1; lines[i] && *lines[i]; i++) {
    gchar **c = g_strsplit (lines[i], ",", -1);
    g_string_append_printf (got, "%s,%s,%s,%s,%s\n", c[3], c[4], c[5], c[12],
        c[11]);
    g_strfreev (c);
  }
  g_assert_cmpstr (got->str, ==, expected);
  g_strfreev (lines);
  g_free (text);
  g_string_free (got, TRUE);
}

/* A car crosses: its plate is news, too, though nothing on it has changed. */
static void
test_save_change_parent (void)
{
  MLFlowNode *n = save_new ("h.csv", ", 'when': 'change'");

  for (gint64 i = 0; i < 4; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *car = put (&im, "car", 1, 500, 500);

    put_plate (&im, car, "A", 0.9f);
    if (i == 2)
      ml_object_meta_set_text (car, Q (".event"), IN, "Door crossed", 1);
    ml_flow_node_process (n, &im.f);
    image_free (&im);
  }
  node_end (n);
  g_assert_cmpuint (n_lines ("h.csv"), ==, 1 + 2 + 2);
}

/* Without ids: when the names or texts on an image are others. A Count over
 * a minute goes up all the time: only its end is news. */
static void
test_save_change_others (void)
{
  MLFlowNode *n = save_new ("d.jsonl", ", 'when': 'change'");
  static const guint cars[] = { 0, 1, 1, 2, 2, 0, 2 };

  for (guint i = 0; i < G_N_ELEMENTS (cars); i++) {
    Image im = image_new (0, i);
    for (guint k = 0; k < cars[i]; k++)
      put (&im, "car", 0, 100 + k * 200 + i, 500);
    ml_flow_node_process (n, &im.f);
    image_free (&im);
  }
  end_save (n);
  g_assert_cmpuint (n_lines ("d.jsonl"), ==, 1 + 2 + 2);

  for (guint i = 0; i < 5; i++) {
    Image im = image_new (1, i);
    ml_frame_meta_set_number (im.f.meta, Q ("count"), IN, i + 1);
    ml_frame_meta_set_text (im.f.meta, Q (".quiet"), IN, "", 1);
    if (i == 3) {
      ml_frame_meta_set_text (im.f.meta, Q ("count ended"), IN, "0:00:00", 1);
      ml_frame_meta_set_text (im.f.meta, Q (".event"), IN, "count ended", 1);
    }
    ml_flow_node_process (n, &im.f);
    image_free (&im);
  }
  node_end (n);
  g_assert_cmpuint (n_lines ("d.jsonl"), ==, 6);
}

/* Left half white, right half black. */
static CVPixelBufferRef
picture_new (void)
{
  CVPixelBufferRef pb;
  guint8 *y, *c;
  gsize ys, cs;

  g_assert_cmpint (CVPixelBufferCreate (NULL, 1000, 1000,
          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, NULL, &pb), ==, 0);
  CVPixelBufferLockBaseAddress (pb, 0);
  y = CVPixelBufferGetBaseAddressOfPlane (pb, 0);
  c = CVPixelBufferGetBaseAddressOfPlane (pb, 1);
  ys = CVPixelBufferGetBytesPerRowOfPlane (pb, 0);
  cs = CVPixelBufferGetBytesPerRowOfPlane (pb, 1);
  for (guint i = 0; i < 1000; i++) {
    memset (y + i * ys, 235, 500);
    memset (y + i * ys + 500, 16, 500);
  }
  for (guint i = 0; i < 500; i++)
    memset (c + i * cs, 128, 1000);
  CVPixelBufferUnlockBaseAddress (pb, 0);
  return pb;
}

/* Size of a JPEG file: the frame header. */
static void
assert_jpeg (const gchar *name, guint w, guint h)
{
  gchar *path = in_tmp (name), *data;
  const guint8 *p;
  gsize len, i = 2;
  GError *err = NULL;

  g_file_get_contents (path, &data, &len, &err);
  g_assert_no_error (err);
  p = (const guint8 *) data;
  g_assert_cmpuint (p[0] << 8 | p[1], ==, 0xffd8);
  while (i + 9 < len && !(p[i + 1] >= 0xc0 && p[i + 1] <= 0xc3))
    i += 2 + (guint) (p[i + 2] << 8 | p[i + 3]);
  g_assert_cmpuint (i + 9, <, len);
  g_assert_cmpuint (p[i + 7] << 8 | p[i + 8], ==, w);
  g_assert_cmpuint (p[i + 5] << 8 | p[i + 6], ==, h);
  g_free (data);
  g_free (path);
}

static void
test_save_pictures (void)
{
  CVPixelBufferRef pb = picture_new ();
  MLFlowNode *n = save_new ("p.csv", ", 'pictures': 'thing'"), *best;
  Image im = image_new (0, 8);
  MLObjectMeta *car;
  gchar *text;

  im.f.pixels = pb;
  put (&im, "car", 12, 500, 500);
  put (&im, "dog", 0, 20, 60);  /* a part of it is outside */
  put (&im, "cat", 0, -200, 60);        /* all of it */
  ml_flow_node_process (n, &im.f);
  ml_flow_node_process (n, &im.f);      /* a loop: nothing is overwritten */
  node_end (n);
  image_free (&im);
  text = contents ("p.csv");
  g_assert_nonnull (strstr (text, "score,picture\n"));
  g_assert_nonnull (strstr (text, ",p_pictures/0_12_8.jpg\n"));
  g_assert_nonnull (strstr (text, ",p_pictures/0_12_8_2.jpg\n"));
  g_assert_nonnull (strstr (text, "cat,,-250,-40,100,100,0.8,\n"));
  g_free (text);
  assert_jpeg ("p_pictures/0_12_8.jpg", 100, 100);
  assert_jpeg ("p_pictures/0_8_2.jpg", 70, 60);

  /* the whole image, once for all its things; without the bars of 4:3 */
  n = save_new ("w.jsonl", ", 'pictures': 'whole'");
  im = image_new (0, 9);
  im.f.pixels = pb;
  im.f.meta->source_width = 800;
  im.f.meta->source_height = 400;
  put (&im, "car", 12, 500, 500);
  put (&im, "car", 13, 500, 500);
  ml_flow_node_process (n, &im.f);
  node_end (n);
  image_free (&im);
  text = contents ("w.jsonl");
  g_assert_cmpuint (n_lines ("w.jsonl"), ==, 2);
  g_assert_nonnull (strstr (text, "\"id\":12"));
  g_assert_nonnull (strstr (strstr (text, "w_pictures/0_9.jpg") + 5,
          "w_pictures/0_9.jpg"));
  g_free (text);
  assert_jpeg ("w_pictures/0_9.jpg", 1000, 500);

  /* Best keeps the picture of the best time, Save uses it: the thing has
   * gone, so also for "whole" */
  best = node_new ("best", "{'what': 'label', 'min': 1, 'age': 2}");
  n = save_new ("v.jsonl", ", 'pictures': 'whole'");
  for (gint64 i = 0; i < 8; i++) {
    im = image_new (0, i);
    im.f.pixels = pb;
    if (i < 4) {
      car = put (&im, "car", 5, 200 + i * 10, 500);
      car->rect.width = 100 + i * 10;
      ml_object_meta_set_text (car, Q ("label"), IN, "bus", i == 2 ? 0.9f :
          0.5f);
    }
    ml_flow_node_process (best, &im.f);
    if (ml_frame_meta_has_mark (im.f.meta, ML_PORT_MASK (OUT))) {
      g_ptr_array_set_size (im.f.rows, 0);
      g_ptr_array_add (im.f.rows, ml_frame_meta_get_object (im.f.meta, 0));
      im.f.upstream |= ML_PORT_MASK (OUT);
      im.f.port = OUT + 1;
      ml_flow_node_process (n, &im.f);
    }
    image_free (&im);
  }
  node_end (n);
  node_end (best);
  g_assert_cmpuint (n_lines ("v.jsonl"), ==, 1);
  text = contents ("v.jsonl");
  g_assert_nonnull (strstr (text, "\"picture\":\"v_pictures/0_5.jpg\""));
  g_assert_nonnull (strstr (text, "\"box\":[170,400,120,100]"));
  g_free (text);
  assert_jpeg ("v_pictures/0_5.jpg", 120, 100);
  CVPixelBufferRelease (pb);
}

/* Lines come faster than they can be written: all of them are there. */
static void
test_save_all (void)
{
  MLFlowNode *n = save_new ("e.jsonl", "");
  gint64 t = g_get_monotonic_time ();

  for (gint64 i = 0; i < 20000; i++)
    save_scene (n, i);
  end_save (n);                 /* they are on disk now */
  g_assert_cmpuint (n_lines ("e.jsonl"), ==, 40000);
  g_test_message ("40000 lines in %g s", (g_get_monotonic_time () - t) /
      1e6);
  save_scene (n, 1);
  g_usleep (1500000);           /* and after a second without an end */
  g_assert_cmpuint (n_lines ("e.jsonl"), ==, 40002);
  node_end (n);
}

/* No more room: here, for this process, after 100 kB. */
static void
test_save_full (void)
{
  struct rlimit old, small;
  MLFlowNode *n = save_new ("f.jsonl", "");
  gint64 i;

  signal (SIGXFSZ, SIG_IGN);
  getrlimit (RLIMIT_FSIZE, &old);
  small = old;
  small.rlim_cur = 100000;
  setrlimit (RLIMIT_FSIZE, &small);
  for (i = 0; i < 100000 && !ml_flow_node_has_failed (n); i++)
    save_scene (n, i);
  end_save (n);                 /* does not wait for ever */
  save_scene (n, i);
  node_end (n);
  setrlimit (RLIMIT_FSIZE, &old);
  g_assert_cmpint (i, <, 100000);
  g_assert_cmpuint (reports.failures, ==, 1);
  g_assert_true (was_said ("cannot write"));
  g_assert_true (was_said ("f.jsonl"));
}

static void
test_save_errors (void)
{
  MLFlowNode *n = ml_flow_node_new ("save", NULL);
  GError *err = NULL;
  Image im = image_new (0, 0);

  bad ("save", "{'file': 'a.txt'}", "file: ");
  bad ("save", "{'file': 'here/.csv'}", "file: ");
  g_assert_true (set (n, "{'file': '/not/there/a.csv'}", NULL));
  g_assert_false (ml_flow_node_start (n, &err));
  g_assert_nonnull (strstr (err->message, "/not/there/a.csv"));
  g_clear_error (&err);
  ml_flow_node_stop (n);
  /* a test of the flow writes nothing */
  g_assert_true (set (n, "{'file': '/not/there/a.csv', 'dry': true}", NULL));
  g_assert_true (ml_flow_node_start (n, NULL));
  ml_flow_node_process (n, &im.f);
  node_end (n);
  image_free (&im);

  /* a wrong file while it runs: the old one goes on */
  n = save_new ("g.jsonl", "");
  g_assert_false (set (n, "{'file': '/not/there/a.csv'}", &err));
  g_clear_error (&err);
  save_scene (n, 0);
  node_end (n);
  g_assert_cmpuint (n_lines ("g.jsonl"), ==, 2);
}

/* ---- Send --------------------------------------------------------------------------- */

/* A small web server. */
typedef struct {
  gint fd;
  guint port;
  GThread *thread;
  GMutex lock;
  GPtrArray *got;               /* bodies */
  GArray *times;                /* gint64 */
  gint bad;                     /* so many answers with status 500; atomic */
  gint slow_ms;                 /* atomic */
} Server;

static void
answer (Server *s, gint c)
{
  GString *in = g_string_new (NULL);
  const gchar *body, *len;
  gchar buf[65536];
  const gchar *reply;
  gssize n;
  gint64 now;

  for (;;) {
    while (!(body = strstr (in->str, "\r\n\r\n")) || !(len = strstr (in->str,
                "Content-Length: ")) || strlen (body + 4) < (gsize) atoi (len +
            16)) {
      n = recv (c, buf, sizeof (buf), 0);
      if (n <= 0)
        goto done;
      g_string_append_len (in, buf, n);
    }
    g_assert_true (g_str_has_prefix (in->str, "POST /hook HTTP/"));
    g_assert_nonnull (strstr (in->str, "Content-Type: application/json"));
    g_usleep ((gulong) g_atomic_int_get (&s->slow_ms) * 1000);
    now = g_get_monotonic_time ();
    g_mutex_lock (&s->lock);
    g_array_append_val (s->times, now);
    if (g_atomic_int_get (&s->bad) > 0) {
      g_atomic_int_add (&s->bad, -1);
      reply = "HTTP/1.1 500 No\r\nContent-Length: 2\r\n\r\nno";
    } else {
      g_ptr_array_add (s->got, g_strdup (body + 4));
      reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    }
    g_mutex_unlock (&s->lock);
    send (c, reply, strlen (reply), 0);
    g_string_truncate (in, 0);
  }
done:
  close (c);
  g_string_free (in, TRUE);
}

static gpointer
serve (gpointer data)
{
  Server *s = data;
  gint c;

  while ((c = accept (s->fd, NULL, NULL)) >= 0)
    answer (s, c);
  return NULL;
}

static void
server_start (Server *s)
{
  struct sockaddr_in a = { .sin_family = AF_INET };
  socklen_t len = sizeof (a);

  memset (s, 0, sizeof (*s));
  g_mutex_init (&s->lock);
  s->got = g_ptr_array_new_with_free_func (g_free);
  s->times = g_array_new (FALSE, FALSE, sizeof (gint64));
  a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
  s->fd = socket (AF_INET, SOCK_STREAM, 0);
  g_assert_cmpint (bind (s->fd, (struct sockaddr *) &a, sizeof (a)), ==, 0);
  g_assert_cmpint (listen (s->fd, 5), ==, 0);
  getsockname (s->fd, (struct sockaddr *) &a, &len);
  s->port = ntohs (a.sin_port);
  s->thread = g_thread_new ("server", serve, s);
}

/* After the node has gone. */
static void
server_stop (Server *s)
{
  shutdown (s->fd, SHUT_RDWR);
  close (s->fd);
  g_thread_join (s->thread);
  g_ptr_array_unref (s->got);
  g_array_unref (s->times);
  g_mutex_clear (&s->lock);
}

static guint
n_got (Server *s)
{
  guint n;
  g_mutex_lock (&s->lock);
  n = s->got->len;
  g_mutex_unlock (&s->lock);
  return n;
}

static MLFlowNode *
send_new (guint port, const gchar *more)
{
  gchar *json = g_strdup_printf ("{'to': 'http://127.0.0.1:%u/hook'%s}",
      port, more);
  MLFlowNode *n = node_new ("send", json);
  g_free (json);
  return n;
}

static void
send_thing (MLFlowNode *n, gint64 num, guint64 id)
{
  Image im = image_new (0, num);
  put (&im, "car", id, 500, 500);
  ml_flow_node_process (n, &im.f);
  g_assert_cmpuint (passed (&im), ==, 1);
  image_free (&im);
}

static void
send_image (MLFlowNode *n, gint64 num)
{
  send_thing (n, num, num + 1);
}

static void
test_send (void)
{
  Server s;
  MLFlowNode *n;
  gint64 t;

  server_start (&s);
  n = send_new (s.port, ", 'rest': 0.2");
  for (gint64 i = 0; i < 3; i++)
    send_image (n, i);
  send_thing (n, 3, 3);         /* nothing new */
  g_usleep (900000);
  g_assert_cmpuint (n_got (&s), ==, 3);
  g_assert_cmpstr (g_ptr_array_index (s.got, 0), ==, "{\"video_time\":0,"
      "\"source\":0,\"image\":0,\"name\":\"car\",\"id\":1,\"box\":[450,400,"
      "100,100],\"score\":0.8}");
  /* a rest between them */
  g_assert_cmpint (g_array_index (s.times, gint64, 1) - g_array_index
      (s.times, gint64, 0), >=, 190000);

  /* at the end no rests: 20 messages in much less than 4 s */
  for (gint64 i = 10; i < 30; i++)
    send_image (n, i);
  t = g_get_monotonic_time ();
  end_save (n);
  g_assert_cmpint (g_get_monotonic_time () - t, <, 2000000);
  g_assert_cmpuint (n_got (&s), ==, 23);
  node_end (n);
  g_assert_cmpuint (reports.warnings, ==, 0);
  server_stop (&s);

  bad ("send", "{'to': 'localhost'}", "to: ");
  bad ("send", "{'to': 'ftp://a/b'}", "to: ");
  bad ("send", "{'to': 'http://'}", "to: ");
}

/* The server fails twice: again after 1 and 2 seconds, in the same order. */
static void
test_send_again (void)
{
  Server s;
  MLFlowNode *n;
  gint64 a, b;

  server_start (&s);
  g_atomic_int_set (&s.bad, 2);
  n = send_new (s.port, ", 'rest': 0");
  send_image (n, 0);
  send_image (n, 1);
  for (guint i = 0; i < 60 && n_got (&s) < 2; i++)
    g_usleep (100000);
  g_assert_cmpuint (n_got (&s), ==, 2);
  g_assert_nonnull (strstr (g_ptr_array_index (s.got, 0), "\"image\":0"));
  a = g_array_index (s.times, gint64, 1) - g_array_index (s.times, gint64, 0);
  b = g_array_index (s.times, gint64, 2) - g_array_index (s.times, gint64, 1);
  g_assert_cmpint (a, >=, 990000);
  g_assert_cmpint (b, >=, 1990000);
  g_assert_cmpuint (reports.warnings, ==, 0);

  /* no more tries: it is lost, and said */
  g_atomic_int_set (&s.bad, 1);
  {
    gchar *json = g_strdup_printf ("{'to': 'http://127.0.0.1:%u/hook', "
        "'rest': 0, 'tries': 0}", s.port);
    g_assert_true (set (n, json, NULL));
    g_free (json);
  }
  send_image (n, 2);
  send_image (n, 3);
  for (guint i = 0; i < 30 && n_got (&s) < 3; i++)
    g_usleep (100000);
  g_assert_cmpuint (n_got (&s), ==, 3);
  g_assert_true (was_said ("1 message to http://127.0.0.1:"));
  g_assert_true (was_said ("status 500"));
  node_end (n);
  server_stop (&s);
}

/* Nobody is there: the images do not wait, not even at the end. */
static void
test_send_off (void)
{
  Server s;
  MLFlowNode *n;
  gint64 t = 0, worst = 0;
  guint port;

  server_start (&s);            /* to have a port that is free */
  port = s.port;
  server_stop (&s);
  n = send_new (port, "");
  for (gint64 i = 0; i < 3000; i++) {
    gint64 t0 = g_get_monotonic_time (), dt;
    send_image (n, i);
    dt = g_get_monotonic_time () - t0;
    t += dt;
    worst = MAX (worst, dt);
  }
  g_test_message ("3000 images: %g ms, the slowest %g ms", t / 1e3,
      worst / 1e3);
  g_assert_cmpint (t, <, 1500000);
  g_assert_cmpint (worst, <, 100000);
  t = g_get_monotonic_time ();
  end_save (n);
  node_end (n);
  g_assert_cmpint (g_get_monotonic_time () - t, <, 1000000);
  g_assert_true (was_said ("lost"));
  {
    /* 1,000 waited at most; every one is counted once */
    guint64 sum = 0;
    gchar **lines = g_strsplit (reports.said->str, "\n", -1);
    for (gchar **l = lines; *l && **l; l++)
      sum += g_ascii_strtoull (*l, NULL, 10);
    g_assert_cmpuint (sum, ==, 3000);
    g_strfreev (lines);
  }
}

/* A server that never answers in time does not hold the end for ever. */
static void
test_send_slow (void)
{
  Server s;
  MLFlowNode *n;
  gint64 t;

  server_start (&s);
  g_atomic_int_set (&s.slow_ms, 3000);
  n = send_new (s.port, "");
  for (gint64 i = 0; i < 10; i++)
    send_image (n, i);
  t = g_get_monotonic_time ();
  end_save (n);
  node_end (n);
  t = g_get_monotonic_time () - t;
  g_assert_cmpint (t, >=, 7000000);
  g_assert_cmpint (t, <, 10000000);
  g_assert_true (was_said ("lost: the flow has stopped"));
  server_stop (&s);
}

/* ---- Python -------------------------------------------------------------------------- */

static MLFlowNode *
python_new (const gchar *code, const gchar *more)
{
  gchar *text = g_strescape (code, "'");
  gchar *json = g_strdup_printf ("{\"code\": \"%s\"%s}", text, more);
  GError *err = NULL;
  MLFlowNode *n = node_new ("python", "{'folder': ''}");

  /* in `code`, ' is ' */
  ml_flow_node_configure_json (n, json, &err);
  g_assert_no_error (err);
  g_free (json);
  g_free (text);
  return n;
}

static void
test_python (void)
{
  MLFlowNode *n = python_new (
      "seen = 0\n"
      "def run(rows, values):\n"
      "    global seen\n"
      "    seen += 1\n"
      "    print('hello')\n"
      "    values['seen'] = seen\n"
      "    out = []\n"
      "    for r in rows:\n"
      "        if r['name'] == 'dog': continue\n"
      "        r['wide'] = r['box'][2] / 8\n"
      "        r['say'] = 'Xe \"' + r['name'] + '\"\\n' + str(values['Door in'])\n"
      "        r['fast'] = r.get('speed', 0) > 3\n"
      "        r['extra'] = 1\n"
      "        r['name'] = 'cat'\n"
      "        out.append(dict(r, more=float('nan')))\n"
      "    return out\n",
      ", \"gives\": [{\"name\": \"wide\", \"type\": \"number\"}, "
      "{\"name\": \"say\", \"type\": \"text\"}, "
      "{\"name\": \"fast\", \"type\": \"number\", \"of\": \"row\"}, "
      "{\"name\": \"more\", \"type\": \"number\"}, "
      "{\"name\": \"seen\", \"type\": \"number\", \"of\": \"image\"}]");
  GArray *gives = g_array_new (FALSE, FALSE, sizeof (MLFlowValueInfo));

  for (guint i = 0; i < 3; i++) {
    Image im = image_new (0, i);
    MLObjectMeta *car = put (&im, "car", 3, 200, 500);
    MLObjectMeta *dog = put (&im, "dog", 4, 200, 500);

    ml_object_meta_set_number (car, Q ("speed"), IN, 3.5);
    ml_frame_meta_set_number (im.f.meta, Q ("Door in"), IN, 7);
    ml_flow_node_process (n, &im.f);
    g_assert_cmpfloat (number_of (car, "wide"), ==, 12.5);
    g_assert_cmpstr (text_of (car, "say"), ==, "Xe \"car\"\n7");
    g_assert_cmpfloat (number_of (car, "fast"), ==, 1);
    g_assert_cmpfloat (number_of (car, "more"), ==, -1);
    g_assert_cmpstr (car->label, ==, "car");
    g_assert_cmpfloat (total_of (&im, "seen"), ==, i + 1);
    g_assert_true (ml_object_meta_has_mark (car, ML_PORT_MASK (OUT)));
    g_assert_false (ml_object_meta_has_mark (dog, ML_PORT_MASK (OUT)));
    g_assert_true (ml_frame_meta_has_mark (im.f.meta, ML_PORT_MASK (OUT)));
    image_free (&im);
  }
  /* once each: "extra" is not in the list, "name" is not new */
  g_assert_cmpuint (reports.failures, ==, 0);
  g_assert_cmpuint (reports.warnings, ==, 2);
  g_assert_true (was_said ("'extra' is new"));
  g_assert_true (was_said ("changed 'name'"));

  ml_flow_node_gives (n, gives);
  g_assert_cmpuint (gives->len, ==, 5);
  g_assert_true (g_array_index (gives, MLFlowValueInfo, 4).on_image);
  for (guint i = 0; i < gives->len; i++)
    g_free (g_array_index (gives, MLFlowValueInfo, i).name);
  g_array_unref (gives);
  node_end (n);

  bad ("python", "{'gives': {}}", "gives: ");
  bad ("python", "{'gives': [{'name': 'a'}]}", "gives: number 1");
  bad ("python", "{'gives': [{'name': 'a', 'type': 'int'}]}", "gives: ");
  bad ("python", "{'gives': [{'name': 'a', 'type': 'text', 'on': 1}]}",
      "gives: ");
}

/* Many large images: more than fits into the line between the programs. */
static void
test_python_large (void)
{
  MLFlowNode *n = python_new ("def run(rows, values):\n    return rows\n",
      "");
  Image im = image_new (0, 0);
  gchar *text = g_strnfill (2000, 'x');

  for (guint i = 0; i < 500; i++)
    ml_object_meta_set_text (put (&im, "car", i + 1, 100, 100), Q ("text"),
        IN, text, 1);
  for (guint i = 0; i < 5; i++)
    ml_flow_node_process (n, &im.f);
  g_assert_cmpuint (passed (&im), ==, 500);
  g_assert_cmpuint (reports.failures + reports.warnings, ==, 0);
  image_free (&im);
  g_free (text);
  node_end (n);
}

static void
test_python_errors (void)
{
  static const struct { const gchar *code, *say; } tries[] = {
    {"def run(rows, values):\n    x = 1\n    return 1 / 0\n",
        "line 3: ZeroDivisionError: division by zero"},
    {"def run(rows, values):\n    pass\n", "return rows"},
    {"def run(rows, values):\n    return [{'name': 'new'}]\n",
        "must return rows"},
    {"import os\ndef run(rows, values):\n    os._exit(3)\n", "has ended"},
    {"def run(rows, values):\n    exit()\n", "SystemExit"},
  };
  static const struct { const gchar *code, *say; } unreadable[] = {
    {"def run(rows, values)\n    return rows\n", "line 1: SyntaxError"},
    {"x = 3\n", "no def run"},
    {"\nimport not_there_at_all\n", "line 2: ModuleNotFoundError"},
  };
  MLFlowNode *n;

  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    Image im = image_new (0, 0);
    put (&im, "car", 1, 100, 100);

    n = python_new (tries[i].code, "");
    ml_flow_node_process (n, &im.f);
    g_assert_true (ml_flow_node_has_failed (n));
    if (!was_said (tries[i].say))
      g_error ("\"%s\" is not in %s", tries[i].say, reports.said->str);
    node_end (n);

    /* or only this image is left out, and the next one is tried */
    n = python_new (tries[i].code, ", \"fail\": \"skip\"");
    for (guint k = 0; k < 4; k++)
      ml_flow_node_process (n, &im.f);
    g_assert_false (ml_flow_node_has_failed (n));
    g_assert_cmpuint (passed (&im), ==, 0);
    g_assert_false (ml_frame_meta_has_mark (im.f.meta, ML_PORT_MASK (OUT)));
    g_assert_cmpuint (reports.warnings, ==, 1);
    node_end (n);
    image_free (&im);
  }
  for (guint i = 0; i < G_N_ELEMENTS (unreadable); i++) {
    gchar *text = g_strescape (unreadable[i].code, NULL);
    gchar *json = g_strdup_printf ("{\"code\": \"%s\", \"fail\": \"skip\"}",
        text);
    GError *err = NULL;

    n = ml_flow_node_new ("python", NULL);
    g_assert_true (ml_flow_node_configure_json (n, json, NULL));
    g_assert_false (ml_flow_node_start (n, &err));
    if (!strstr (err->message, unreadable[i].say))
      g_error ("\"%s\" is not in %s", unreadable[i].say, err->message);
    g_clear_error (&err);
    node_end (n);

    /* while it runs: the code that was there goes on */
    n = python_new ("def run(rows, values):\n    return rows\n", "");
    g_assert_false (ml_flow_node_configure_json (n, json, &err));
    g_clear_error (&err);
    {
      Image im = image_new (0, 0);
      put (&im, "car", 1, 100, 100);
      ml_flow_node_process (n, &im.f);
      g_assert_cmpuint (passed (&im), ==, 1);
      image_free (&im);
    }
    node_end (n);
    g_free (json);
    g_free (text);
  }
}

static gboolean
is_there (const gchar *command)
{
  gchar *line = g_strdup_printf ("pgrep -f \"%s\"", command);
  gint status = 0;

  g_assert_true (g_spawn_command_line_sync (line, NULL, NULL, &status, NULL));
  g_free (line);
  return status == 0;
}

/* An endless loop: 5 seconds, then the flow stops; or, with skip, after the
 * third one. Its processes do not stay. */
static void
test_python_hangs (void)
{
  const gchar *code = "import subprocess, time\n"
      "p = subprocess.Popen(['sleep', '1234.5'])\n"
      "def run(rows, values):\n"
      "    if values['image'] == 1: return rows\n"
      "    while True: pass\n";
  MLFlowNode *n = python_new (code, "");
  Image im = image_new (0, 0), good = image_new (0, 1);
  gint64 t = g_get_monotonic_time ();

  put (&im, "car", 1, 100, 100);
  put (&good, "car", 1, 100, 100);
  ml_flow_node_process (n, &im.f);
  t = g_get_monotonic_time () - t;
  g_assert_cmpint (t, >=, 4900000);
  g_assert_cmpint (t, <, 6500000);
  g_assert_true (was_said ("no answer for 5 seconds"));
  g_assert_true (ml_flow_node_has_failed (n));
  t = g_get_monotonic_time ();
  ml_flow_node_process (n, &im.f);      /* nobody waits again */
  node_end (n);
  g_assert_cmpint (g_get_monotonic_time () - t, <, 500000);

  n = python_new (code, ", \"fail\": \"skip\"");
  ml_flow_node_process (n, &im.f);
  ml_flow_node_process (n, &good.f);    /* a new program: it works */
  g_assert_cmpuint (passed (&good), ==, 1);
  for (guint i = 0; i < 2; i++)
    ml_flow_node_process (n, &im.f);
  g_assert_false (ml_flow_node_has_failed (n));
  ml_flow_node_process (n, &im.f);
  g_assert_true (ml_flow_node_has_failed (n));
  node_end (n);
  image_free (&im);
  image_free (&good);

  g_usleep (200000);
  g_assert_false (is_there ("sleep 1234.5"));
}

/* This program is killed while the script hangs: the script must not go on
 * for ever. */
static void
test_python_orphan (void)
{
  if (g_test_subprocess ()) {
    MLFlowNode *n = python_new ("import subprocess\n"
        "subprocess.Popen(['sleep', '4321.5'])\n"
        "def run(rows, values):\n"
        "    while True: pass\n", "");
    Image im = image_new (0, 0);
    ml_flow_node_process (n, &im.f);
    return;
  }
  g_test_trap_subprocess (NULL, 2 * G_USEC_PER_SEC, 0);
  g_assert_true (g_test_trap_reached_timeout ());
  for (guint i = 0; i < 40 && is_there ("sleep 4321.5"); i++)
    g_usleep (100000);
  g_assert_false (is_there ("sleep 4321.5"));
}

/* ------------------------------------------------------------------------ */

static void
remove_all (const gchar *path)
{
  GDir *d = g_dir_open (path, 0, NULL);
  const gchar *name;

  while (d && (name = g_dir_read_name (d))) {
    gchar *p = g_build_filename (path, name, NULL);
    remove_all (p);
    g_free (p);
  }
  if (d)
    g_dir_close (d);
  g_remove (path);
}

int
main (int argc, char **argv)
{
  gchar *python;
  gint ret;

  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  tmp = g_dir_make_tmp ("mlsteps-XXXXXX", NULL);

  g_test_add_func ("/steps/zone", test_zone);
  g_test_add_func ("/steps/line", test_line);
  g_test_add_func ("/steps/line/apart", test_line_apart);
  g_test_add_func ("/steps/count/now", test_count_now);
  g_test_add_func ("/steps/count/minute", test_count_minute);
  g_test_add_func ("/steps/count/renamed", test_count_renamed);
  g_test_add_func ("/steps/count/clock", test_count_clock);
  g_test_add_func ("/steps/count/turn", test_count_turn);
  g_test_add_func ("/steps/count/needs", test_count_needs);
  g_test_add_func ("/steps/best/gone", test_best_gone);
  g_test_add_func ("/steps/best/late", test_best_late);
  g_test_add_func ("/steps/best/line", test_best_line);
  g_test_add_func ("/steps/best/time", test_best_time);
  g_test_add_func ("/steps/best/keep", test_best_keep);
  g_test_add_func ("/steps/best/filtered", test_best_filtered);
  g_test_add_func ("/steps/best/many", test_best_many);
  g_test_add_func ("/steps/save/json", test_save_json);
  g_test_add_func ("/steps/save/csv", test_save_csv);
  g_test_add_func ("/steps/save/change", test_save_change);
  g_test_add_func ("/steps/save/change-parent", test_save_change_parent);
  g_test_add_func ("/steps/save/change-others", test_save_change_others);
  g_test_add_func ("/steps/save/pictures", test_save_pictures);
  g_test_add_func ("/steps/save/all", test_save_all);
  g_test_add_func ("/steps/save/full", test_save_full);
  g_test_add_func ("/steps/save/errors", test_save_errors);
  g_test_add_func ("/steps/send", test_send);
  g_test_add_func ("/steps/send/again", test_send_again);
  g_test_add_func ("/steps/send/off", test_send_off);
  g_test_add_func ("/steps/send/slow", test_send_slow);
  python = g_find_program_in_path ("python3");
  if (python) {
    g_test_add_func ("/steps/python", test_python);
    g_test_add_func ("/steps/python/large", test_python_large);
    g_test_add_func ("/steps/python/errors", test_python_errors);
    g_test_add_func ("/steps/python/hangs", test_python_hangs);
    g_test_add_func ("/steps/python/orphan", test_python_orphan);
  }
  g_free (python);
  ret = g_test_run ();
  remove_all (tmp);
  g_free (tmp);
  return ret;
}
