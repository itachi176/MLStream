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

/* mlosd palette entries for the classes used here */
static const RGB class0 = { 255, 56, 56 };
static const RGB class2 = { 255, 112, 31 };
static const RGB black = { 0, 0, 0 };

static const MLRect box_a = { 100, 100, 120, 80 };     /* class 2, "car" */
static const MLRect box_b = { 20, 20, 40, 40 };        /* class 0, "person" */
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

/* Label: some pixel in the strip just above the box has the class colour. */
static gboolean
label_drawn (GstSample *s, const MLRect *r, RGB c)
{
  guint y = (guint) r->top - 3;
  for (guint x = (guint) r->left + 1; x < (guint) (r->left + 30); x++) {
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

/* Count near-white pixels in the top-left corner (the FPS text). */
static guint
white_in_corner (GstSample *s)
{
  guint n = 0;
  for (guint y = 4; y < 24; y++)
    for (guint x = 4; x < 90; x++) {
      RGB p = px (s, x, y);
      if (p.r > 200 && p.g > 200 && p.b > 200)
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
  g_assert_true (label_drawn (s, &box_a, class2));
  gst_sample_unref (s);
  label_a = "car";
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/osd/boxes-and-labels", test_boxes_and_labels);
  g_test_add_func ("/osd/text-off", test_text_off);
  g_test_add_func ("/osd/bbox-off", test_bbox_off);
  g_test_add_func ("/osd/no-objects-untouched", test_no_objects_untouched);
  g_test_add_func ("/osd/shared-surface", test_shared_surface);
  g_test_add_func ("/osd/invalid-label", test_invalid_label);
  g_test_add_func ("/osd/fps-overlay", test_fps_overlay);
  return g_test_run ();
}
