/*
 * mlupload — copies system-memory video into MLPixelBufferMemory
 * (IOSurface-backed CVPixelBuffers from a pool). The inverse of mldownload.
 *
 *   videotestsrc ! video/x-raw,format=NV12 ! mlupload ! mlstreammux ...
 *   avfvideosrc ! videoconvert ! video/x-raw,format=NV12 ! mlupload ! ...
 *
 * Costs one CPU copy per frame; decoded streams should use mldec instead.
 */
#include "gstmlupload.h"

#include <mlstream/mlpixelbuffermemory.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_upload_debug);
#define GST_CAT_DEFAULT gst_ml_upload_debug

struct _GstMLUpload {
  GstBaseTransform parent;
  GstVideoInfo in_info;
  MLPixelBufferPool *pool;
};

#define FORMATS "{ NV12, BGRA }"

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE (FORMATS)));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, FORMATS)));

G_DEFINE_TYPE (GstMLUpload, gst_ml_upload, GST_TYPE_BASE_TRANSFORM);

static GstCaps *
gst_ml_upload_transform_caps (GstBaseTransform *trans,
    GstPadDirection direction, GstCaps *caps, GstCaps *filter)
{
  GstCaps *out = gst_caps_copy (caps);
  const gchar *feature = direction == GST_PAD_SINK ?
      ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER :
      GST_CAPS_FEATURE_MEMORY_SYSTEM_MEMORY;

  (void) trans;
  for (guint i = 0; i < gst_caps_get_size (out); i++)
    gst_caps_set_features (out, i, gst_caps_features_new (feature, NULL));

  if (filter) {
    GstCaps *tmp = gst_caps_intersect_full (filter, out,
        GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (out);
    out = tmp;
  }
  return out;
}

static gboolean
gst_ml_upload_set_caps (GstBaseTransform *trans, GstCaps *incaps,
    GstCaps *outcaps)
{
  GstMLUpload *self = GST_ML_UPLOAD (trans);

  (void) outcaps;
  if (!gst_video_info_from_caps (&self->in_info, incaps))
    return FALSE;

  g_clear_pointer (&self->pool, ml_pixel_buffer_pool_unref);
  self->pool = ml_pixel_buffer_pool_new (GST_VIDEO_INFO_WIDTH (&self->in_info),
      GST_VIDEO_INFO_HEIGHT (&self->in_info),
      GST_VIDEO_INFO_FORMAT (&self->in_info), 4);
  return self->pool != NULL;
}

static GstFlowReturn
gst_ml_upload_prepare_output_buffer (GstBaseTransform *trans,
    GstBuffer *inbuf, GstBuffer **outbuf)
{
  GstMLUpload *self = GST_ML_UPLOAD (trans);
  GstMemory *mem;

  if (!self->pool)
    return GST_FLOW_NOT_NEGOTIATED;
  mem = ml_pixel_buffer_pool_acquire (self->pool);
  if (!mem)
    return GST_FLOW_ERROR;

  /* Tell consumers (tiler, Core ML preprocessing) how to read YCbCr. */
  if (GST_VIDEO_INFO_IS_YUV (&self->in_info)) {
    CFStringRef matrix = NULL;
    switch (GST_VIDEO_INFO_COLORIMETRY (&self->in_info).matrix) {
      case GST_VIDEO_COLOR_MATRIX_BT601:
        matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
        break;
      case GST_VIDEO_COLOR_MATRIX_BT709:
        matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
        break;
      case GST_VIDEO_COLOR_MATRIX_BT2020:
        matrix = kCVImageBufferYCbCrMatrix_ITU_R_2020;
        break;
      default:
        break;
    }
    if (matrix)
      CVBufferSetAttachment (ml_pixel_buffer_memory_get_pixel_buffer (mem),
          kCVImageBufferYCbCrMatrixKey, matrix,
          kCVAttachmentMode_ShouldPropagate);
  }

  *outbuf = gst_buffer_new ();
  gst_buffer_append_memory (*outbuf, mem);
  /* Timestamps and flags only: a GstVideoMeta from upstream would describe
   * the wrong strides. */
  gst_buffer_copy_into (*outbuf, inbuf,
      GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  return GST_FLOW_OK;
}

static GstFlowReturn
gst_ml_upload_transform (GstBaseTransform *trans, GstBuffer *inbuf,
    GstBuffer *outbuf)
{
  GstMLUpload *self = GST_ML_UPLOAD (trans);
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (outbuf, 0);
  GstVideoFrame vf;
  gboolean planar;

  if (!gst_video_frame_map (&vf, &self->in_info, inbuf, GST_MAP_READ))
    return GST_FLOW_ERROR;
  if (CVPixelBufferLockBaseAddress (pb, 0) != kCVReturnSuccess) {
    gst_video_frame_unmap (&vf);
    return GST_FLOW_ERROR;
  }

  planar = CVPixelBufferIsPlanar (pb);
  for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES (&vf); p++) {
    guint8 *dst = planar ? CVPixelBufferGetBaseAddressOfPlane (pb, p)
        : CVPixelBufferGetBaseAddress (pb);
    size_t dstride = planar ? CVPixelBufferGetBytesPerRowOfPlane (pb, p)
        : CVPixelBufferGetBytesPerRow (pb);
    size_t drows = planar ? CVPixelBufferGetHeightOfPlane (pb, p)
        : CVPixelBufferGetHeight (pb);
    const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA (&vf, p);
    size_t sstride = GST_VIDEO_FRAME_PLANE_STRIDE (&vf, p);
    /* For NV12/BGRA, plane p starts with component p. */
    size_t rows = MIN (drows, (size_t) GST_VIDEO_FRAME_COMP_HEIGHT (&vf, p));
    size_t n = MIN (sstride, dstride);

    if (!dst)
      break;
    for (size_t r = 0; r < rows; r++)
      memcpy (dst + r * dstride, src + r * sstride, n);
  }

  CVPixelBufferUnlockBaseAddress (pb, 0);
  gst_video_frame_unmap (&vf);
  return GST_FLOW_OK;
}

static gboolean
gst_ml_upload_stop (GstBaseTransform *trans)
{
  GstMLUpload *self = GST_ML_UPLOAD (trans);
  g_clear_pointer (&self->pool, ml_pixel_buffer_pool_unref);
  return TRUE;
}

static void
gst_ml_upload_class_init (GstMLUploadClass *klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);

  GST_DEBUG_CATEGORY_INIT (gst_ml_upload_debug, "mlupload", 0,
      "MLStream pixel buffer upload");

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream upload", "Filter/Converter/Video",
      "Copies system-memory video into MLPixelBuffer memory", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_caps = GST_DEBUG_FUNCPTR (gst_ml_upload_transform_caps);
  trans_class->set_caps = GST_DEBUG_FUNCPTR (gst_ml_upload_set_caps);
  trans_class->prepare_output_buffer =
      GST_DEBUG_FUNCPTR (gst_ml_upload_prepare_output_buffer);
  trans_class->transform = GST_DEBUG_FUNCPTR (gst_ml_upload_transform);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_upload_stop);
}

static void
gst_ml_upload_init (GstMLUpload *self)
{
  gst_video_info_init (&self->in_info);
}
