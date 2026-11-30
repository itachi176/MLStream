/*
 * mldownload — debug helper: copies MLPixelBufferMemory into ordinary
 * system-memory video frames so standard elements (videoconvert,
 * osxvideosink, filesink...) can consume them.
 *
 *   ... ! mldec ! mldownload ! videoconvert ! osxvideosink
 *
 * Uses frame 0 of the input buffer. Not meant for the production path
 * (it copies every frame).
 */
#include "gstmldownload.h"

#include <mlstream/mlpixelbuffermemory.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_download_debug);
#define GST_CAT_DEFAULT gst_ml_download_debug

struct _GstMLDownload {
  GstBaseTransform parent;
  GstVideoInfo out_info;
};

#define FORMATS "{ NV12, BGRA, RGBA, ARGB, I420, UYVY, P010_10LE }"

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, FORMATS)));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE (FORMATS)));

G_DEFINE_TYPE (GstMLDownload, gst_ml_download, GST_TYPE_BASE_TRANSFORM);

static GstCaps *
gst_ml_download_transform_caps (GstBaseTransform *trans,
    GstPadDirection direction, GstCaps *caps, GstCaps *filter)
{
  GstCaps *out = gst_caps_copy (caps);
  const gchar *feature = direction == GST_PAD_SINK ?
      GST_CAPS_FEATURE_MEMORY_SYSTEM_MEMORY :
      ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER;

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
gst_ml_download_set_caps (GstBaseTransform *trans, GstCaps *incaps,
    GstCaps *outcaps)
{
  GstMLDownload *self = GST_ML_DOWNLOAD (trans);

  (void) incaps;
  return gst_video_info_from_caps (&self->out_info, outcaps);
}

/* Input size is the CVPixelBuffer's (padded) data size and says nothing
 * about the output: the output is always one packed frame of outcaps. */
static gboolean
gst_ml_download_transform_size (GstBaseTransform *trans,
    GstPadDirection direction, GstCaps *caps, gsize size, GstCaps *othercaps,
    gsize *othersize)
{
  GstVideoInfo info;

  (void) trans;
  (void) caps;
  (void) size;
  if (direction != GST_PAD_SINK || !gst_video_info_from_caps (&info,
          othercaps))
    return FALSE;
  *othersize = GST_VIDEO_INFO_SIZE (&info);
  return TRUE;
}

static GstFlowReturn
gst_ml_download_transform (GstBaseTransform *trans, GstBuffer *inbuf,
    GstBuffer *outbuf)
{
  GstMLDownload *self = GST_ML_DOWNLOAD (trans);
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (inbuf, 0);
  GstVideoFrame vf;
  gboolean planar;

  if (!pb) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT, (NULL),
        ("input buffer has no MLPixelBufferMemory"));
    return GST_FLOW_ERROR;
  }
  if ((gint) CVPixelBufferGetWidth (pb) != GST_VIDEO_INFO_WIDTH (&self->out_info)
      || (gint) CVPixelBufferGetHeight (pb) !=
      GST_VIDEO_INFO_HEIGHT (&self->out_info)) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT, (NULL),
        ("pixel buffer %zux%zu does not match caps %dx%d",
            CVPixelBufferGetWidth (pb), CVPixelBufferGetHeight (pb),
            GST_VIDEO_INFO_WIDTH (&self->out_info),
            GST_VIDEO_INFO_HEIGHT (&self->out_info)));
    return GST_FLOW_ERROR;
  }

  if (!gst_video_frame_map (&vf, &self->out_info, outbuf, GST_MAP_WRITE))
    return GST_FLOW_ERROR;
  if (CVPixelBufferLockBaseAddress (pb, kCVPixelBufferLock_ReadOnly) !=
      kCVReturnSuccess) {
    gst_video_frame_unmap (&vf);
    return GST_FLOW_ERROR;
  }

  planar = CVPixelBufferIsPlanar (pb);
  for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES (&vf); p++) {
    const guint8 *src = planar ? CVPixelBufferGetBaseAddressOfPlane (pb, p)
        : CVPixelBufferGetBaseAddress (pb);
    size_t sstride = planar ? CVPixelBufferGetBytesPerRowOfPlane (pb, p)
        : CVPixelBufferGetBytesPerRow (pb);
    size_t srows = planar ? CVPixelBufferGetHeightOfPlane (pb, p)
        : CVPixelBufferGetHeight (pb);
    guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA (&vf, p);
    size_t dstride = GST_VIDEO_FRAME_PLANE_STRIDE (&vf, p);
    /* For all supported formats, plane p starts with component p. */
    size_t rows = MIN (srows, (size_t) GST_VIDEO_FRAME_COMP_HEIGHT (&vf, p));
    size_t n = MIN (sstride, dstride);

    if (!src)
      break;
    for (size_t r = 0; r < rows; r++)
      memcpy (dst + r * dstride, src + r * sstride, n);
  }

  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  gst_video_frame_unmap (&vf);
  return GST_FLOW_OK;
}

static void
gst_ml_download_class_init (GstMLDownloadClass *klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);

  GST_DEBUG_CATEGORY_INIT (gst_ml_download_debug, "mldownload", 0,
      "MLStream pixel buffer download");

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream download", "Filter/Converter/Video",
      "Copies MLPixelBuffer memory to system memory (debug)", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_caps =
      GST_DEBUG_FUNCPTR (gst_ml_download_transform_caps);
  trans_class->set_caps = GST_DEBUG_FUNCPTR (gst_ml_download_set_caps);
  trans_class->transform_size =
      GST_DEBUG_FUNCPTR (gst_ml_download_transform_size);
  trans_class->transform = GST_DEBUG_FUNCPTR (gst_ml_download_transform);
}

static void
gst_ml_download_init (GstMLDownload *self)
{
  gst_video_info_init (&self->out_info);
}
