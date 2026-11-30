#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlpixelbuffermemory.h>

static void
test_format_mapping (void)
{
  const GstVideoFormat fmts[] = {
    GST_VIDEO_FORMAT_NV12, GST_VIDEO_FORMAT_BGRA, GST_VIDEO_FORMAT_RGBA,
    GST_VIDEO_FORMAT_ARGB, GST_VIDEO_FORMAT_I420, GST_VIDEO_FORMAT_UYVY,
    GST_VIDEO_FORMAT_P010_10LE,
  };

  for (gsize i = 0; i < G_N_ELEMENTS (fmts); i++) {
    OSType cv = ml_video_format_to_cv (fmts[i]);
    g_assert_cmpuint (cv, !=, 0);
    g_assert_cmpint (ml_video_format_from_cv (cv), ==, fmts[i]);
  }
  g_assert_cmpint (ml_video_format_from_cv
      (kCVPixelFormatType_420YpCbCr8BiPlanarFullRange), ==,
      GST_VIDEO_FORMAT_NV12);
  g_assert_cmpuint (ml_video_format_to_cv (GST_VIDEO_FORMAT_v210), ==, 0);
}

static void
test_new_bgra_map (void)
{
  GstMemory *mem = ml_pixel_buffer_memory_new (64, 48, GST_VIDEO_FORMAT_BGRA);
  CVPixelBufferRef pb;
  GstMapInfo map;
  size_t stride;

  g_assert_nonnull (mem);
  g_assert_true (ml_is_pixel_buffer_memory (mem));
  pb = ml_pixel_buffer_memory_get_pixel_buffer (mem);
  g_assert_nonnull (pb);
  g_assert_nonnull (CVPixelBufferGetIOSurface (pb));   /* zero-copy capable */
  g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, 64);
  g_assert_cmpuint (CVPixelBufferGetHeight (pb), ==, 48);
  stride = CVPixelBufferGetBytesPerRow (pb);

  /* Write through GstMemory... */
  g_assert_true (gst_memory_map (mem, &map, GST_MAP_WRITE));
  g_assert_cmpuint (map.size, >=, stride * 48);
  for (guint y = 0; y < 48; y++)
    for (guint x = 0; x < 64; x++)
      map.data[y * stride + x * 4] = (guint8) (x + y);
  gst_memory_unmap (mem, &map);

  /* ...read back through CoreVideo. */
  CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  const guint8 *base = CVPixelBufferGetBaseAddress (pb);
  g_assert_cmpuint (base[10 * stride + 7 * 4], ==, 17);
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);

  gst_memory_unref (mem);
}

static void
test_wrap_retain (void)
{
  CVPixelBufferRef pb = NULL;
  CFDictionaryRef attrs =
      ml_pixel_buffer_attributes_create (32, 32, GST_VIDEO_FORMAT_BGRA);
  CFIndex before;
  GstMemory *mem;

  g_assert_cmpint (CVPixelBufferCreate (NULL, 32, 32,
          kCVPixelFormatType_32BGRA, attrs, &pb), ==, kCVReturnSuccess);
  CFRelease (attrs);

  before = CFGetRetainCount (pb);
  mem = ml_pixel_buffer_memory_wrap (pb);
  g_assert_cmpint (CFGetRetainCount (pb), ==, before + 1);
  g_assert_true (ml_pixel_buffer_memory_get_pixel_buffer (mem) == pb);
  gst_memory_unref (mem);
  g_assert_cmpint (CFGetRetainCount (pb), ==, before);

  CVPixelBufferRelease (pb);
}

static void
test_nv12_planar (void)
{
  GstMemory *mem = ml_pixel_buffer_memory_new (128, 72, GST_VIDEO_FORMAT_NV12);
  CVPixelBufferRef pb = ml_pixel_buffer_memory_get_pixel_buffer (mem);
  GstMapInfo map;

  g_assert_true (CVPixelBufferIsPlanar (pb));
  g_assert_cmpuint (CVPixelBufferGetPlaneCount (pb), ==, 2);

  /* CPU map via GstMemory is refused for planar formats (logs an error). */
  g_assert_false (gst_memory_map (mem, &map, GST_MAP_READ));

  /* Plane access via CoreVideo works. */
  g_assert_cmpint (CVPixelBufferLockBaseAddress (pb, 0), ==, kCVReturnSuccess);
  guint8 *y = CVPixelBufferGetBaseAddressOfPlane (pb, 0);
  guint8 *uv = CVPixelBufferGetBaseAddressOfPlane (pb, 1);
  g_assert_nonnull (y);
  g_assert_nonnull (uv);
  y[0] = 200;
  uv[0] = 50;
  CVPixelBufferUnlockBaseAddress (pb, 0);

  /* Deep copy carries both planes. */
  GstMemory *copy = gst_memory_copy (mem, 0, -1);
  CVPixelBufferRef cpb = ml_pixel_buffer_memory_get_pixel_buffer (copy);
  g_assert_true (cpb != pb);
  CVPixelBufferLockBaseAddress (cpb, kCVPixelBufferLock_ReadOnly);
  g_assert_cmpuint (((guint8 *) CVPixelBufferGetBaseAddressOfPlane (cpb,
              0))[0], ==, 200);
  g_assert_cmpuint (((guint8 *) CVPixelBufferGetBaseAddressOfPlane (cpb,
              1))[0], ==, 50);
  CVPixelBufferUnlockBaseAddress (cpb, kCVPixelBufferLock_ReadOnly);

  gst_memory_unref (copy);
  gst_memory_unref (mem);
}

static void
test_buffer_copy_semantics (void)
{
  GstBuffer *buf = gst_buffer_new ();
  GstBuffer *shallow, *deep;

  gst_buffer_append_memory (buf,
      ml_pixel_buffer_memory_new (64, 64, GST_VIDEO_FORMAT_BGRA));

  shallow = gst_buffer_copy (buf);
  deep = gst_buffer_copy_deep (buf);

  g_assert_true (ml_buffer_peek_pixel_buffer (shallow, 0) ==
      ml_buffer_peek_pixel_buffer (buf, 0));
  g_assert_nonnull (ml_buffer_peek_pixel_buffer (deep, 0));
  g_assert_true (ml_buffer_peek_pixel_buffer (deep, 0) !=
      ml_buffer_peek_pixel_buffer (buf, 0));

  /* Share = new GstMemory over the same CVPixelBuffer. */
  GstMemory *shared = gst_memory_share (gst_buffer_peek_memory (buf, 0), 0, -1);
  g_assert_true (ml_pixel_buffer_memory_get_pixel_buffer (shared) ==
      ml_buffer_peek_pixel_buffer (buf, 0));
  gst_memory_unref (shared);

  gst_buffer_unref (deep);
  gst_buffer_unref (shallow);
  gst_buffer_unref (buf);
}

static void
test_pool (void)
{
  g_autoptr (MLPixelBufferPool) pool =
      ml_pixel_buffer_pool_new (1280, 720, GST_VIDEO_FORMAT_NV12, 4);
  GstMemory *mems[4];

  g_assert_nonnull (pool);
  g_assert_nonnull (ml_pixel_buffer_pool_get_cv_pool (pool));

  for (guint round = 0; round < 50; round++) {
    for (guint i = 0; i < 4; i++) {
      mems[i] = ml_pixel_buffer_pool_acquire (pool);
      g_assert_nonnull (mems[i]);
      CVPixelBufferRef pb = ml_pixel_buffer_memory_get_pixel_buffer (mems[i]);
      g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, 1280);
      g_assert_cmpuint (CVPixelBufferGetPixelFormatType (pb), ==,
          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
      g_assert_nonnull (CVPixelBufferGetIOSurface (pb));
    }
    for (guint i = 0; i < 4; i++)
      gst_memory_unref (mems[i]);
  }

  /* Memory outliving the pool wrapper must stay valid. */
  GstMemory *survivor = ml_pixel_buffer_pool_acquire (pool);
  g_clear_pointer (&pool, ml_pixel_buffer_pool_unref);
  g_assert_nonnull (ml_pixel_buffer_memory_get_pixel_buffer (survivor));
  gst_memory_unref (survivor);
}

/* What mlstreammux will produce: N memories + one MLBatchMeta. */
static void
test_batch_buffer (void)
{
  const guint n = 8;
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *batch = ml_buffer_add_batch_meta (buf, n);
  CVPixelBufferRef pbs[8];

  for (guint i = 0; i < n; i++) {
    GstMemory *mem = ml_pixel_buffer_memory_new (640, 360,
        GST_VIDEO_FORMAT_NV12);
    pbs[i] = ml_pixel_buffer_memory_get_pixel_buffer (mem);
    gst_buffer_append_memory (buf, mem);

    MLFrameMeta *f = ml_batch_meta_acquire_frame (batch);
    f->source_id = i;
    g_assert_true (ml_batch_meta_add_frame (batch, f));
  }

  g_assert_cmpuint (gst_buffer_n_memory (buf), ==, n);   /* not merged */
  for (guint i = 0; i < n; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    g_assert_true (ml_buffer_peek_pixel_buffer (buf, f->batch_id) == pbs[i]);
  }
  g_assert_null (ml_buffer_peek_pixel_buffer (buf, n));

  /* Downstream copy keeps frames and meta aligned. */
  GstBuffer *copy = gst_buffer_copy (buf);
  MLBatchMeta *cb = ml_buffer_get_batch_meta (copy);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (cb), ==, n);
  for (guint i = 0; i < n; i++)
    g_assert_true (ml_buffer_peek_pixel_buffer (copy,
            ml_batch_meta_get_frame (cb, i)->batch_id) == pbs[i]);

  gst_buffer_unref (copy);
  gst_buffer_unref (buf);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/memory/format-mapping", test_format_mapping);
  g_test_add_func ("/memory/new-bgra-map", test_new_bgra_map);
  g_test_add_func ("/memory/wrap-retain", test_wrap_retain);
  g_test_add_func ("/memory/nv12-planar", test_nv12_planar);
  g_test_add_func ("/memory/buffer-copy-semantics", test_buffer_copy_semantics);
  g_test_add_func ("/memory/pool", test_pool);
  g_test_add_func ("/memory/batch-buffer", test_batch_buffer);

  return g_test_run ();
}
