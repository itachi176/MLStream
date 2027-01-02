/*
 * Integration tests for mlosd: black BGRA frames, objects injected at known
 * positions, then pixels checked on the border, inside, on the label and
 * outside.
 */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlpixelbuffermemory.h>

#define W 320
#define H 240

typedef struct {
  guint8 r, g, b;
} RGB;

/* of "person" and "car" */
static const RGB class0 = { 77, 181, 255 };
static const RGB class2 = { 52, 224, 161 };
static const RGB black = { 0, 0, 0 };

static MLRect box_a = { 100, 100, 120, 80 };     /* class 2, "car" */
static MLRect box_b = { 20, 20, 40, 40 };        /* class 0, "person" */
static const gchar *label_a = "car";

static GstPadProbeReturn
add_objects (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
  MLObjectMeta *o;

  (void) pad;
  (void) data;
  o = ml_batch_meta_acquire_object (b);
  o->class_id = 2;
  o->confidence = 0.9f;
  o->rect = box_a;
  g_strlcpy (o->label, label_a, ML_MAX_LABEL_SIZE);
  ml_frame_meta_add_object (f, o);

  o = ml_batch_meta_acquire_object (b);
  o->class_id = 0;
  o->confidence = 0.8f;
  o->rect = box_b;
  ml_object_meta_set_label (o, "person");
  ml_frame_meta_add_object (f, o);
  return GST_PAD_PROBE_OK;
}

/* The surface seen on a pad (last buffer). */
static GstPadProbeReturn
note_surface (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  (void) pad;
  *(CVPixelBufferRef *) data =
      ml_buffer_peek_pixel_buffer (GST_PAD_PROBE_INFO_BUFFER (info), 0);
  return GST_PAD_PROBE_OK;
}

static void
add_probe (GstElement *pipe, const gchar *element, const gchar *pad_name,
    GstPadProbeCallback func, gpointer data)
{
  GstElement *e = gst_bin_get_by_name (GST_BIN (pipe), element);
  GstPad *pad = gst_element_get_static_pad (e, pad_name);

  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, func, data, NULL);
  gst_object_unref (pad);
  gst_object_unref (e);
}

/* Run 3 black frames through mlosd; return the last sample. */
static GstSample *
render (const gchar *osd_props, gboolean with_objects)
{
  GError *err = NULL;
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=3 pattern=black ! "
      "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! mlupload ! "
      "m.sink_0 mlstreammux name=m width=%d height=%d ! "
      "video/x-raw(memory:MLPixelBuffer),format=BGRA ! mlosd name=osd %s ! "
      "appsink name=sink sync=false", W, H, W, H, osd_props);
  GstElement *pipe = gst_parse_launch (desc, &err);
  GstElement *sink;
  GstSample *last = NULL, *s;
  CVPixelBufferRef in = NULL, out = NULL;

  g_assert_no_error (err);
  if (with_objects)
    add_probe (pipe, "osd", "sink", add_objects, NULL);
  add_probe (pipe, "osd", "sink", note_surface, &in);
  add_probe (pipe, "osd", "src", note_surface, &out);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
              10 * GST_SECOND))) {
    if (last)
      gst_sample_unref (last);
    last = s;
  }
  g_assert_nonnull (last);
  g_assert_true (in == out);    /* nobody else holds it: drawn in place */
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_free (desc);
  return last;
}

static RGB
px (GstSample *s, guint x, guint y)
{
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (gst_sample_get_buffer
      (s), 0);
  RGB c;
  CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  const guint8 *p = (const guint8 *) CVPixelBufferGetBaseAddress (pb) +
      y * CVPixelBufferGetBytesPerRow (pb) + x * 4;
  c = (RGB) { p[2], p[1], p[0] };
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  return c;
}

static void
expect (GstSample *s, guint x, guint y, RGB want, const gchar *what)
{
  RGB got = px (s, x, y);
  if (ABS ((gint) got.r - want.r) > 12 || ABS ((gint) got.g - want.g) > 12 ||
      ABS ((gint) got.b - want.b) > 12)
    g_error ("%s at (%u,%u): got (%u,%u,%u) want (%u,%u,%u)", what, x, y,
        got.r, got.g, got.b, want.r, want.g, want.b);
}

/* ---- as a node of a flow ------------------------------------------------ */

/* Box A has mark 1 and values, box B has none; the frame has mark 1. */
static GstPadProbeReturn
mark_box_a (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
  MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
  MLClassification c = { 4, 0, 0.5f, "WWWWWWWWWWWW" };

  (void) pad;
  (void) data;
  ml_frame_meta_mark (f, 1);
  ml_object_meta_mark (o, 1);
  ml_object_meta_add_classification (o, &c);
  ml_object_meta_set_text (o, g_quark_from_string ("text"), 2, "WWWWWWWW",
      0.9f);
  ml_frame_meta_set_number (f, g_quark_from_string ("Gate in"), 3, 1234567);
  return GST_PAD_PROBE_OK;
}

/* One black source of 320x240 through mux and mltiler (WxH, 2 tiles across)
 * or without mltiler (tiler NULL). ' stands for \". */
static GstSample *
render_flow (const gchar *osd_props, const gchar *mux_size,
    const gchar *tiler)
{
  gchar **parts = g_strsplit (osd_props, "'", -1);
  gchar *props = g_strjoinv ("\\\"", parts);
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=2 pattern=black ! "
      "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! mlupload ! "
      "m.sink_0 mlstreammux name=m enable-padding=true %s ! %s"
      "video/x-raw(memory:MLPixelBuffer),format=BGRA ! "
      "mlosd name=osd border-width=2 %s ! appsink name=sink sync=false", W, H,
      mux_size, tiler ? tiler : "", props);
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch (desc, &err), *sink;
  GstSample *last = NULL, *s;

  g_assert_no_error (err);
  add_probe (pipe, "osd", "sink", add_objects, NULL);
  add_probe (pipe, "osd", "sink", mark_box_a, NULL);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  if (gst_element_set_state (pipe, GST_STATE_PLAYING) !=
      GST_STATE_CHANGE_FAILURE)
    while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
                10 * GST_SECOND))) {
      if (last)
        gst_sample_unref (last);
      last = s;
    }
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_strfreev (parts);
  g_free (props);
  g_free (desc);
  return last;
}

/* How far right the label of box A goes: light text on a dark plate. */
static guint
label_end (GstSample *s)
{
  guint end = 0;

  for (guint x = 0; x < W; x++)
    for (guint y = (guint) box_a.top - 30; y < (guint) box_a.top - 2; y++)
      if (px (s, x, y).r > 120)
        end = x;
  return end;
}

static void
test_marks_and_values (void)
{
  const gchar *size = "width=320 height=240";
  guint x = (guint) box_a.left, y = (guint) (box_a.top + 40), plain, cls;
  guint bx = (guint) box_b.left, by = (guint) (box_b.top + 20);
  GstSample *s = render_flow ("", size, NULL);

  expect (s, bx, by, class0, "B without in-marks");
  cls = label_end (s);
  gst_sample_unref (s);
  s = render_flow ("in-marks=2", size, NULL);
  expect (s, x, y, class2, "A, marked");
  expect (s, bx, by, black, "B, not marked");
  gst_sample_unref (s);
  s = render_flow ("in-marks=4", size, NULL);   /* nor is the frame */
  expect (s, x, y, black, "A, other mark");
  gst_sample_unref (s);

  /* no values from upstream: the plain label, without the classification */
  s = render_flow ("display-values=true upstream=1", size, NULL);
  plain = label_end (s);
  g_assert_cmpuint (plain, <, 160);
  g_assert_cmpuint (cls, >, plain + 40);
  gst_sample_unref (s);
  s = render_flow ("display-values=true upstream=4", size, NULL);
  g_assert_cmpuint (label_end (s), >, plain + 40);
  gst_sample_unref (s);
}

#define SHAPES "shapes=\"[{'type':'line','name':'Gate','at':" \
    "{'*':[[0.25,0.75],[0.75,0.75]]}},{'type':'zone','name':'','at':" \
    "{'*':[[0.5,0.1],[0.9,0.1],[0.9,0.5],[0.5,0.5]]}}]\" display-bbox=false"

static const RGB shape_color = { 143, 117, 255 };

/* (x, y): where 0..1 of the source's picture is on the surface */
static void
check_shapes (GstSample *s, gdouble left, gdouble top, gdouble w, gdouble h)
{
#define AT(px, py) (guint) (left + (px) * w), (guint) (top + (py) * h)
  RGB fill = { 20, 16, 36 };

  expect (s, AT (0.7, 0.75), shape_color, "line");
  expect (s, AT (0.2, 0.75), black, "left of the line");
  expect (s, AT (0.5, 0.75 + 6.0 / h), shape_color, "arrow: down is in");
  expect (s, AT (0.5, 0.75 - 6.0 / h), black, "no arrow on the other side");
  expect (s, AT (0.9, 0.3), shape_color, "zone, right edge");
  expect (s, AT (0.7, 0.4), fill, "in the zone");
  expect (s, AT (0.95, 0.3), black, "out of the zone");
}

/* Where the text of the line ends. */
static guint
gate_text_end (GstSample *s)
{
  guint end = 0;

  for (guint x = 80; x < W; x++)
    for (guint y = 158; y < 175; y++) {
      RGB p = px (s, x, y);
      if (p.r > 140 && p.g > 140 && p.b > 140)
        end = x;
    }
  return end;
}

static void
test_shapes (void)
{
  GstSample *s = render_flow (SHAPES " display-text=false",
      "width=320 height=240", NULL);

  check_shapes (s, 0, 0, 320, 240);
  gst_sample_unref (s);
  /* 4:3 in 640x240: bars of 160 left and right */
  s = render_flow (SHAPES " display-text=false", "width=640 height=240", NULL);
  check_shapes (s, 160, 0, 320, 240);
  gst_sample_unref (s);
  /* and squeezed into the left half of 640x480 */
  s = render_flow (SHAPES " display-text=false", "width=640 height=240",
      "mltiler rows=1 columns=2 width=640 height=480 ! ");
  check_shapes (s, 80, 0, 160, 480);
  gst_sample_unref (s);

  /* the name, and its number when it comes from upstream */
  s = render_flow (SHAPES " upstream=1", "width=320 height=240", NULL);
  g_assert_cmpuint (gate_text_end (s), >, 90);
  g_assert_cmpuint (gate_text_end (s), <, 125);
  gst_sample_unref (s);
  s = render_flow (SHAPES " upstream=8", "width=320 height=240", NULL);
  g_assert_cmpuint (gate_text_end (s), >, 150);
  gst_sample_unref (s);

  /* wrong ones: an error at start */
  g_assert_null (render_flow ("shapes=\"{}\"", "width=320 height=240", NULL));
  g_assert_null (render_flow ("shapes=\"[{'type':'ring'}]\"",
          "width=320 height=240", NULL));
  g_assert_null (render_flow ("shapes=\"[{'type':'line','name':'x','at':"
          "{'*':[[0,0]]}}]\"", "width=320 height=240", NULL));
}

/* Label: some pixel in the strip just above the box has the class colour: the
 * stripe at its left. */
static gboolean
label_drawn (GstSample *s, const MLRect *r, RGB c)
{
  guint y = (guint) r->top - 5;
  for (guint x = (guint) r->left; x < (guint) (r->left + 3); x++) {
    RGB p = px (s, x, y);
    if (ABS ((gint) p.r - c.r) < 12 && ABS ((gint) p.g - c.g) < 12 &&
        ABS ((gint) p.b - c.b) < 12)
      return TRUE;
  }
  return FALSE;
}

static void
test_boxes_and_labels (void)
{
  GstSample *s = render ("", TRUE);
  guint cx = (guint) (box_a.left + box_a.width / 2);
  guint cy = (guint) (box_a.top + box_a.height / 2);

  /* border of box A (2 px, drawn inside the rect), all four sides */
  expect (s, (guint) box_a.left, cy, class2, "left edge");
  expect (s, (guint) (box_a.left + box_a.width) - 1, cy, class2, "right edge");
  expect (s, cx, (guint) (box_a.top + box_a.height) - 1, class2, "bottom");
  /* fine in the middle, strong at the corners */
  expect (s, (guint) box_a.left + 2, cy, black, "beside the fine edge");
  expect (s, (guint) box_a.left + 2, (guint) box_a.top + 8, class2, "corner");
  /* inside and outside untouched */
  expect (s, cx, cy, black, "inside box");
  expect (s, cx, (guint) (box_a.top + box_a.height) + 3, black, "below box");
  expect (s, W - 5, H - 5, black, "far corner");
  /* labels in each class colour */
  g_assert_true (label_drawn (s, &box_a, class2));
  g_assert_true (label_drawn (s, &box_b, class0));
  /* a different class gets a different colour */
  expect (s, (guint) box_b.left, (guint) (box_b.top + box_b.height / 2),
      class0, "class 0 edge");
  gst_sample_unref (s);
}

/* A wide line does not cover a small object, nor a label another one. */
static void
test_small_and_crowded (void)
{
  const MLRect a = box_a, b = box_b;
  GstSample *s;
  guint n = 0;

  box_b = (MLRect) { 20, 40, 42, 42 };
  s = render ("border-width=32", TRUE);
  expect (s, 20, 61, class0, "edge");
  expect (s, 20 + 5, 61, black, "inside a small box");
  expect (s, 41, 61, black, "its middle");
  gst_sample_unref (s);

  /* both at one place: the second label goes below */
  box_a = (MLRect) { 100, 100, 60, 40 };
  box_b = (MLRect) { 100, 100, 58, 40 };
  s = render ("", TRUE);
  g_assert_true (label_drawn (s, &box_a, class2));
  for (guint y = 142; y < 165; y++) {
    RGB p = px (s, 100, y);
    n += ABS ((gint) p.r - class0.r) < 12 && ABS ((gint) p.b - class0.b) < 12;
  }
  g_assert_cmpuint (n, >, 8);
  gst_sample_unref (s);

  /* at the edge of the picture it stays inside */
  box_a = (MLRect) { 280, 0, 40, 30 };
  box_b = b;
  s = render ("", TRUE);
  n = 0;
  for (guint x = 240; x < W; x++)
    n += px (s, x, 40).r > 120;
  g_assert_cmpuint (n, >, 5);
  gst_sample_unref (s);
  box_a = a;
}

static void
test_text_off (void)
{
  GstSample *s = render ("display-text=false", TRUE);
  expect (s, (guint) box_a.left, (guint) (box_a.top + 40), class2, "edge");
  g_assert_false (label_drawn (s, &box_a, class2));
  gst_sample_unref (s);
}

static void
test_bbox_off (void)
{
  GstSample *s = render ("display-bbox=false", TRUE);
  expect (s, (guint) box_a.left, (guint) (box_a.top + 40), black, "no edge");
  g_assert_true (label_drawn (s, &box_a, class2));
  gst_sample_unref (s);
}

static void
test_no_objects_untouched (void)
{
  GstSample *s = render ("", FALSE);
  for (guint y = 0; y < H; y += 17)
    for (guint x = 0; x < W; x += 13)
      expect (s, x, y, black, "untouched");
  gst_sample_unref (s);
}

/* A tee before mlosd: the other branch keeps the clean picture. */
static void
test_shared_surface (void)
{
  GError *err = NULL;
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=3 pattern=black ! "
      "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! mlupload ! "
      "m.sink_0 mlstreammux name=m width=%d height=%d ! "
      "video/x-raw(memory:MLPixelBuffer),format=BGRA ! tee name=t "
      "t. ! queue ! mlosd ! appsink name=drawn sync=false "
      "t. ! queue ! appsink name=clean sync=false", W, H, W, H);
  const gchar *names[2] = { "drawn", "clean" };
  GstElement *pipe = gst_parse_launch (desc, &err), *sinks[2];
  GstSample *last[2] = { NULL, NULL }, *s;
  guint x = (guint) box_a.left, y = (guint) (box_a.top + 40);

  g_assert_no_error (err);
  add_probe (pipe, "t", "sink", add_objects, NULL);
  for (guint i = 0; i < 2; i++)
    sinks[i] = gst_bin_get_by_name (GST_BIN (pipe), names[i]);
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (guint i = 0; i < 2; i++)
    while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sinks[i]),
                10 * GST_SECOND))) {
      if (last[i])
        gst_sample_unref (last[i]);
      last[i] = s;
    }
  expect (last[0], x, y, class2, "edge, drawn branch");
  expect (last[1], x, y, black, "edge, clean branch");
  g_assert_false (label_drawn (last[1], &box_b, class0));

  gst_element_set_state (pipe, GST_STATE_NULL);
  for (guint i = 0; i < 2; i++) {
    gst_sample_unref (last[i]);
    gst_object_unref (sinks[i]);
  }
  gst_object_unref (pipe);
  g_free (desc);
}

/* Count light pixels in the top-left corner (the FPS text). */
static guint
white_in_corner (GstSample *s)
{
  guint n = 0;
  for (guint y = 4; y < 24; y++)
    for (guint x = 4; x < 90; x++) {
      RGB p = px (s, x, y);
      if (p.r > 140 && p.g > 140 && p.b > 140)
        n++;
    }
  return n;
}

static void
test_fps_overlay (void)
{
  GstSample *off = render ("", FALSE);
  GstSample *on = render ("display-fps=true", FALSE);

  g_assert_cmpuint (white_in_corner (off), ==, 0);
  /* text is drawn even without objects (whole-surface frame -> (0,0)) */
  g_assert_cmpuint (white_in_corner (on), >, 20);
  expect (on, W - 5, H - 5, black, "rest of frame");
  gst_sample_unref (off);
  gst_sample_unref (on);
}

/* Labels come from models and applications: not always valid UTF-8. */
static void
test_invalid_label (void)
{
  GstSample *s;

  label_a = "caf\xc3";
  s = render ("", TRUE);
  g_assert_cmpuint (label_end (s), >, (guint) box_a.left + 30);
  gst_sample_unref (s);
  label_a = "car";
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/osd/boxes-and-labels", test_boxes_and_labels);
  g_test_add_func ("/osd/small-and-crowded", test_small_and_crowded);
  g_test_add_func ("/osd/text-off", test_text_off);
  g_test_add_func ("/osd/bbox-off", test_bbox_off);
  g_test_add_func ("/osd/no-objects-untouched", test_no_objects_untouched);
  g_test_add_func ("/osd/shared-surface", test_shared_surface);
  g_test_add_func ("/osd/invalid-label", test_invalid_label);
  g_test_add_func ("/osd/fps-overlay", test_fps_overlay);
  g_test_add_func ("/osd/marks-and-values", test_marks_and_values);
  g_test_add_func ("/osd/shapes", test_shapes);
  return g_test_run ();
}
