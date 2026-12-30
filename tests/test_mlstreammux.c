/*
 * Integration tests for mlstreammux (+ mlupload).
 * Sources are videotestsrc ! mlupload, so no media files are needed.
 */
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlpixelbuffermemory.h>
#include <sys/resource.h>

#define MAX_SRC 16

typedef struct {
  guint batches;
  guint frames;
  guint per_source[MAX_SRC];
  gint64 next_frame_num[MAX_SRC];
  guint size_histogram[MAX_SRC + 1];    /* batches with k frames */
  guint passthrough[MAX_SRC];           /* frames that were not copied */
} Stats;

typedef struct {
  guint out_w, out_h;
  void (*extra) (GstBuffer *buf, MLBatchMeta *batch, gpointer data);
  gpointer extra_data;
} Expect;

#define TAG_KEY CFSTR ("mlstream.test.source")

/* Tag every frame leaving mlupload N with N (non-propagating attachment:
 * VTPixelTransfer does not copy it, so only pass-through frames keep it). */
static GstPadProbeReturn
tag_input_pixbuf (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (GST_PAD_PROBE_INFO_BUFFER
      (info), 0);
  gint32 src = GPOINTER_TO_INT (data);
  (void) pad;
  if (pb) {
    CFNumberRef n = CFNumberCreate (NULL, kCFNumberSInt32Type, &src);
    CVBufferSetAttachment (pb, TAG_KEY, n, kCVAttachmentMode_ShouldNotPropagate);
    CFRelease (n);
  }
  return GST_PAD_PROBE_OK;
}

static gint
input_tag (CVPixelBufferRef pb)
{
  CFTypeRef v = CVBufferCopyAttachment (pb, TAG_KEY, NULL);
  gint32 src = -1;
  if (v) {
    CFNumberGetValue (v, kCFNumberSInt32Type, &src);
    CFRelease (v);
  }
  return src;
}

/* Build "mux ! appsink" + one branch per source, run to EOS, collect. */
static void
run_mux (const gchar *mux_props, const gchar **branches, guint n_src,
    const Expect *expect, Stats *st, guint timeout_s)
{
  GString *desc = g_string_new (NULL);
  GError *err = NULL;
  GstElement *pipe, *sink;

  memset (st, 0, sizeof (*st));
  g_string_append_printf (desc, "mlstreammux name=m %s ! appsink name=sink "
      "sync=false ", mux_props);
  for (guint i = 0; i < n_src; i++)
    g_string_append_printf (desc, " %s ! mlupload name=up%u ! m.sink_%u ",
        branches[i], i, i);

  pipe = gst_parse_launch (desc->str, &err);
  g_assert_no_error (err);

  for (guint i = 0; i < n_src; i++) {
    gchar name[16];
    g_snprintf (name, sizeof (name), "up%u", i);
    GstElement *up = gst_bin_get_by_name (GST_BIN (pipe), name);
    GstPad *src = gst_element_get_static_pad (up, "src");
    gst_pad_add_probe (src, GST_PAD_PROBE_TYPE_BUFFER, tag_input_pixbuf,
        GINT_TO_POINTER (i), NULL);
    gst_object_unref (src);
    gst_object_unref (up);
  }

  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);

  for (;;) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
        timeout_s * GST_SECOND);
    if (!s)
      break;
    GstBuffer *buf = gst_sample_get_buffer (s);
    MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
    guint nf;

    g_assert_nonnull (batch);
    nf = ml_batch_meta_get_num_frames (batch);
    g_assert_cmpuint (nf, >=, 1);
    g_assert_cmpuint (nf, ==, gst_buffer_n_memory (buf));
    st->size_histogram[nf]++;

    for (guint i = 0; i < nf; i++) {
      MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
      CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (buf, f->batch_id);

      g_assert_cmpuint (f->batch_id, ==, i);
      g_assert_cmpuint (f->source_id, <, n_src);
      g_assert_nonnull (pb);
      g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, expect->out_w);
      g_assert_cmpuint (CVPixelBufferGetHeight (pb), ==, expect->out_h);
      g_assert_cmpuint (f->pipeline_width, ==, expect->out_w);
      g_assert_cmpuint (f->pipeline_height, ==, expect->out_h);

      /* Each source's frames arrive in order, none lost or duplicated. */
      g_assert_cmpint (f->frame_num, ==, st->next_frame_num[f->source_id]);
      st->next_frame_num[f->source_id]++;
      st->per_source[f->source_id]++;

      gint tag = input_tag (pb);
      if (tag >= 0) {
        g_assert_cmpint (tag, ==, f->source_id);   /* right frame, right slot */
        st->passthrough[f->source_id]++;
      }
    }

    if (expect->extra)
      expect->extra (buf, batch, expect->extra_data);
    st->batches++;
    st->frames += nf;
    gst_sample_unref (s);
  }

  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_string_free (desc, TRUE);
}

static gchar *
src_desc (guint frames, guint w, guint h, const gchar *extra)
{
  return g_strdup_printf ("videotestsrc num-buffers=%u %s ! "
      "video/x-raw,format=NV12,width=%u,height=%u,framerate=30/1",
      frames, extra ? extra : "", w, h);
}

/* ---- 8 sources -> batches of 8 --------------------------------------- */

static void
test_batch8 (void)
{
  const gchar *b[8];
  Expect e = { 640, 360, NULL, NULL };
  Stats st;

  for (guint i = 0; i < 8; i++)
    b[i] = src_desc (30, 640, 360, NULL);
  run_mux ("batch-size=8 width=640 height=360", b, 8, &e, &st, 10);

  g_assert_cmpuint (st.batches, ==, 30);
  g_assert_cmpuint (st.size_histogram[8], ==, 30);
  for (guint i = 0; i < 8; i++) {
    g_assert_cmpuint (st.per_source[i], ==, 30);
    /* same size and format as the output: zero-copy pass-through */
    g_assert_cmpuint (st.passthrough[i], ==, 30);
    g_free ((gchar *) b[i]);
  }
}

/* ---- batch-size 0 = number of pads ----------------------------------- */

static void
test_auto_batch_size (void)
{
  const gchar *b[3];
  Expect e = { 320, 240, NULL, NULL };
  Stats st;

  for (guint i = 0; i < 3; i++)
    b[i] = src_desc (5, 320, 240, NULL);
  run_mux ("width=320 height=240", b, 3, &e, &st, 10);
  g_assert_cmpuint (st.size_histogram[3], ==, 5);
  for (guint i = 0; i < 3; i++)
    g_free ((gchar *) b[i]);
}

/* ---- scaling vs pass-through ----------------------------------------- */

static void
test_scale_and_passthrough (void)
{
  const gchar *b[3] = {
    src_desc (20, 640, 360, NULL),      /* matches output: pass-through */
    src_desc (20, 320, 240, NULL),      /* upscaled */
    src_desc (20, 1280, 720, NULL),     /* downscaled */
  };
  Expect e = { 640, 360, NULL, NULL };
  Stats st;

  run_mux ("width=640 height=360", b, 3, &e, &st, 10);
  g_assert_cmpuint (st.batches, ==, 20);
  g_assert_cmpuint (st.passthrough[0], ==, 20);
  g_assert_cmpuint (st.passthrough[1], ==, 0);
  g_assert_cmpuint (st.passthrough[2], ==, 0);
  for (guint i = 0; i < 3; i++)
    g_free ((gchar *) b[i]);
}

/* ---- enable-padding: 4:3 white into 16:9 has black side bars ---------- */

typedef struct {
  guint8 edge_y;
  guint8 center_y;
  gboolean seen;
} Pixels;

static void
sample_pixels (GstBuffer *buf, MLBatchMeta *batch, gpointer data)
{
  Pixels *px = data;
  MLFrameMeta *f = ml_batch_meta_get_frame (batch, 0);
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (buf, f->batch_id);

  if (px->seen)
    return;
  CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  const guint8 *y = CVPixelBufferGetBaseAddressOfPlane (pb, 0);
  size_t stride = CVPixelBufferGetBytesPerRowOfPlane (pb, 0);
  size_t h = CVPixelBufferGetHeight (pb), w = CVPixelBufferGetWidth (pb);
  px->edge_y = y[(h / 2) * stride + 10];
  px->center_y = y[(h / 2) * stride + w / 2];
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  px->seen = TRUE;
}

static void
check_padding (gboolean padding, Pixels *px)
{
  const gchar *b[1] = { src_desc (3, 320, 240, "pattern=white") };
  Expect e = { 640, 360, sample_pixels, px };
  Stats st;
  gchar *props = g_strdup_printf ("width=640 height=360 enable-padding=%s",
      padding ? "true" : "false");

  memset (px, 0, sizeof (*px));
  run_mux (props, b, 1, &e, &st, 10);
  g_assert_true (px->seen);
  g_free (props);
  g_free ((gchar *) b[0]);
}

static void
test_enable_padding (void)
{
  Pixels px;

  check_padding (FALSE, &px);   /* stretched: white everywhere */
  g_assert_cmpuint (px.edge_y, >=, 200);
  g_assert_cmpuint (px.center_y, >=, 200);

  check_padding (TRUE, &px);    /* letterboxed: black bars left/right */
  g_assert_cmpuint (px.edge_y, <=, 40);
  g_assert_cmpuint (px.center_y, >=, 200);
}

/* ---- per-stream EOS ---------------------------------------------------- */

static void
test_per_stream_eos (void)
{
  const gchar *b[3] = {
    src_desc (10, 320, 240, NULL),
    src_desc (20, 320, 240, NULL),
    src_desc (30, 320, 240, NULL),
  };
  Expect e = { 320, 240, NULL, NULL };
  Stats st;

  run_mux ("batch-size=3 width=320 height=240", b, 3, &e, &st, 10);
  g_assert_cmpuint (st.batches, ==, 30);
  g_assert_cmpuint (st.size_histogram[3], ==, 10);
  g_assert_cmpuint (st.size_histogram[2], ==, 10);
  g_assert_cmpuint (st.size_histogram[1], ==, 10);
  g_assert_cmpuint (st.per_source[0], ==, 10);
  g_assert_cmpuint (st.per_source[1], ==, 20);
  g_assert_cmpuint (st.per_source[2], ==, 30);
  for (guint i = 0; i < 3; i++)
    g_free ((gchar *) b[i]);
}

/* ---- more sources than batch-size: round robin ------------------------ */

static void
test_round_robin (void)
{
  const gchar *b[4];
  Expect e = { 320, 240, NULL, NULL };
  Stats st;

  for (guint i = 0; i < 4; i++)
    b[i] = src_desc (10, 320, 240, NULL);
  run_mux ("batch-size=2 width=320 height=240", b, 4, &e, &st, 10);
  g_assert_cmpuint (st.frames, ==, 40);
  g_assert_cmpuint (st.size_histogram[2], ==, 20);
  for (guint i = 0; i < 4; i++) {
    g_assert_cmpuint (st.per_source[i], ==, 10);
    g_free ((gchar *) b[i]);
  }
}

/* ---- live: slow source must not stall the batch ----------------------- */

static void
test_live_timeout (void)
{
  const gchar *b[2] = {
    "videotestsrc is-live=true num-buffers=45 ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=30/1",
    "videotestsrc is-live=true num-buffers=3 ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=2/1",
  };
  Expect e = { 320, 240, NULL, NULL };
  Stats st;

  run_mux ("batch-size=2 width=320 height=240 batched-push-timeout=50000",
      b, 2, &e, &st, 10);

  /* Nothing lost from either source... */
  g_assert_cmpuint (st.per_source[0], ==, 45);
  g_assert_cmpuint (st.per_source[1], ==, 3);
  /* ...and the 30 fps source was not throttled to the 2 fps one: almost
   * every batch is a partial one pushed on timeout. */
  g_assert_cmpuint (st.batches, >=, 42);
  g_assert_cmpuint (st.size_histogram[1], >=, 40);
}

/* ---- sync-inputs: 30 fps + 25 fps keep their own pace ------------------ */

typedef struct {
  guint late;                   /* frames outside their batch's time slot */
} SlotCheck;

static void
check_slot (GstBuffer *buf, MLBatchMeta *batch, gpointer data)
{
  SlotCheck *c = data;
  GstClockTime t0 = GST_BUFFER_PTS (buf);

  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch); i++) {
    GstClockTime pts = ml_batch_meta_get_frame (batch, i)->pts;
    /* segments start at 0: pts == running time; slot = 1/30 s */
    if (pts < t0 || pts >= t0 + GST_SECOND / 30)
      c->late++;
  }
}

static void
test_sync_inputs_mixed_rates (void)
{
  const gchar *b[2] = {
    "videotestsrc num-buffers=60 ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=30/1",
    "videotestsrc num-buffers=50 ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=25/1",
  };
  SlotCheck c = { 0 };
  Expect e = { 320, 240, check_slot, &c };
  Stats st;

  /* 2 s of video: 60 batches, the 25 fps source in 50 of them */
  run_mux ("width=320 height=240", b, 2, &e, &st, 10);
  g_assert_cmpuint (st.batches, ==, 60);
  g_assert_cmpuint (st.per_source[0], ==, 60);
  g_assert_cmpuint (st.per_source[1], ==, 50);
  g_assert_cmpuint (st.size_histogram[2], ==, 50);
  g_assert_cmpuint (st.size_histogram[1], ==, 10);
  g_assert_cmpuint (c.late, ==, 0);

  /* legacy mode: both advance one frame per batch, the 25 fps source runs
   * ahead of the 30 fps one */
  c.late = 0;
  run_mux ("width=320 height=240 sync-inputs=false", b, 2, &e, &st, 10);
  g_assert_cmpuint (st.batches, ==, 60);
  g_assert_cmpuint (st.size_histogram[2], ==, 50);
  g_assert_cmpuint (c.late, >, 0);
}

/* ---- live: every camera silent, no EOS --------------------------------- */

static gdouble
cpu_seconds (void)
{
  struct rusage u;
  getrusage (RUSAGE_SELF, &u);
  return u.ru_utime.tv_sec + u.ru_stime.tv_sec +
      (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

static void
test_live_idle (void)
{
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch ("appsrc name=src is-live=true "
      "do-timestamp=true format=time caps=video/x-raw,format=NV12,width=320,"
      "height=240,framerate=30/1 ! mlupload ! mlstreammux width=320 "
      "height=240 ! appsink name=sink sync=false", &err);
  GstElement *src, *sink;
  gdouble cpu;

  g_assert_no_error (err);
  src = gst_bin_get_by_name (GST_BIN (pipe), "src");
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (guint i = 0; i < 5; i++) {
    GstSample *s;
    g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (src),
            gst_buffer_new_allocate (NULL, 320 * 240 * 3 / 2, NULL)), ==,
        GST_FLOW_OK);
    s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 * GST_SECOND);
    g_assert_nonnull (s);
    gst_sample_unref (s);
  }

  /* nothing to do: the mux must sleep, not spin on an old deadline */
  cpu = cpu_seconds ();
  g_usleep (G_USEC_PER_SEC);
  g_assert_cmpfloat (cpu_seconds () - cpu, <, 0.3);

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (src);
  gst_object_unref (sink);
  gst_object_unref (pipe);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/mux/batch8", test_batch8);
  g_test_add_func ("/mux/auto-batch-size", test_auto_batch_size);
  g_test_add_func ("/mux/scale-and-passthrough", test_scale_and_passthrough);
  g_test_add_func ("/mux/enable-padding", test_enable_padding);
  g_test_add_func ("/mux/per-stream-eos", test_per_stream_eos);
  g_test_add_func ("/mux/round-robin", test_round_robin);
  g_test_add_func ("/mux/live-timeout", test_live_timeout);
  g_test_add_func ("/mux/sync-inputs-mixed-rates",
      test_sync_inputs_mixed_rates);
  g_test_add_func ("/mux/live-idle", test_live_idle);

  return g_test_run ();
}
