/*
 * Unit tests for ml_reorder_depth() (mlreorder.c): how many frames mldec holds
 * back when there is no DTS (RTSP). None of these streams says it in its VUI
 * (bitstream_restriction), as is common with IP cameras.
 */
#include "mlreorder.h"

/* avcC, High profile, level 5.1, 1920x1088, 1 reference frame */
#define AVCC_HEAD 0x01, 0x64, 0x00, 0x33, 0xff, 0xe1, 0x00, 0x0a
#define AVCC_PPS 0x01, 0x00, 0x04, 0x68, 0xce, 0x3c, 0x80

static const guint8 poc_type_0[] = { AVCC_HEAD,
  0x67, 0x64, 0x00, 0x33, 0xac, 0xda, 0x01, 0xe0, 0x08, 0x99, AVCC_PPS
};

static const guint8 poc_type_2[] = { AVCC_HEAD,
  0x67, 0x64, 0x00, 0x33, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x32, AVCC_PPS
};

static gint
depth (const guint8 *data, gsize size)
{
  GstBuffer *b = gst_buffer_new_memdup (data, size);
  gint d = ml_reorder_depth (FALSE, b);

  gst_buffer_unref (b);
  return d;
}

static void
test_h264 (void)
{
  /* may have B-frames: all the decoder can hold at this size and level */
  g_assert_cmpint (depth (poc_type_0, sizeof (poc_type_0)), ==, 16);
  /* pic_order_cnt_type 2: output order is decoding order, nothing to hold.
   * (16 frames would be 0.6 s of delay, dropped as late by a display) */
  g_assert_cmpint (depth (poc_type_2, sizeof (poc_type_2)), ==, 0);
  /* no codec data to read */
  g_assert_cmpint (depth (poc_type_0, 4), ==, -1);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/reorder/h264", test_h264);
  return g_test_run ();
}
