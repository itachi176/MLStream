/*
 * Metal preprocessing (mlinfer scaler=metal): letterbox geometry, grey
 * padding, colour conversion for BGRA and NV12 sources.
 */
#include <gst/gst.h>
#include <mlstream/mlinfer.h>
#include <mlstream/mlpixelbuffermemory.h>

#include "mlpreprocess.h"

static void
fill_bgra (CVPixelBufferRef pb, guint8 r, guint8 g, guint8 b)
{
  CVPixelBufferLockBaseAddress (pb, 0);
  guint8 *base = CVPixelBufferGetBaseAddress (pb);
  size_t stride = CVPixelBufferGetBytesPerRow (pb);
  for (size_t y = 0; y < CVPixelBufferGetHeight (pb); y++)
    for (size_t x = 0; x < CVPixelBufferGetWidth (pb); x++) {
      guint8 *p = base + y * stride + x * 4;
      p[0] = b;
      p[1] = g;
      p[2] = r;
      p[3] = 255;
    }
  CVPixelBufferUnlockBaseAddress (pb, 0);
}

/* NV12 video range, BT.709: pure red = (Y 63, Cb 102, Cr 240). */
static void
fill_nv12_red (CVPixelBufferRef pb)
{
  CVPixelBufferLockBaseAddress (pb, 0);
  guint8 *y = CVPixelBufferGetBaseAddressOfPlane (pb, 0);
  guint8 *uv = CVPixelBufferGetBaseAddressOfPlane (pb, 1);
  size_t ys = CVPixelBufferGetBytesPerRowOfPlane (pb, 0);
  size_t uvs = CVPixelBufferGetBytesPerRowOfPlane (pb, 1);
  for (size_t r = 0; r < CVPixelBufferGetHeightOfPlane (pb, 0); r++)
    memset (y + r * ys, 63, CVPixelBufferGetWidthOfPlane (pb, 0));
  for (size_t r = 0; r < CVPixelBufferGetHeightOfPlane (pb, 1); r++)
    for (size_t c = 0; c < CVPixelBufferGetWidthOfPlane (pb, 1); c++) {
      uv[r * uvs + 2 * c] = 102;
      uv[r * uvs + 2 * c + 1] = 240;
    }
  CVPixelBufferUnlockBaseAddress (pb, 0);
}

static void
rgb_at (CVPixelBufferRef pb, guint x, guint y, guint8 rgb[3])
{
  CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  const guint8 *p = (const guint8 *) CVPixelBufferGetBaseAddress (pb) +
      y * CVPixelBufferGetBytesPerRow (pb) + x * 4;
  rgb[0] = p[2];
  rgb[1] = p[1];
  rgb[2] = p[0];
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
}

static void
assert_rgb (CVPixelBufferRef pb, guint x, guint y, gint r, gint g, gint b,
    gint tol)
{
  guint8 c[3];
  rgb_at (pb, x, y, c);
  if (ABS (c[0] - r) > tol || ABS (c[1] - g) > tol || ABS (c[2] - b) > tol)
    g_error ("(%u,%u): got (%u,%u,%u) want (%d,%d,%d)", x, y, c[0], c[1],
        c[2], r, g, b);
}

/* 200x100 source letterboxed into 64x64: scale 0.32, content 64x32,
 * pad_y = 16 -> rows 0..15 and 48..63 grey, 16..47 content. */
static void
check_letterbox (GstVideoFormat fmt)
{
  GError *err = NULL;
  MLPreprocessor *pre = ml_preprocessor_new (&err);
  GstMemory *src = ml_pixel_buffer_memory_new (200, 100, fmt);
  GstMemory *dst = ml_pixel_buffer_memory_new (64, 64, GST_VIDEO_FORMAT_BGRA);
  CVPixelBufferRef s = ml_pixel_buffer_memory_get_pixel_buffer (src);
  CVPixelBufferRef d = ml_pixel_buffer_memory_get_pixel_buffer (dst);
  MLRect roi = { 0, 0, 200, 100 };
  MLNetworkInfo net;

  g_assert_no_error (err);
  if (fmt == GST_VIDEO_FORMAT_NV12) {
    CVBufferSetAttachment (s, kCVImageBufferYCbCrMatrixKey,
        kCVImageBufferYCbCrMatrix_ITU_R_709_2,
        kCVAttachmentMode_ShouldPropagate);
    fill_nv12_red (s);
  } else {
    fill_bgra (s, 255, 0, 0);
  }

  ml_network_info_init (&net, 64, 64, &roi, TRUE);
  g_assert_cmpfloat_with_epsilon (net.pad_y, 16.0f, 1e-4);
  g_assert_true (ml_preprocessor_run (pre, s, d, &net, 114, &err));
  g_assert_no_error (err);

  assert_rgb (d, 32, 2, 114, 114, 114, 1);      /* top bar */
  assert_rgb (d, 32, 15, 114, 114, 114, 1);
  assert_rgb (d, 32, 61, 114, 114, 114, 1);     /* bottom bar */
  assert_rgb (d, 32, 16, 255, 0, 0, 8);         /* first content row */
  assert_rgb (d, 5, 32, 255, 0, 0, 8);
  assert_rgb (d, 60, 47, 255, 0, 0, 8);         /* last content row */

  /* stretch: no bars */
  ml_network_info_init (&net, 64, 64, &roi, FALSE);
  g_assert_true (ml_preprocessor_run (pre, s, d, &net, 114, &err));
  assert_rgb (d, 32, 2, 255, 0, 0, 8);
  assert_rgb (d, 32, 61, 255, 0, 0, 8);

  gst_memory_unref (src);
  gst_memory_unref (dst);
  ml_preprocessor_free (pre);
}

static void
test_letterbox_bgra (void)
{
  check_letterbox (GST_VIDEO_FORMAT_BGRA);
}

static void
test_letterbox_nv12 (void)
{
  check_letterbox (GST_VIDEO_FORMAT_NV12);
}

/* ROI: only the right half of a half-blue/half-green frame. */
static void
test_roi (void)
{
  GError *err = NULL;
  MLPreprocessor *pre = ml_preprocessor_new (&err);
  GstMemory *src = ml_pixel_buffer_memory_new (100, 50, GST_VIDEO_FORMAT_BGRA);
  GstMemory *dst = ml_pixel_buffer_memory_new (32, 32, GST_VIDEO_FORMAT_BGRA);
  CVPixelBufferRef s = ml_pixel_buffer_memory_get_pixel_buffer (src);
  CVPixelBufferRef d = ml_pixel_buffer_memory_get_pixel_buffer (dst);
  MLRect roi = { 50, 0, 50, 50 };
  MLNetworkInfo net;

  fill_bgra (s, 0, 0, 255);
  CVPixelBufferLockBaseAddress (s, 0);
  for (size_t y = 0; y < 50; y++)
    for (size_t x = 50; x < 100; x++) {
      guint8 *p = (guint8 *) CVPixelBufferGetBaseAddress (s) +
          y * CVPixelBufferGetBytesPerRow (s) + x * 4;
      p[0] = 0;
      p[1] = 255;
      p[2] = 0;
    }
  CVPixelBufferUnlockBaseAddress (s, 0);

  ml_network_info_init (&net, 32, 32, &roi, TRUE);
  g_assert_true (ml_preprocessor_run (pre, s, d, &net, 114, &err));
  assert_rgb (d, 2, 16, 0, 255, 0, 8);          /* green only */
  assert_rgb (d, 30, 16, 0, 255, 0, 8);

  gst_memory_unref (src);
  gst_memory_unref (dst);
  ml_preprocessor_free (pre);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/preprocess/letterbox-bgra", test_letterbox_bgra);
  g_test_add_func ("/preprocess/letterbox-nv12", test_letterbox_nv12);
  g_test_add_func ("/preprocess/roi", test_roi);
  return g_test_run ();
}
