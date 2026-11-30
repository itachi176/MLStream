/*
 * MLPixelBufferMemory: a GstMemory that wraps a CVPixelBufferRef.
 *
 * This is MLStream's equivalent of DeepStream's NVMM memory: frames stay in
 * IOSurface-backed CVPixelBuffers (unified memory, shareable with Metal,
 * Core ML, VideoToolbox, ANE) and are passed between elements without
 * copies.
 *
 * Layout conventions:
 *   - Single-frame buffer (decoder output): 1 memory.
 *   - Batch buffer (mlstreammux output): N memories, memory i is the frame
 *     whose MLFrameMeta.batch_id == i. Use ml_buffer_peek_pixel_buffer().
 *
 * Caps feature: video/x-raw(memory:MLPixelBuffer).
 *
 * CPU mapping (gst_memory_map) is supported for packed formats (BGRA,
 * RGBA, ...) only. For planar formats (NV12, I420, P010) lock the
 * CVPixelBuffer directly with CVPixelBufferLockBaseAddress().
 */
#ifndef __ML_PIXEL_BUFFER_MEMORY_H__
#define __ML_PIXEL_BUFFER_MEMORY_H__

#include <CoreVideo/CoreVideo.h>
#include <gst/gst.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define ML_PIXEL_BUFFER_MEMORY_TYPE "MLPixelBuffer"
#define ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER "memory:MLPixelBuffer"

/* Register the allocator. Safe to call many times; called implicitly by
 * the constructors below. Requires gst_init(). */
void ml_pixel_buffer_memory_init (void);

/* Wrap an existing pixel buffer (retained, not copied). */
GstMemory *ml_pixel_buffer_memory_wrap (CVPixelBufferRef pixbuf);
/* Allocate a new IOSurface-backed, Metal-compatible pixel buffer. */
GstMemory *ml_pixel_buffer_memory_new (guint width, guint height,
    GstVideoFormat format);

gboolean ml_is_pixel_buffer_memory (GstMemory *mem);
/* Borrowed reference; NULL if mem is not an MLPixelBufferMemory. */
CVPixelBufferRef ml_pixel_buffer_memory_get_pixel_buffer (GstMemory *mem);

/* Pixel buffer of frame batch_id in a (batch) buffer. Borrowed; NULL if
 * out of range or not an MLPixelBufferMemory. */
CVPixelBufferRef ml_buffer_peek_pixel_buffer (GstBuffer *buffer,
    guint batch_id);

/* ---- Format mapping ---------------------------------------------------- */

/* 0 if unsupported. NV12 maps to video-range 420v. */
OSType ml_video_format_to_cv (GstVideoFormat format);
/* GST_VIDEO_FORMAT_UNKNOWN if unsupported. */
GstVideoFormat ml_video_format_from_cv (OSType cv_format);

/* Attributes for CVPixelBufferCreate / pools / VideoToolbox sessions:
 * IOSurface-backed + Metal-compatible. Caller owns the result. */
CFDictionaryRef ml_pixel_buffer_attributes_create (guint width, guint height,
    GstVideoFormat format);

/* ---- Pool -------------------------------------------------------------- */

/* Thin refcounted wrapper over CVPixelBufferPool. Memories handed out
 * return their pixel buffer to the pool when freed. Thread-safe. */
typedef struct _MLPixelBufferPool MLPixelBufferPool;

MLPixelBufferPool *ml_pixel_buffer_pool_new (guint width, guint height,
    GstVideoFormat format, guint min_buffers);
MLPixelBufferPool *ml_pixel_buffer_pool_ref (MLPixelBufferPool *pool);
void ml_pixel_buffer_pool_unref (MLPixelBufferPool *pool);
GstMemory *ml_pixel_buffer_pool_acquire (MLPixelBufferPool *pool);
CVPixelBufferPoolRef ml_pixel_buffer_pool_get_cv_pool (MLPixelBufferPool *pool);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (MLPixelBufferPool, ml_pixel_buffer_pool_unref)

G_END_DECLS

#endif /* __ML_PIXEL_BUFFER_MEMORY_H__ */
