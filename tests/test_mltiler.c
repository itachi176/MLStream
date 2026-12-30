/*
 * Integration tests for mltiler.
 * Each source is a solid colour (videotestsrc ! mlupload), so the colour at
 * the centre of every tile identifies which source landed there.
 */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlpixelbuffermemory.h>

#define OUT_W 800
#define OUT_H 400
#define SRC_W 320
#define SRC_H 240

typedef struct {
  guint8 r, g, b;
} RGB;

static const RGB palette[8] = {
  {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0},
  {0, 255, 255}, {255, 0, 255}, {255, 255, 255}, {128, 128, 128},
};

static const RGB black = { 0, 0, 0 };

/* Last tiled frame of a run. */
typedef struct {
  CVPixelBufferRef pb;          /* +1 */
  MLBatchMeta *meta_copy_src;   /* unused; meta is checked via sample */
  GstSample *sample;            /* +1, last sample */
  guint frames;
} Result;

static void
result_clear (Result *r)
{
  if (r->sample)
    gst_sample_unref (r->sample);
  memset (r, 0, sizeof (*r));
}

static RGB
pixel_at (GstSample *s, guint x, guint y)
{
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (gst_sample_get_buffer
      (s), 0);
  RGB c;

  g_assert_cmpuint (CVPixelBufferGetPixelFormatType (pb), ==,
      kCVPixelFormatType_32BGRA);
  CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  const guint8 *p = (const guint8 *) CVPixelBufferGetBaseAddress (pb) +
      y * CVPixelBufferGetBytesPerRow (pb) + x * 4;
  c.b = p[0];
  c.g = p[1];
  c.r = p[2];
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  return c;
}

static void
assert_color (GstSample *s, guint x, guint y, RGB want, const gchar *what)
{
  RGB got = pixel_at (s, x, y);
  const gint tol = 40;

  if (ABS ((gint) got.r - want.r) > tol || ABS ((gint) got.g - want.g) > tol ||
      ABS ((gint) got.b - want.b) > tol)
    g_error ("%s at (%u,%u): got (%u,%u,%u) want (%u,%u,%u)", what, x, y,
        got.r, got.g, got.b, want.r, want.g, want.b);
}

/* Centre of tile idx in a rows x cols grid over OUT_W x OUT_H. */
static void
tile_center (guint idx, guint rows, guint cols, guint *x, guint *y)
{
  guint c = idx % cols, r = idx / cols;
  guint x0 = c * OUT_W / cols, x1 = (c + 1) * OUT_W / cols;
  guint y0 = r * OUT_H / rows, y1 = (r + 1) * OUT_H / rows;
  *x = (x0 + x1) / 2;
  *y = (y0 + y1) / 2;
}

/* Adds one 20x20 object at the centre of every frame (class = source). */
static GstPadProbeReturn
add_center_object (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));

  (void) pad;
  (void) data;
  for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
    MLObjectMeta *o = ml_batch_meta_acquire_object (b);
    o->class_id = (gint) f->source_id;
    o->rect = (MLRect) { f->pipeline_width / 2.0f - 10,
      f->pipeline_height / 2.0f - 10, 20, 20 };
    o->detector_rect = o->rect;
    ml_frame_meta_add_object (f, o);
  }
  return GST_PAD_PROBE_OK;
}

typedef void (*SampleFunc) (GstSample *s, guint index);

/* frames: per source, at fps[i] (NULL: all 30). Runs to EOS, shows every
 * sample to `each` (or NULL) and keeps the last one. */
static void
run_full (guint n_src, const guint *frames, const guint *fps,
    const gchar *mux_props, const gchar *mux_extra, const gchar *tiler_props,
    gboolean add_objects, SampleFunc each, Result *res)
{
  GString *d = g_string_new (NULL);
  GError *err = NULL;
  GstElement *pipe, *sink;

  memset (res, 0, sizeof (*res));
  g_string_append_printf (d, "mlstreammux name=m width=%u height=%u %s ! %s "
      "mltiler name=t width=%u height=%u %s ! appsink name=sink sync=false ",
      SRC_W, SRC_H, mux_props, mux_extra ? mux_extra : "", OUT_W, OUT_H,
      tiler_props);
  for (guint i = 0; i < n_src; i++) {
    const RGB *c = &palette[i];
    g_string_append_printf (d, " videotestsrc num-buffers=%u "
        "pattern=solid-color foreground-color=0xff%02x%02x%02x ! "
        "video/x-raw,format=NV12,width=%u,height=%u,framerate=%u/1 ! "
        "mlupload ! m.sink_%u", frames[i], c->r, c->g, c->b, SRC_W, SRC_H,
        fps ? fps[i] : 30, i);
  }

  pipe = gst_parse_launch (d->str, &err);
  g_assert_no_error (err);

  if (add_objects) {
    GstElement *t = gst_bin_get_by_name (GST_BIN (pipe), "t");
    GstPad *pad = gst_element_get_static_pad (t, "sink");
    gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, add_center_object,
        NULL, NULL);
    gst_object_unref (pad);
    gst_object_unref (t);
  }

  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  for (;;) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
        10 * GST_SECOND);
    if (!s)
      break;
    CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (gst_sample_get_buffer
        (s), 0);
    g_assert_nonnull (pb);
    g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, OUT_W);
    g_assert_cmpuint (CVPixelBufferGetHeight (pb), ==, OUT_H);
    if (each)
      each (s, res->frames);
    if (res->sample)
      gst_sample_unref (res->sample);
    res->sample = s;
    res->frames++;
  }
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  g_assert_nonnull (res->sample);

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_string_free (d, TRUE);
}

static void
run (guint n_src, const guint *frames, const gchar *mux_extra,
    const gchar *tiler_props, gboolean add_objects, Result *res)
{
  run_full (n_src, frames, NULL, "", mux_extra, tiler_props, add_objects,
      NULL, res);
}

static const guint five[8] = { 5, 5, 5, 5, 5, 5, 5, 5 };

/* ---- explicit 2x4 grid: every source in its own tile -------------------- */

static void
test_grid_2x4 (void)
{
  Result r;

  run (8, five, NULL, "rows=2 columns=4", FALSE, &r);
  g_assert_cmpuint (r.frames, ==, 5);
  for (guint i = 0; i < 8; i++) {
    guint x, y;
    tile_center (i, 2, 4, &x, &y);
    assert_color (r.sample, x, y, palette[i], "tile");
  }
  result_clear (&r);
}

/* ---- automatic layout ---------------------------------------------------- */

static void
check_auto (guint n, guint rows, guint cols)
{
  Result r;

  run (n, five, NULL, "", FALSE, &r);
  for (guint i = 0; i < rows * cols; i++) {
    guint x, y;
    tile_center (i, rows, cols, &x, &y);
    assert_color (r.sample, x, y, i < n ? palette[i] : black, "auto tile");
  }
  result_clear (&r);
}

static void
test_auto_layout (void)
{
  check_auto (1, 1, 1);
  check_auto (2, 1, 2);
  check_auto (4, 2, 2);
  check_auto (8, 3, 3);         /* 9th tile stays black */
}

/* ---- a finished stream leaves a black tile, others keep their place ----- */

static void
test_eos_black_tile (void)
{
  const guint frames[3] = { 3, 30, 30 };
  Result r;
  guint x, y;

  run (3, frames, NULL, "rows=1 columns=3", FALSE, &r);
  g_assert_cmpuint (r.frames, ==, 30);
  tile_center (0, 1, 3, &x, &y);
  assert_color (r.sample, x, y, black, "ended source");
  tile_center (1, 1, 3, &x, &y);
  assert_color (r.sample, x, y, palette[1], "live source 1");
  tile_center (2, 1, 3, &x, &y);
  assert_color (r.sample, x, y, palette[2], "live source 2");
  result_clear (&r);
}

/* ---- a source missing from a batch keeps its last frame ------------------ */

/* Every tile shows its source, with the object add_center_object() put on
 * its last frame still in place. */
static void
assert_all_tiles (GstSample *s, guint rows, guint cols)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
  guint seen = 0;

  g_assert_cmpuint (ml_batch_meta_get_num_frames (b), ==, rows * cols);
  for (guint i = 0; i < rows * cols; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
    MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
    guint x, y;

    seen |= 1u << f->source_id;
    tile_center (f->source_id, rows, cols, &x, &y);
    assert_color (s, x, y, palette[f->source_id], "tile");
    g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 1);
    g_assert_cmpint (o->class_id, ==, (gint) f->source_id);
    g_assert_cmpfloat_with_epsilon (o->rect.left + o->rect.width / 2, x, 1.0f);
    g_assert_cmpfloat_with_epsilon (o->rect.top + o->rect.height / 2, y, 1.0f);
  }
  g_assert_cmpuint (seen, ==, (1u << (rows * cols)) - 1);
}

/* 30 and 10 fps: source 1 is in every third batch. */
static void
check_mixed_rates (GstSample *s, guint index)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));

  assert_all_tiles (s, 1, 2);
  /* a frame drawn again keeps its number */
  for (guint i = 0; i < 2; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
    g_assert_cmpint (f->frame_num, ==, f->source_id ? index / 3 : index);
  }
}

static void
test_mixed_rates (void)
{
  const guint frames[2] = { 30, 10 }, fps[2] = { 30, 10 };
  Result r;

  run_full (2, frames, fps, "", NULL, "rows=1 columns=2", TRUE,
      check_mixed_rates, &r);
  g_assert_cmpuint (r.frames, ==, 30);
  result_clear (&r);
}

/* 4 sources, 2 frames per batch: each source is in every other batch. */
static void
check_round_robin (GstSample *s, guint index)
{
  if (index > 0)
    assert_all_tiles (s, 2, 2);
}

static void
test_small_batches (void)
{
  Result r;

  run_full (4, five, NULL, "batch-size=2", NULL, "rows=2 columns=2", TRUE,
      check_round_robin, &r);
  g_assert_cmpuint (r.frames, ==, 10);
  result_clear (&r);
}

/* ---- show-source: one source full frame, only its meta kept ------------- */

static void
test_show_source (void)
{
  Result r;

  run (3, five, NULL, "show-source=1", TRUE, &r);
  assert_color (r.sample, OUT_W / 2, OUT_H / 2, palette[1], "centre");
  assert_color (r.sample, 5, 5, palette[1], "top-left");
  assert_color (r.sample, OUT_W - 5, OUT_H - 5, palette[1], "bottom-right");

  MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (r.sample));
  g_assert_cmpuint (ml_batch_meta_get_num_frames (b), ==, 1);
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
  g_assert_cmpuint (f->source_id, ==, 1);
  MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
  /* object at the centre of source 1 -> centre of the output */
  g_assert_cmpfloat_with_epsilon (o->rect.left + o->rect.width / 2,
      OUT_W / 2.0f, 0.5f);
  g_assert_cmpfloat_with_epsilon (o->rect.top + o->rect.height / 2,
      OUT_H / 2.0f, 0.5f);
  result_clear (&r);
}

/* ---- object rects follow their tile -------------------------------------- */

static void
test_meta_mapping (void)
{
  Result r;

  run (8, five, NULL, "rows=2 columns=4", TRUE, &r);
  MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (r.sample));
  g_assert_cmpuint (ml_batch_meta_get_num_frames (b), ==, 8);

  for (guint i = 0; i < 8; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
    MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
    guint x, y;

    g_assert_cmpuint (f->batch_id, ==, 0);      /* single output surface */
    /* surface_rect = the tile: 2x4 over 800x400 -> 200x200 tiles */
    g_assert_cmpfloat (f->surface_rect.left, ==, (f->source_id % 4) * 200.0f);
    g_assert_cmpfloat (f->surface_rect.top, ==, (f->source_id / 4) * 200.0f);
    g_assert_cmpfloat (f->surface_rect.width, ==, 200.0f);
    g_assert_cmpfloat (f->surface_rect.height, ==, 200.0f);
    g_assert_cmpuint (f->pipeline_width, ==, OUT_W);
    g_assert_cmpuint (f->pipeline_height, ==, OUT_H);
    g_assert_cmpint (o->class_id, ==, (gint) f->source_id);

    tile_center (f->source_id, 2, 4, &x, &y);
    g_assert_cmpfloat_with_epsilon (o->rect.left + o->rect.width / 2, x, 1.0f);
    g_assert_cmpfloat_with_epsilon (o->rect.top + o->rect.height / 2, y, 1.0f);
    /* 320x240 -> 200x200 tile: 20x20 box scales to 12.5 x 16.67 */
    g_assert_cmpfloat_with_epsilon (o->rect.width, 20.0f * 200 / SRC_W, 0.01f);
    g_assert_cmpfloat_with_epsilon (o->rect.height, 20.0f * 200 / SRC_H,
        0.01f);
    /* and the pixel under the box centre is that source's colour */
    assert_color (r.sample, (guint) (o->rect.left + o->rect.width / 2),
        (guint) (o->rect.top + o->rect.height / 2), palette[f->source_id],
        "under object");
  }
  result_clear (&r);
}

/* ---- BGRA batches (mux converts) ----------------------------------------- */

static void
test_bgra_input (void)
{
  Result r;

  run (4, five, "video/x-raw(memory:MLPixelBuffer),format=BGRA !",
      "rows=2 columns=2", FALSE, &r);
  for (guint i = 0; i < 4; i++) {
    guint x, y;
    tile_center (i, 2, 2, &x, &y);
    assert_color (r.sample, x, y, palette[i], "bgra tile");
  }
  result_clear (&r);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/tiler/grid-2x4", test_grid_2x4);
  g_test_add_func ("/tiler/auto-layout", test_auto_layout);
  g_test_add_func ("/tiler/eos-black-tile", test_eos_black_tile);
  g_test_add_func ("/tiler/mixed-rates", test_mixed_rates);
  g_test_add_func ("/tiler/small-batches", test_small_batches);
  g_test_add_func ("/tiler/show-source", test_show_source);
  g_test_add_func ("/tiler/meta-mapping", test_meta_mapping);
  g_test_add_func ("/tiler/bgra-input", test_bgra_input);

  return g_test_run ();
}
