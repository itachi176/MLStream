/*
 * Unit test for mltextrows.c on drawn plates: two lines of dark bars on a
 * white plate with an edge, seen through a box that is a bit off.
 */
#include "mltextrows.h"

#include <string.h>

#define W 320
#define H 240

/* BGRA: grey, with other blue and red so that only green counts */
static void
fill (CVPixelBufferRef pb, guint x, guint y, guint w, guint h, guint8 grey)
{
  gboolean planar = CVPixelBufferIsPlanar (pb);

  if (!planar && CVPixelBufferGetPixelFormatType (pb) !=
      kCVPixelFormatType_32BGRA)
    return;

  CVPixelBufferLockBaseAddress (pb, 0);
  for (guint k = y; k < y + h; k++) {
    guint8 *line = planar ? (guint8 *) CVPixelBufferGetBaseAddressOfPlane (pb,
        0) + k * CVPixelBufferGetBytesPerRowOfPlane (pb, 0) :
        (guint8 *) CVPixelBufferGetBaseAddress (pb) + k *
        CVPixelBufferGetBytesPerRow (pb);

    if (planar)
      memset (line + x, grey, w);
    else
      for (guint i = x; i < x + w; i++)
        memcpy (line + 4 * i, (guint8[]) { 90, grey, 90, 255 }, 4);
  }
  CVPixelBufferUnlockBaseAddress (pb, 0);
}

static CVPixelBufferRef
image_new (OSType format, guint8 grey)
{
  CVPixelBufferRef pb = NULL;

  g_assert_cmpint (CVPixelBufferCreate (NULL, W, H, format, NULL, &pb), ==,
      kCVReturnSuccess);
  fill (pb, 0, 0, W, H, grey);
  return pb;
}

/* n characters of 3 pixels with 3 between them, 10 high */
static void
write_bars (CVPixelBufferRef pb, guint x, guint y, guint n, guint8 ink)
{
  for (guint i = 0; i < n; i++)
    fill (pb, x + 6 * i, y, 3, 10, ink);
}

/* At (100, 100), 60 x 30: 3 characters at y 104, 6 at y 117. */
static CVPixelBufferRef
plate_new (OSType format, guint8 paper, guint8 ink)
{
  CVPixelBufferRef pb = image_new (format, 60);

  fill (pb, 100, 100, 60, 30, ink);     /* the edge */
  fill (pb, 101, 101, 58, 28, paper);
  write_bars (pb, 121, 104, 3, ink);
  write_bars (pb, 112, 117, 6, ink);
  return pb;
}

static void
check_rows (const MLRect rows[2])
{
  /* the gap is y 114 to 117 */
  g_assert_cmpfloat (rows[1].top, >=, 114);
  g_assert_cmpfloat (rows[1].top, <=, 117);
  g_assert_cmpfloat_with_epsilon (rows[0].top + rows[0].height, rows[1].top,
      0.01f);
  /* all of the text, and not much more */
  g_assert_cmpfloat (rows[0].left, <=, 121);
  g_assert_cmpfloat (rows[0].left, >=, 121 - 5);
  g_assert_cmpfloat (rows[0].left + rows[0].width, >=, 136);
  g_assert_cmpfloat (rows[0].left + rows[0].width, <=, 136 + 5);
  g_assert_cmpfloat (rows[1].left, <=, 112);
  g_assert_cmpfloat (rows[1].left, >=, 112 - 5);
  g_assert_cmpfloat (rows[1].left + rows[1].width, >=, 145);
  g_assert_cmpfloat (rows[1].left + rows[1].width, <=, 145 + 5);
}

static void
test_plate (void)
{
  static const guint8 colors[][2] = { {220, 40}, {40, 220}, {150, 90} };

  for (guint c = 0; c < 2 * G_N_ELEMENTS (colors); c++) {
    CVPixelBufferRef pb = plate_new (c % 2 ? kCVPixelFormatType_32BGRA :
        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, colors[c / 2][0],
        colors[c / 2][1]);

    /* exact, and up to 3 pixels too low, too high, too large */
    for (gint off = -3; off <= 3; off++) {
      MLRect roi = { 100, 100 + off, 60, 30 }, rows[2];

      ml_text_rows_find (pb, &roi, rows);
      check_rows (rows);
      g_assert_cmpfloat_with_epsilon (rows[0].top, roi.top, 0.01f);
      g_assert_cmpfloat_with_epsilon (rows[1].top + rows[1].height, roi.top +
          roi.height, 0.01f);
    }
    CVPixelBufferRelease (pb);
  }
}

static void
check_halves (CVPixelBufferRef pb, MLRect roi)
{
  MLRect rows[2];

  ml_text_rows_find (pb, &roi, rows);
  for (guint i = 0; i < 2; i++) {
    g_assert_cmpfloat_with_epsilon (rows[i].left, roi.left, 0.01f);
    g_assert_cmpfloat_with_epsilon (rows[i].width, roi.width, 0.01f);
    g_assert_cmpfloat_with_epsilon (rows[i].height, roi.height / 2, 0.01f);
  }
  g_assert_cmpfloat_with_epsilon (rows[1].top, roi.top + roi.height / 2,
      0.01f);
}

/* Nothing to see, no place to look, another format: two halves. */
static void
test_halves (void)
{
  CVPixelBufferRef flat = image_new
      (kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 100);
  CVPixelBufferRef bgra = image_new (kCVPixelFormatType_32BGRA, 100);
  CVPixelBufferRef other = image_new (kCVPixelFormatType_422YpCbCr8, 0);
  static const MLRect rois[] = {
    {100, 100, 60, 30}, {0, 0, W, H}, {W - 40, H - 20, 40, 20},
    {10, 10, 1, 2}, {10, 10, 3, 3}, {W - 2, H - 2, 2, 2}, {10, 10, 60, 2}
  };

  for (guint i = 0; i < G_N_ELEMENTS (rois); i++) {
    check_halves (flat, rois[i]);
    check_halves (bgra, rois[i]);
    check_halves (other, rois[i]);
  }
  CVPixelBufferRelease (flat);
  CVPixelBufferRelease (bgra);
  CVPixelBufferRelease (other);
}

/* Noise everywhere: whatever it finds lies in the box. */
static void
test_noise (void)
{
  CVPixelBufferRef pb = image_new
      (kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 0);
  GRand *r = g_rand_new_with_seed (5);

  for (guint y = 0; y < H; y++)
    for (guint x = 0; x < W; x++)
      fill (pb, x, y, 1, 1, (guint8) g_rand_int_range (r, 0, 256));
  for (guint i = 0; i < 5000; i++) {
    gfloat x = (gfloat) g_rand_double_range (r, 0, W - 1);
    gfloat y = (gfloat) g_rand_double_range (r, 0, H - 2);
    MLRect roi = { x, y, (gfloat) g_rand_double_range (r, 1, W - x),
      (gfloat) g_rand_double_range (r, 2, H - y) }, rows[2];

    ml_text_rows_find (pb, &roi, rows);
    for (guint k = 0; k < 2; k++) {
      g_assert_cmpfloat (rows[k].left, >=, roi.left);
      g_assert_cmpfloat (rows[k].top, >=, roi.top);
      g_assert_cmpfloat (rows[k].width, >, 0);
      g_assert_cmpfloat (rows[k].height, >, 0);
      g_assert_cmpfloat (rows[k].left + rows[k].width, <=, roi.left +
          roi.width + 0.01f);
      g_assert_cmpfloat (rows[k].top + rows[k].height, <=, roi.top +
          roi.height + 0.01f);
    }
  }
  g_rand_free (r);
  CVPixelBufferRelease (pb);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/text-rows/plate", test_plate);
  g_test_add_func ("/text-rows/halves", test_halves);
  g_test_add_func ("/text-rows/noise", test_noise);
  return g_test_run ();
}
