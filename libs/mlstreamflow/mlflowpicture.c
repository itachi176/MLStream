/*
 * Pictures that nodes keep: a copy of a part, and JPEG files.
 */
#include "mlflow-private.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include <string.h>

/* Bytes of a pixel in each plane; the second plane has half the size. */
static guint
pixel_bytes (OSType format, guint bytes[2])
{
  bytes[0] = bytes[1] = 0;
  switch (format) {
    case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
    case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
      bytes[0] = 1;
      bytes[1] = 2;
      return 2;
    case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
      bytes[0] = 2;
      bytes[1] = 4;
      return 2;
    case kCVPixelFormatType_32BGRA:
    case kCVPixelFormatType_32RGBA:
    case kCVPixelFormatType_32ARGB:
      bytes[0] = 4;
      return 1;
    default:
      return 0;
  }
}

static void
copy_plane (CVPixelBufferRef to, CVPixelBufferRef from, guint plane,
    gboolean planar, guint bytes, guint x, guint y, guint w, guint h)
{
  const guint8 *src = planar ? CVPixelBufferGetBaseAddressOfPlane (from,
      plane) : CVPixelBufferGetBaseAddress (from);
  guint8 *dst = planar ? CVPixelBufferGetBaseAddressOfPlane (to, plane) :
      CVPixelBufferGetBaseAddress (to);
  gsize ss = planar ? CVPixelBufferGetBytesPerRowOfPlane (from, plane) :
      CVPixelBufferGetBytesPerRow (from);
  gsize ds = planar ? CVPixelBufferGetBytesPerRowOfPlane (to, plane) :
      CVPixelBufferGetBytesPerRow (to);

  for (guint i = 0; i < h; i++)
    memcpy (dst + i * ds, src + (y + i) * ss + x * bytes, w * bytes);
}

/* Attributes of a picture in an IOSurface. */
static CFDictionaryRef
shared_attributes (void)
{
  CFDictionaryRef none = CFDictionaryCreate (NULL, NULL, NULL, 0,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  const void *keys[] = { kCVPixelBufferIOSurfacePropertiesKey };
  const void *values[] = { none };
  CFDictionaryRef out = CFDictionaryCreate (NULL, keys, values, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

  CFRelease (none);
  return out;
}

static CVPixelBufferRef
copy (CVPixelBufferRef from, const MLRect *part, CFDictionaryRef attributes)
{
  OSType format = CVPixelBufferGetPixelFormatType (from);
  gint width = (gint) CVPixelBufferGetWidth (from);
  gint height = (gint) CVPixelBufferGetHeight (from);
  gint x0 = 0, y0 = 0, x1 = width, y1 = height;
  guint bytes[2], planes = pixel_bytes (format, bytes), w, h;
  CVPixelBufferRef to = NULL;

  if (!planes)
    return NULL;
  if (part) {
    x0 = (gint) CLAMP (floorf (part->left), 0, width);
    y0 = (gint) CLAMP (floorf (part->top), 0, height);
    x1 = (gint) CLAMP (ceilf (part->left + part->width), 0, width);
    y1 = (gint) CLAMP (ceilf (part->top + part->height), 0, height);
  }
  /* colours are for two by two pixels */
  x0 &= ~1;
  y0 &= ~1;
  x1 = MIN ((x1 + 1) & ~1, width & ~1);
  y1 = MIN ((y1 + 1) & ~1, height & ~1);
  if (x1 - x0 < 2 || y1 - y0 < 2)
    return NULL;
  w = (guint) (x1 - x0);
  h = (guint) (y1 - y0);
  if (CVPixelBufferCreate (kCFAllocatorDefault, w, h, format, attributes,
          &to) != kCVReturnSuccess)
    return NULL;
  if (CVPixelBufferLockBaseAddress (from, kCVPixelBufferLock_ReadOnly) !=
      kCVReturnSuccess) {
    CVPixelBufferRelease (to);
    return NULL;
  }
  CVPixelBufferLockBaseAddress (to, 0);
  copy_plane (to, from, 0, planes == 2, bytes[0], (guint) x0, (guint) y0, w,
      h);
  if (planes == 2)
    copy_plane (to, from, 1, TRUE, bytes[1], (guint) x0 / 2, (guint) y0 / 2,
        w / 2, h / 2);
  CVPixelBufferUnlockBaseAddress (to, 0);
  CVPixelBufferUnlockBaseAddress (from, kCVPixelBufferLock_ReadOnly);
  CVBufferPropagateAttachments (from, to);
  return to;
}

CVPixelBufferRef
ml_flow_picture_copy (CVPixelBufferRef from, const MLRect *part)
{
  return copy (from, part, NULL);
}

CVPixelBufferRef
ml_flow_picture_copy_shared (CVPixelBufferRef from, const MLRect *part)
{
  CFDictionaryRef attributes = shared_attributes ();
  CVPixelBufferRef to = copy (from, part, attributes);

  CFRelease (attributes);
  return to;
}

MLRect
ml_flow_picture_area (const MLFrameMeta *f)
{
  MLFlowPoint a = ml_flow_point_to_frame (f, (MLFlowPoint) { 0, 0 });
  MLFlowPoint b = ml_flow_point_to_frame (f, (MLFlowPoint) { 1, 1 });

  return (MLRect) { roundf (a.x), roundf (a.y), roundf (b.x) - roundf (a.x),
    roundf (b.y) - roundf (a.y)
  };
}

gboolean
ml_flow_picture_save (CVPixelBufferRef picture, const gchar *path,
    GError **error)
{
  const gfloat quality = 0.9f;
  CFMutableDataRef data = CFDataCreateMutable (NULL, 0);
  CGImageDestinationRef to = CGImageDestinationCreateWithData (data,
      CFSTR ("public.jpeg"), 1, NULL);
  CFNumberRef q = CFNumberCreate (NULL, kCFNumberFloatType, &quality);
  const void *keys[] = { kCGImageDestinationLossyCompressionQuality };
  const void *values[] = { q };
  CFDictionaryRef options = CFDictionaryCreate (NULL, keys, values, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CGImageRef image = NULL;
  gboolean ok = FALSE;

  if (to && VTCreateCGImageFromCVPixelBuffer (picture, NULL, &image) ==
      noErr) {
    CGImageDestinationAddImage (to, image, options);
    ok = CGImageDestinationFinalize (to);
  }
  if (!ok)
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED,
        "cannot make a JPEG picture");
  else
    ok = g_file_set_contents (path, (const gchar *) CFDataGetBytePtr (data),
        CFDataGetLength (data), error);
  CGImageRelease (image);
  CFRelease (options);
  CFRelease (q);
  if (to)
    CFRelease (to);
  CFRelease (data);
  return ok;
}
