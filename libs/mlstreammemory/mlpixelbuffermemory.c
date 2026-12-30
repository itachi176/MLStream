#include "mlstream/mlpixelbuffermemory.h"

#include <string.h>

GST_DEBUG_CATEGORY_STATIC (ml_pixbuf_debug);
#define GST_CAT_DEFAULT ml_pixbuf_debug

/* ------------------------------------------------------------------------ */
/* Types                                                                    */
/* ------------------------------------------------------------------------ */

typedef struct {
  GstMemory mem;
  CVPixelBufferRef pixbuf;      /* owned (+1) */
} MLPixelBufferMemory;

typedef struct {
  GstAllocator parent;
} MLPixelBufferAllocator;

typedef struct {
  GstAllocatorClass parent_class;
} MLPixelBufferAllocatorClass;

static GType ml_pixel_buffer_allocator_get_type (void);
G_DEFINE_TYPE (MLPixelBufferAllocator, ml_pixel_buffer_allocator,
    GST_TYPE_ALLOCATOR);

static GstAllocator *ml_allocator = NULL;

/* ------------------------------------------------------------------------ */
/* Format table                                                             */
/* ------------------------------------------------------------------------ */

static const struct {
  GstVideoFormat gst;
  OSType cv;
} format_table[] = {
  /* First match wins for gst -> cv. */
  {GST_VIDEO_FORMAT_NV12, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange},
  {GST_VIDEO_FORMAT_NV12, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange},
  {GST_VIDEO_FORMAT_BGRA, kCVPixelFormatType_32BGRA},
  {GST_VIDEO_FORMAT_RGBA, kCVPixelFormatType_32RGBA},
  {GST_VIDEO_FORMAT_ARGB, kCVPixelFormatType_32ARGB},
  {GST_VIDEO_FORMAT_I420, kCVPixelFormatType_420YpCbCr8Planar},
  {GST_VIDEO_FORMAT_UYVY, kCVPixelFormatType_422YpCbCr8},
  {GST_VIDEO_FORMAT_P010_10LE,
      kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange},
};

OSType
ml_video_format_to_cv (GstVideoFormat format)
{
  for (gsize i = 0; i < G_N_ELEMENTS (format_table); i++)
    if (format_table[i].gst == format)
      return format_table[i].cv;
  return 0;
}

GstVideoFormat
ml_video_format_from_cv (OSType cv_format)
{
  for (gsize i = 0; i < G_N_ELEMENTS (format_table); i++)
    if (format_table[i].cv == cv_format)
      return format_table[i].gst;
  return GST_VIDEO_FORMAT_UNKNOWN;
}

static void
dict_set_int (CFMutableDictionaryRef dict, CFStringRef key, gint32 value)
{
  CFNumberRef num = CFNumberCreate (kCFAllocatorDefault, kCFNumberSInt32Type,
      &value);
  CFDictionarySetValue (dict, key, num);
  CFRelease (num);
}

CFDictionaryRef
ml_pixel_buffer_attributes_create (guint width, guint height,
    GstVideoFormat format)
{
  OSType cv = ml_video_format_to_cv (format);
  CFMutableDictionaryRef dict;
  CFDictionaryRef iosurface_props;

  if (cv == 0) {
    GST_ERROR ("unsupported video format %s",
        gst_video_format_to_string (format));
    return NULL;
  }

  dict = CFDictionaryCreateMutable (kCFAllocatorDefault, 0,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  dict_set_int (dict, kCVPixelBufferWidthKey, (gint32) width);
  dict_set_int (dict, kCVPixelBufferHeightKey, (gint32) height);
  dict_set_int (dict, kCVPixelBufferPixelFormatTypeKey, (gint32) cv);

  /* Empty dict = "please back this with an IOSurface". */
  iosurface_props = CFDictionaryCreate (kCFAllocatorDefault, NULL, NULL, 0,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue (dict, kCVPixelBufferIOSurfacePropertiesKey,
      iosurface_props);
  CFRelease (iosurface_props);

  CFDictionarySetValue (dict, kCVPixelBufferMetalCompatibilityKey,
      kCFBooleanTrue);
  return dict;
}

/* ------------------------------------------------------------------------ */
/* Memory construction                                                      */
/* ------------------------------------------------------------------------ */

static GstMemory *
wrap_internal (CVPixelBufferRef pixbuf, GstMemory *parent,
    GstMemoryFlags flags)
{
  MLPixelBufferMemory *m = g_new0 (MLPixelBufferMemory, 1);
  gsize size = CVPixelBufferGetDataSize (pixbuf);

  m->pixbuf = CVPixelBufferRetain (pixbuf);
  gst_memory_init (GST_MEMORY_CAST (m), flags, ml_allocator, parent,
      size, 0, 0, size);
  return GST_MEMORY_CAST (m);
}

GstMemory *
ml_pixel_buffer_memory_wrap (CVPixelBufferRef pixbuf)
{
  g_return_val_if_fail (pixbuf != NULL, NULL);
  ml_pixel_buffer_memory_init ();
  return wrap_internal (pixbuf, NULL, 0);
}

static CVPixelBufferRef
create_pixel_buffer (guint width, guint height, OSType cv_format)
{
  GstVideoFormat fmt = ml_video_format_from_cv (cv_format);
  CFDictionaryRef attrs;
  CVPixelBufferRef pixbuf = NULL;
  CVReturn ret;

  attrs = ml_pixel_buffer_attributes_create (width, height, fmt);
  if (!attrs)
    return NULL;

  ret = CVPixelBufferCreate (kCFAllocatorDefault, width, height, cv_format,
      attrs, &pixbuf);
  CFRelease (attrs);

  if (ret != kCVReturnSuccess) {
    GST_ERROR ("CVPixelBufferCreate(%ux%u) failed: %d", width, height, ret);
    return NULL;
  }
  return pixbuf;
}

GstMemory *
ml_pixel_buffer_memory_new (guint width, guint height, GstVideoFormat format)
{
  OSType cv = ml_video_format_to_cv (format);
  CVPixelBufferRef pixbuf;
  GstMemory *mem;

  g_return_val_if_fail (width > 0 && height > 0, NULL);
  ml_pixel_buffer_memory_init ();

  if (cv == 0) {
    GST_ERROR ("unsupported video format %s",
        gst_video_format_to_string (format));
    return NULL;
  }

  pixbuf = create_pixel_buffer (width, height, cv);
  if (!pixbuf)
    return NULL;

  mem = wrap_internal (pixbuf, NULL, 0);
  CVPixelBufferRelease (pixbuf);
  return mem;
}

gboolean
ml_is_pixel_buffer_memory (GstMemory *mem)
{
  return mem != NULL && mem->allocator != NULL &&
      gst_memory_is_type (mem, ML_PIXEL_BUFFER_MEMORY_TYPE);
}

CVPixelBufferRef
ml_pixel_buffer_memory_get_pixel_buffer (GstMemory *mem)
{
  if (!ml_is_pixel_buffer_memory (mem))
    return NULL;
  return ((MLPixelBufferMemory *) mem)->pixbuf;
}

CVPixelBufferRef
ml_buffer_peek_pixel_buffer (GstBuffer *buffer, guint batch_id)
{
  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);
  if (batch_id >= gst_buffer_n_memory (buffer))
    return NULL;
  return ml_pixel_buffer_memory_get_pixel_buffer (gst_buffer_peek_memory
      (buffer, batch_id));
}

/* ------------------------------------------------------------------------ */
/* Allocator vfuncs                                                         */
/* ------------------------------------------------------------------------ */

static CVPixelBufferLockFlags
lock_flags_for (GstMapFlags flags)
{
  return (flags & GST_MAP_WRITE) ? 0 : kCVPixelBufferLock_ReadOnly;
}

static gpointer
pb_map_full (GstMemory *mem, GstMapInfo *info, gsize maxsize)
{
  MLPixelBufferMemory *m = (MLPixelBufferMemory *) mem;

  (void) maxsize;

  if (CVPixelBufferIsPlanar (m->pixbuf)) {
    GST_ERROR ("gst_memory_map() is not supported on planar pixel buffers; "
        "use CVPixelBufferLockBaseAddress() on "
        "ml_pixel_buffer_memory_get_pixel_buffer()");
    return NULL;
  }

  /* CoreVideo lock calls nest; each map pairs with one unmap. */
  if (CVPixelBufferLockBaseAddress (m->pixbuf,
          lock_flags_for (info->flags)) != kCVReturnSuccess) {
    GST_ERROR ("CVPixelBufferLockBaseAddress failed");
    return NULL;
  }
  return CVPixelBufferGetBaseAddress (m->pixbuf);
}

static void
pb_unmap_full (GstMemory *mem, GstMapInfo *info)
{
  MLPixelBufferMemory *m = (MLPixelBufferMemory *) mem;
  CVPixelBufferUnlockBaseAddress (m->pixbuf, lock_flags_for (info->flags));
}

static gboolean
copy_pixels (CVPixelBufferRef src, CVPixelBufferRef dst)
{
  gboolean ok = TRUE;

  if (CVPixelBufferLockBaseAddress (src, kCVPixelBufferLock_ReadOnly) !=
      kCVReturnSuccess)
    return FALSE;
  if (CVPixelBufferLockBaseAddress (dst, 0) != kCVReturnSuccess) {
    CVPixelBufferUnlockBaseAddress (src, kCVPixelBufferLock_ReadOnly);
    return FALSE;
  }

  if (CVPixelBufferIsPlanar (src)) {
    size_t planes = CVPixelBufferGetPlaneCount (src);
    for (size_t p = 0; p < planes && ok; p++) {
      const guint8 *s = CVPixelBufferGetBaseAddressOfPlane (src, p);
      guint8 *d = CVPixelBufferGetBaseAddressOfPlane (dst, p);
      size_t sstride = CVPixelBufferGetBytesPerRowOfPlane (src, p);
      size_t dstride = CVPixelBufferGetBytesPerRowOfPlane (dst, p);
      size_t rows = CVPixelBufferGetHeightOfPlane (src, p);
      size_t n = MIN (sstride, dstride);
      if (!s || !d) {
        ok = FALSE;
        break;
      }
      for (size_t r = 0; r < rows; r++)
        memcpy (d + r * dstride, s + r * sstride, n);
    }
  } else {
    const guint8 *s = CVPixelBufferGetBaseAddress (src);
    guint8 *d = CVPixelBufferGetBaseAddress (dst);
    size_t sstride = CVPixelBufferGetBytesPerRow (src);
    size_t dstride = CVPixelBufferGetBytesPerRow (dst);
    size_t rows = CVPixelBufferGetHeight (src);
    size_t n = MIN (sstride, dstride);
    if (s && d) {
      for (size_t r = 0; r < rows; r++)
        memcpy (d + r * dstride, s + r * sstride, n);
    } else {
      ok = FALSE;
    }
  }

  CVPixelBufferUnlockBaseAddress (dst, 0);
  CVPixelBufferUnlockBaseAddress (src, kCVPixelBufferLock_ReadOnly);
  return ok;
}

/* Deep copy into a fresh pixel buffer. Sub-region copies are not
 * meaningful for images and are rejected. */
static GstMemory *
pb_copy (GstMemory *mem, gssize offset, gssize size)
{
  MLPixelBufferMemory *m = (MLPixelBufferMemory *) mem;
  CVPixelBufferRef dst;
  GstMemory *out;

  if (offset != 0 || (size != -1 && (gsize) size != mem->size)) {
    GST_ERROR ("partial copy of a pixel buffer is not supported");
    return NULL;
  }

  dst = create_pixel_buffer (CVPixelBufferGetWidth (m->pixbuf),
      CVPixelBufferGetHeight (m->pixbuf),
      CVPixelBufferGetPixelFormatType (m->pixbuf));
  if (!dst)
    return NULL;

  if (!copy_pixels (m->pixbuf, dst)) {
    GST_ERROR ("pixel copy failed");
    CVPixelBufferRelease (dst);
    return NULL;
  }
  /* colour matrix, primaries...: without them the copy looks different */
  CVBufferPropagateAttachments (m->pixbuf, dst);

  out = wrap_internal (dst, NULL, 0);
  CVPixelBufferRelease (dst);
  return out;
}

/* Share = another GstMemory over the same pixel buffer (no copy). */
static GstMemory *
pb_share (GstMemory *mem, gssize offset, gssize size)
{
  MLPixelBufferMemory *m = (MLPixelBufferMemory *) mem;
  GstMemory *parent;

  if (offset != 0 || (size != -1 && (gsize) size != mem->size)) {
    GST_ERROR ("partial share of a pixel buffer is not supported");
    return NULL;
  }

  parent = mem->parent ? mem->parent : mem;
  return wrap_internal (m->pixbuf, parent,
      GST_MINI_OBJECT_FLAGS (parent) | GST_MINI_OBJECT_FLAG_LOCK_READONLY);
}

static gboolean
pb_is_span (GstMemory *mem1, GstMemory *mem2, gsize *offset)
{
  (void) mem1;
  (void) mem2;
  (void) offset;
  return FALSE;                 /* never merge two frames */
}

static GstMemory *
allocator_alloc (GstAllocator *allocator, gsize size,
    GstAllocationParams *params)
{
  (void) allocator;
  (void) size;
  (void) params;
  GST_WARNING ("generic alloc not supported; use ml_pixel_buffer_memory_new()"
      " or an MLPixelBufferPool");
  return NULL;
}

static void
allocator_free (GstAllocator *allocator, GstMemory *mem)
{
  MLPixelBufferMemory *m = (MLPixelBufferMemory *) mem;

  (void) allocator;
  CVPixelBufferRelease (m->pixbuf);
  g_free (m);
}

static void
ml_pixel_buffer_allocator_class_init (MLPixelBufferAllocatorClass *klass)
{
  GstAllocatorClass *aclass = GST_ALLOCATOR_CLASS (klass);

  aclass->alloc = allocator_alloc;
  aclass->free = allocator_free;
}

static void
ml_pixel_buffer_allocator_init (MLPixelBufferAllocator *self)
{
  GstAllocator *alloc = GST_ALLOCATOR_CAST (self);

  alloc->mem_type = ML_PIXEL_BUFFER_MEMORY_TYPE;
  alloc->mem_map_full = pb_map_full;
  alloc->mem_unmap_full = pb_unmap_full;
  alloc->mem_copy = pb_copy;
  alloc->mem_share = pb_share;
  alloc->mem_is_span = pb_is_span;
  GST_OBJECT_FLAG_SET (alloc, GST_ALLOCATOR_FLAG_CUSTOM_ALLOC);
}

void
ml_pixel_buffer_memory_init (void)
{
  static gsize initialized = 0;

  if (g_once_init_enter (&initialized)) {
    GST_DEBUG_CATEGORY_INIT (ml_pixbuf_debug, "mlpixelbuffer", 0,
        "MLStream CVPixelBuffer memory");
    ml_allocator = g_object_new (ml_pixel_buffer_allocator_get_type (), NULL);
    gst_object_ref_sink (ml_allocator);
    gst_allocator_register (ML_PIXEL_BUFFER_MEMORY_TYPE,
        gst_object_ref (ml_allocator));
    g_once_init_leave (&initialized, 1);
  }
}

/* ------------------------------------------------------------------------ */
/* Pool                                                                     */
/* ------------------------------------------------------------------------ */

struct _MLPixelBufferPool {
  gint refcount;
  CVPixelBufferPoolRef cv_pool;
};

MLPixelBufferPool *
ml_pixel_buffer_pool_new (guint width, guint height, GstVideoFormat format,
    guint min_buffers)
{
  CFDictionaryRef pb_attrs;
  CFMutableDictionaryRef pool_attrs;
  CVPixelBufferPoolRef cv_pool = NULL;
  MLPixelBufferPool *pool;
  CVReturn ret;

  g_return_val_if_fail (width > 0 && height > 0, NULL);
  ml_pixel_buffer_memory_init ();

  pb_attrs = ml_pixel_buffer_attributes_create (width, height, format);
  if (!pb_attrs)
    return NULL;

  pool_attrs = CFDictionaryCreateMutable (kCFAllocatorDefault, 0,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  dict_set_int (pool_attrs, kCVPixelBufferPoolMinimumBufferCountKey,
      (gint32) min_buffers);

  ret = CVPixelBufferPoolCreate (kCFAllocatorDefault, pool_attrs, pb_attrs,
      &cv_pool);
  CFRelease (pool_attrs);
  CFRelease (pb_attrs);

  if (ret != kCVReturnSuccess) {
    GST_ERROR ("CVPixelBufferPoolCreate failed: %d", ret);
    return NULL;
  }

  pool = g_new0 (MLPixelBufferPool, 1);
  pool->refcount = 1;
  pool->cv_pool = cv_pool;
  return pool;
}

MLPixelBufferPool *
ml_pixel_buffer_pool_ref (MLPixelBufferPool *pool)
{
  g_return_val_if_fail (pool != NULL, NULL);
  g_atomic_int_inc (&pool->refcount);
  return pool;
}

void
ml_pixel_buffer_pool_unref (MLPixelBufferPool *pool)
{
  g_return_if_fail (pool != NULL);
  if (g_atomic_int_dec_and_test (&pool->refcount)) {
    /* Outstanding pixel buffers keep the CV pool alive on their own. */
    CVPixelBufferPoolRelease (pool->cv_pool);
    g_free (pool);
  }
}

GstMemory *
ml_pixel_buffer_pool_acquire (MLPixelBufferPool *pool)
{
  CVPixelBufferRef pixbuf = NULL;
  GstMemory *mem;
  CVReturn ret;

  g_return_val_if_fail (pool != NULL, NULL);

  ret = CVPixelBufferPoolCreatePixelBuffer (kCFAllocatorDefault, pool->cv_pool,
      &pixbuf);
  if (ret != kCVReturnSuccess) {
    GST_ERROR ("CVPixelBufferPoolCreatePixelBuffer failed: %d", ret);
    return NULL;
  }

  mem = wrap_internal (pixbuf, NULL, 0);
  CVPixelBufferRelease (pixbuf);
  return mem;
}

CVPixelBufferPoolRef
ml_pixel_buffer_pool_get_cv_pool (MLPixelBufferPool *pool)
{
  g_return_val_if_fail (pool != NULL, NULL);
  return pool->cv_pool;
}
