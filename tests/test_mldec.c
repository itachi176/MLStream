/*
 * Integration tests for mldec / mldownload.
 * Test clips are generated on the fly with vtenc (B-frames enabled), so no
 * media files are needed. Requires GST_PLUGIN_PATH to contain the built
 * mlstream plugin (set by meson).
 */
#include <gst/app/gstappsink.h>
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <mlstream/mlpixelbuffermemory.h>

#define N_FRAMES 60
#define WIDTH 640
#define HEIGHT 360              /* not a multiple of 16: exercises cropping */

static gchar *tmp_dir;

/* Run a pipeline to EOS; fail the test on error. */
static void
run_to_eos (const gchar *desc)
{
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch (desc, &err);
  GstBus *bus;
  GstMessage *msg;

  g_assert_no_error (err);
  bus = gst_element_get_bus (pipe);
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  msg = gst_bus_timed_pop_filtered (bus, 30 * GST_SECOND,
      GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (msg);
  if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR) {
    gchar *dbg = NULL;
    gst_message_parse_error (msg, &err, &dbg);
    g_error ("pipeline '%s' failed: %s (%s)", desc, err->message, dbg);
  }
  gst_message_unref (msg);
  gst_object_unref (bus);
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (pipe);
}

static gchar *
make_clip (const gchar *codec)
{
  gchar *path = g_strdup_printf ("%s/clip_%s.mp4", tmp_dir, codec);
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=%d pattern=white ! "
      "video/x-raw,width=%d,height=%d,framerate=30/1 ! "
      "vtenc_%s allow-frame-reordering=true realtime=false ! %sparse ! "
      "mp4mux ! filesink location=%s", N_FRAMES, WIDTH, HEIGHT, codec, codec,
      path);
  run_to_eos (desc);
  g_free (desc);
  return path;
}

typedef void (*SampleCheck) (GstSample *sample, guint index);

/* Decode a clip through `tail` into an appsink; return number of frames. */
static guint
decode (const gchar *clip, const gchar *codec, const gchar *tail,
    SampleCheck check)
{
  GError *err = NULL;
  gchar *desc = g_strdup_printf ("filesrc location=%s ! qtdemux ! %sparse ! "
      "mldec ! %s ! appsink name=sink sync=false", clip, codec, tail);
  GstElement *pipe = gst_parse_launch (desc, &err);
  GstElement *sink;
  GstClockTime last_pts = GST_CLOCK_TIME_NONE;
  guint count = 0;

  g_assert_no_error (err);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);

  for (;;) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
        10 * GST_SECOND);
    if (!s)
      break;
    GstBuffer *buf = gst_sample_get_buffer (s);

    /* Presentation order even with B-frames. */
    g_assert_true (GST_BUFFER_PTS_IS_VALID (buf));
    if (GST_CLOCK_TIME_IS_VALID (last_pts))
      g_assert_cmpuint (GST_BUFFER_PTS (buf), >, last_pts);
    last_pts = GST_BUFFER_PTS (buf);

    if (check)
      check (s, count);
    count++;
    gst_sample_unref (s);
  }

  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_free (desc);
  return count;
}

static void
check_caps_feature (GstSample *s, const gchar *format)
{
  GstCaps *caps = gst_sample_get_caps (s);
  GstCapsFeatures *f = gst_caps_get_features (caps, 0);
  GstStructure *st = gst_caps_get_structure (caps, 0);
  gint w = 0, h = 0;

  g_assert_true (gst_caps_features_contains (f,
          ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER));
  g_assert_cmpstr (gst_structure_get_string (st, "format"), ==, format);
  gst_structure_get_int (st, "width", &w);
  gst_structure_get_int (st, "height", &h);
  g_assert_cmpint (w, ==, WIDTH);
  g_assert_cmpint (h, ==, HEIGHT);
}

/* White in video-range NV12: Y ≈ 235. */
static void
check_nv12_zero_copy (GstSample *s, guint index)
{
  GstBuffer *buf = gst_sample_get_buffer (s);
  CVPixelBufferRef pb;

  check_caps_feature (s, "NV12");
  g_assert_cmpuint (gst_buffer_n_memory (buf), ==, 1);
  pb = ml_buffer_peek_pixel_buffer (buf, 0);
  g_assert_nonnull (pb);
  g_assert_nonnull (CVPixelBufferGetIOSurface (pb));
  g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, WIDTH);
  g_assert_cmpuint (CVPixelBufferGetHeight (pb), ==, HEIGHT);

  if (index % 10 == 0) {
    CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
    const guint8 *y = CVPixelBufferGetBaseAddressOfPlane (pb, 0);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane (pb, 0);
    guint8 v = y[(HEIGHT / 2) * stride + WIDTH / 2];
    CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
    g_assert_cmpuint (v, >=, 225);
  }
}

static void
check_bgra (GstSample *s, guint index)
{
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (gst_sample_get_buffer (s),
      0);

  check_caps_feature (s, "BGRA");
  g_assert_cmpuint (CVPixelBufferGetPixelFormatType (pb), ==,
      kCVPixelFormatType_32BGRA);
  if (index == 0) {
    CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
    const guint8 *px = CVPixelBufferGetBaseAddress (pb);
    guint8 g = px[(HEIGHT / 2) * CVPixelBufferGetBytesPerRow (pb) +
        (WIDTH / 2) * 4 + 1];
    CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
    g_assert_cmpuint (g, >=, 240);
  }
}

static void
check_downloaded (GstSample *s, guint index)
{
  GstBuffer *buf = gst_sample_get_buffer (s);
  GstVideoInfo info;
  GstVideoFrame vf;

  (void) index;
  g_assert_null (ml_buffer_peek_pixel_buffer (buf, 0));   /* system memory */
  g_assert_true (gst_video_info_from_caps (&info, gst_sample_get_caps (s)));
  g_assert_true (gst_video_frame_map (&vf, &info, buf, GST_MAP_READ));
  const guint8 *y = GST_VIDEO_FRAME_PLANE_DATA (&vf, 0);
  g_assert_cmpuint (y[(HEIGHT / 2) * GST_VIDEO_FRAME_PLANE_STRIDE (&vf, 0) +
          WIDTH / 2], >=, 225);
  gst_video_frame_unmap (&vf);
}

static void
test_h264 (void)
{
  gchar *clip = make_clip ("h264");
  g_assert_cmpuint (decode (clip, "h264", "identity", check_nv12_zero_copy),
      ==, N_FRAMES);
  g_free (clip);
}

static void
test_h265 (void)
{
  gchar *clip = make_clip ("h265");
  g_assert_cmpuint (decode (clip, "h265", "identity", check_nv12_zero_copy),
      ==, N_FRAMES);
  g_free (clip);
}

static void
test_bgra_output (void)
{
  gchar *clip = make_clip ("h264");
  g_assert_cmpuint (decode (clip, "h264",
          "video/x-raw(memory:MLPixelBuffer),format=BGRA", check_bgra),
      ==, N_FRAMES);
  g_free (clip);
}

static void
test_download (void)
{
  gchar *clip = make_clip ("h264");
  g_assert_cmpuint (decode (clip, "h264",
          "mldownload ! video/x-raw,format=NV12", check_downloaded),
      ==, N_FRAMES);
  g_free (clip);
}

int
main (int argc, char **argv)
{
  int ret;

  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  tmp_dir = g_dir_make_tmp ("mldec-test-XXXXXX", NULL);
  g_assert_nonnull (tmp_dir);

  g_test_add_func ("/mldec/h264", test_h264);
  g_test_add_func ("/mldec/h265", test_h265);
  g_test_add_func ("/mldec/bgra-output", test_bgra_output);
  g_test_add_func ("/mldec/download", test_download);

  ret = g_test_run ();

  /* best-effort cleanup */
  GDir *d = g_dir_open (tmp_dir, 0, NULL);
  const gchar *name;
  while (d && (name = g_dir_read_name (d))) {
    gchar *p = g_build_filename (tmp_dir, name, NULL);
    g_remove (p);
    g_free (p);
  }
  if (d)
    g_dir_close (d);
  g_rmdir (tmp_dir);
  g_free (tmp_dir);
  return ret;
}
