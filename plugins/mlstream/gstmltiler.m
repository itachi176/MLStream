/*
 * mltiler: composites a batch into one grid frame (MLStream's
 * nvmultistreamtiler).
 *
 *   mlstreammux batch-size=8 ... ! mltiler rows=2 columns=4 width=1920
 *     height=1080 ! mldownload ! videoconvert ! osxvideosink
 *
 * Input:  batch buffer (N MLPixelBufferMemory NV12/BGRA + MLBatchMeta).
 * Output: one BGRA MLPixelBufferMemory of width x height + MLBatchMeta.
 *
 * Tiles are fixed per source: source_id k always lands in tile k, so a
 * stream that ended leaves a black tile instead of shifting the others. The
 * grid size is sticky (it only grows) for the same reason.
 *
 * A source missing from a batch (lower frame rate than the others, late
 * frame) is drawn from its last frame, objects included, so its tile does
 * not flicker. Without a new frame for 3 of its frame intervals (at least
 * 500 ms) it counts as ended: black.
 *
 * Metadata: every frame of the input batch is kept (like DeepStream), plus
 * the last frames drawn again (frame_num and pts unchanged), with
 * batch_id = 0 (the single output surface), pipeline size = output size,
 * and object rects mapped into tile coordinates, so an OSD placed after the
 * tiler draws in the right place. Frames whose source has no tile (or is
 * hidden by show-source) are removed.
 *
 * Rendering: Metal compute, zero-copy. Input planes and the output are
 * wrapped as MTLTextures through CVMetalTextureCache; one clear pass, then
 * one dispatch per tile (bilinear scale + YCbCr->RGB).
 */
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <simd/simd.h>

#include "gstmltiler.h"

#include <math.h>
#include <mlstream/mlbatchmeta.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_tiler_debug);
#define GST_CAT_DEFAULT gst_ml_tiler_debug

enum {
  PROP_0,
  PROP_ROWS,
  PROP_COLUMNS,
  PROP_WIDTH,
  PROP_HEIGHT,
  PROP_SHOW_SOURCE,
};

#define DEFAULT_ROWS 0
#define DEFAULT_COLUMNS 0
#define DEFAULT_WIDTH 1920
#define DEFAULT_HEIGHT 1080
#define DEFAULT_SHOW_SOURCE -1

/* How long a source's last frame stays on screen without a newer one: this
 * many of its own frame intervals, within the limits. */
#define HOLD_INTERVALS 3
#define HOLD_MIN (500 * GST_MSECOND)
#define HOLD_MAX (10 * GST_SECOND)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "{ NV12, BGRA }")));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "BGRA")));

/* ======================================================================== */
/* Metal renderer                                                           */
/* ======================================================================== */

typedef struct {
  guint x, y, w, h;
} MLTileRect;

/* Must match `Params` in the shader. */
typedef struct {
  simd_uint2 origin;
  simd_uint2 size;
  simd_float4 m0, m1, m2;       /* rows of the YCbCr -> RGB matrix */
  simd_float4 offset;           /* subtracted from (Y, Cb, Cr) first */
} MLTileParams;

static NSString *const kShaderSource = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Params { uint2 origin; uint2 size; float4 m0, m1, m2, offset; };\n"
    "constexpr sampler s(coord::normalized, filter::linear,\n"
    "                    address::clamp_to_edge);\n"
    "kernel void clear_black(texture2d<float, access::write> out [[texture(2)]],\n"
    "                        uint2 gid [[thread_position_in_grid]]) {\n"
    "  if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;\n"
    "  out.write(float4(0, 0, 0, 1), gid);\n"
    "}\n"
    "kernel void tile_nv12(texture2d<float, access::sample> y [[texture(0)]],\n"
    "                      texture2d<float, access::sample> uv [[texture(1)]],\n"
    "                      texture2d<float, access::write> out [[texture(2)]],\n"
    "                      constant Params &p [[buffer(0)]],\n"
    "                      uint2 gid [[thread_position_in_grid]]) {\n"
    "  if (gid.x >= p.size.x || gid.y >= p.size.y) return;\n"
    "  float2 c = (float2(gid) + 0.5) / float2(p.size);\n"
    "  float3 ycc = float3(y.sample(s, c).r, uv.sample(s, c).rg) - p.offset.xyz;\n"
    "  float3 rgb = float3(dot(p.m0.xyz, ycc), dot(p.m1.xyz, ycc),\n"
    "                      dot(p.m2.xyz, ycc));\n"
    "  out.write(float4(saturate(rgb), 1), gid + p.origin);\n"
    "}\n"
    "kernel void tile_bgra(texture2d<float, access::sample> src [[texture(0)]],\n"
    "                      texture2d<float, access::write> out [[texture(2)]],\n"
    "                      constant Params &p [[buffer(0)]],\n"
    "                      uint2 gid [[thread_position_in_grid]]) {\n"
    "  if (gid.x >= p.size.x || gid.y >= p.size.y) return;\n"
    "  float2 c = (float2(gid) + 0.5) / float2(p.size);\n"
    "  out.write(float4(src.sample(s, c).rgb, 1), gid + p.origin);\n"
    "}\n";

/* YCbCr -> RGB for normalized [0,1] samples. */
static void
fill_color_matrix (CVPixelBufferRef pb, MLTileParams *p)
{
  OSType fmt = CVPixelBufferGetPixelFormatType (pb);
  gboolean full = fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
  CFTypeRef m = CVBufferCopyAttachment (pb, kCVImageBufferYCbCrMatrixKey,
      NULL);
  gboolean bt601 = m && CFEqual (m, kCVImageBufferYCbCrMatrix_ITU_R_601_4);

  if (m)
    CFRelease (m);

  /* Default BT.709 (HD); BT.601 when tagged so. */
  float kr = bt601 ? 0.299f : 0.2126f;
  float kb = bt601 ? 0.114f : 0.0722f;
  float kg = 1.0f - kr - kb;
  float ys = full ? 1.0f : 255.0f / 219.0f;
  float cs = full ? 1.0f : 255.0f / 224.0f;

  p->offset = simd_make_float4 (full ? 0.0f : 16.0f / 255.0f, 128.0f / 255.0f,
      128.0f / 255.0f, 0.0f);
  p->m0 = simd_make_float4 (ys, 0.0f, cs * 2.0f * (1.0f - kr), 0.0f);
  p->m1 = simd_make_float4 (ys, -cs * 2.0f * (1.0f - kb) * kb / kg,
      -cs * 2.0f * (1.0f - kr) * kr / kg, 0.0f);
  p->m2 = simd_make_float4 (ys, cs * 2.0f * (1.0f - kb), 0.0f, 0.0f);
}

@interface MLTilerRenderer : NSObject
- (nullable instancetype)initWithError:(NSString *_Nullable *_Nonnull)error;
- (BOOL)renderInputs:(const CVPixelBufferRef *)inputs
               tiles:(const MLTileRect *)tiles
               count:(NSUInteger)count
              output:(CVPixelBufferRef)output
               error:(NSString *_Nullable *_Nonnull)error;
@end

@implementation MLTilerRenderer {
  id<MTLDevice> _device;
  id<MTLCommandQueue> _queue;
  id<MTLComputePipelineState> _clear, _nv12, _bgra;
  CVMetalTextureCacheRef _cache;
}

- (instancetype)initWithError:(NSString **)error
{
  if (!(self = [super init]))
    return nil;

  _device = MTLCreateSystemDefaultDevice ();
  if (!_device) {
    *error = @"no Metal device";
    return nil;
  }
  _queue = [_device newCommandQueue];

  NSError *e = nil;
  id<MTLLibrary> lib = [_device newLibraryWithSource:kShaderSource
                                             options:nil
                                               error:&e];
  if (!lib) {
    *error = [NSString stringWithFormat:@"shader compile: %@", e];
    return nil;
  }

  id<MTLComputePipelineState> __strong *slots[] = { &_clear, &_nv12, &_bgra };
  NSString *names[] = { @"clear_black", @"tile_nv12", @"tile_bgra" };
  for (int i = 0; i < 3; i++) {
    id<MTLFunction> fn = [lib newFunctionWithName:names[i]];
    *slots[i] = [_device newComputePipelineStateWithFunction:fn error:&e];
    if (!*slots[i]) {
      *error = [NSString stringWithFormat:@"pipeline %@: %@", names[i], e];
      return nil;
    }
  }

  if (CVMetalTextureCacheCreate (kCFAllocatorDefault, NULL, _device, NULL,
          &_cache) != kCVReturnSuccess) {
    *error = @"CVMetalTextureCacheCreate failed";
    return nil;
  }
  return self;
}

- (void)dealloc
{
  if (_cache)
    CFRelease (_cache);
}

/* Wrap one plane of a pixel buffer as a texture; the CVMetalTexture is kept
 * alive by `holder` until the GPU is done. */
- (id<MTLTexture>)texture:(CVPixelBufferRef)pb
                    plane:(size_t)plane
                   format:(MTLPixelFormat)format
                    write:(BOOL)write
                   holder:(NSMutableArray *)holder
{
  BOOL planar = CVPixelBufferIsPlanar (pb);
  size_t w = planar ? CVPixelBufferGetWidthOfPlane (pb, plane)
      : CVPixelBufferGetWidth (pb);
  size_t h = planar ? CVPixelBufferGetHeightOfPlane (pb, plane)
      : CVPixelBufferGetHeight (pb);
  NSDictionary *attrs = write ? @{
    (__bridge NSString *) kCVMetalTextureUsage :
        @(MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite)
  } : nil;
  CVMetalTextureRef tex = NULL;

  if (CVMetalTextureCacheCreateTextureFromImage (kCFAllocatorDefault, _cache,
          pb, (__bridge CFDictionaryRef) attrs, format, w, h, plane, &tex) !=
      kCVReturnSuccess || !tex)
    return nil;
  [holder addObject:(__bridge_transfer id) tex];
  return CVMetalTextureGetTexture (tex);
}

static void
dispatch_2d (id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pso,
    NSUInteger w, NSUInteger h)
{
  NSUInteger tw = pso.threadExecutionWidth;
  NSUInteger th = MAX (pso.maxTotalThreadsPerThreadgroup / tw, 1);
  [enc setComputePipelineState:pso];
  [enc dispatchThreads:MTLSizeMake (w, h, 1)
      threadsPerThreadgroup:MTLSizeMake (tw, MIN (th, 16), 1)];
}

- (BOOL)renderInputs:(const CVPixelBufferRef *)inputs
               tiles:(const MLTileRect *)tiles
               count:(NSUInteger)count
              output:(CVPixelBufferRef)output
               error:(NSString **)error
{
  @autoreleasepool {
    NSMutableArray *holder = [NSMutableArray array];
    id<MTLTexture> out = [self texture:output plane:0
                                format:MTLPixelFormatBGRA8Unorm write:YES
                                holder:holder];
    if (!out) {
      *error = @"cannot wrap output as texture";
      return NO;
    }

    id<MTLCommandBuffer> cb = [_queue commandBuffer];

    /* Separate encoders: the clear is complete before tiles are written. */
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setTexture:out atIndex:2];
    dispatch_2d (enc, _clear, out.width, out.height);
    [enc endEncoding];

    enc = [cb computeCommandEncoder];
    [enc setTexture:out atIndex:2];
    for (NSUInteger i = 0; i < count; i++) {
      CVPixelBufferRef pb = inputs[i];
      OSType fmt = CVPixelBufferGetPixelFormatType (pb);
      MLTileParams p = { 0 };
      id<MTLComputePipelineState> pso;

      if (tiles[i].w == 0 || tiles[i].h == 0)
        continue;
      p.origin = simd_make_uint2 (tiles[i].x, tiles[i].y);
      p.size = simd_make_uint2 (tiles[i].w, tiles[i].h);

      if (fmt == kCVPixelFormatType_32BGRA) {
        id<MTLTexture> t = [self texture:pb plane:0
                                  format:MTLPixelFormatBGRA8Unorm write:NO
                                  holder:holder];
        if (!t)
          continue;
        [enc setTexture:t atIndex:0];
        pso = _bgra;
      } else if (fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
          fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
        id<MTLTexture> y = [self texture:pb plane:0
                                  format:MTLPixelFormatR8Unorm write:NO
                                  holder:holder];
        id<MTLTexture> uv = [self texture:pb plane:1
                                   format:MTLPixelFormatRG8Unorm write:NO
                                   holder:holder];
        if (!y || !uv)
          continue;
        fill_color_matrix (pb, &p);
        [enc setTexture:y atIndex:0];
        [enc setTexture:uv atIndex:1];
        pso = _nv12;
      } else {
        continue;
      }

      [enc setBytes:&p length:sizeof (p) atIndex:0];
      dispatch_2d (enc, pso, tiles[i].w, tiles[i].h);
    }
    [enc endEncoding];

    [cb commit];
    [cb waitUntilCompleted];
    CVMetalTextureCacheFlush (_cache, 0);

    if (cb.status != MTLCommandBufferStatusCompleted) {
      *error = [NSString stringWithFormat:@"GPU error: %@", cb.error];
      return NO;
    }
    return YES;
  }
}

@end

/* ======================================================================== */
/* Element                                                                  */
/* ======================================================================== */

G_DEFINE_TYPE (GstMLTiler, gst_ml_tiler, GST_TYPE_BASE_TRANSFORM);

static MLTilerRenderer *
renderer_of (GstMLTiler *self)
{
  return (__bridge MLTilerRenderer *) self->renderer;
}

typedef struct {
  guint rows, cols;
  gint show_source;
  guint width, height;
} Layout;

static Layout
compute_layout (GstMLTiler *self)
{
  Layout l;

  GST_OBJECT_LOCK (self);
  l.show_source = self->show_source;
  l.width = self->width;
  l.height = self->height;
  l.rows = self->rows;
  l.cols = self->columns;
  GST_OBJECT_UNLOCK (self);

  if (l.show_source >= 0) {
    l.rows = l.cols = 1;
    return l;
  }

  guint n = MAX (self->n_sources, 1);
  if (l.cols == 0 && l.rows == 0) {
    l.cols = (guint) ceil (sqrt ((double) n));
    l.rows = (n + l.cols - 1) / l.cols;
  } else if (l.cols == 0) {
    l.cols = (n + l.rows - 1) / l.rows;
  } else if (l.rows == 0) {
    l.rows = (n + l.cols - 1) / l.cols;
  }
  return l;
}

/* Tile for a source, or FALSE if it has none in this layout. Tiles
 * partition the frame exactly (no gaps from integer rounding). */
static gboolean
tile_for_source (const Layout *l, guint source_id, MLTileRect *r)
{
  guint idx;

  if (l->show_source >= 0) {
    if (source_id != (guint) l->show_source)
      return FALSE;
    idx = 0;
  } else {
    idx = source_id;
  }
  if (idx >= l->rows * l->cols)
    return FALSE;

  guint col = idx % l->cols, row = idx / l->cols;
  r->x = col * l->width / l->cols;
  r->y = row * l->height / l->rows;
  r->w = (col + 1) * l->width / l->cols - r->x;
  r->h = (row + 1) * l->height / l->rows - r->y;
  return TRUE;
}

/* ---- last frame of each source ------------------------------------------ */

typedef struct {
  GstBuffer *buf;               /* its surface + an MLBatchMeta with just this
                                 * frame; NULL once too old to show */
  GstClockTime time;            /* pts of the batch it came in */
  GstClockTime interval;        /* recent time between its frames */
  gboolean in_batch;            /* part of the batch being drawn */
} MLTilerSource;

static void
source_free (gpointer p)
{
  gst_clear_buffer (&((MLTilerSource *) p)->buf);
  g_free (p);
}

/* Remember a frame of the current batch. A buffer of its own (not a plain
 * reference) tells other branches of the pipeline that the surface is
 * shared: they must not draw on it. */
static void
keep_last_frame (GstMLTiler *self, GstBuffer *inbuf, const MLFrameMeta *f)
{
  GstClockTime now = GST_BUFFER_PTS (inbuf);
  MLTilerSource *s = g_hash_table_lookup (self->sources,
      GUINT_TO_POINTER (f->source_id));

  if (!s) {
    s = g_new0 (MLTilerSource, 1);
    s->time = GST_CLOCK_TIME_NONE;
    g_hash_table_insert (self->sources, GUINT_TO_POINTER (f->source_id), s);
  }
  /* follows a slower rate at once, forgets a one-off gap in a few frames */
  if (GST_CLOCK_TIME_IS_VALID (now) && GST_CLOCK_TIME_IS_VALID (s->time) &&
      now >= s->time)
    s->interval = MAX (now - s->time, s->interval / 2);
  s->time = now;
  s->in_batch = TRUE;

  gst_clear_buffer (&s->buf);
  s->buf = gst_buffer_new ();
  gst_buffer_append_memory (s->buf, gst_buffer_get_memory (inbuf,
          f->batch_id));
  ml_batch_meta_copy_frame (ml_buffer_add_batch_meta (s->buf, 1),
      f)->batch_id = 0;
}

static gboolean
last_frame_expired (const MLTilerSource *s, GstClockTime now)
{
  if (!GST_CLOCK_TIME_IS_VALID (now) || !GST_CLOCK_TIME_IS_VALID (s->time) ||
      now < s->time)            /* flushed: a new timeline */
    return TRUE;
  return now - s->time > CLAMP (HOLD_INTERVALS * s->interval, HOLD_MIN,
      HOLD_MAX);
}

static void
map_rect (MLRect *rect, const MLFrameMeta *f, const MLTileRect *t)
{
  gfloat sx = f->pipeline_width ? (gfloat) t->w / f->pipeline_width : 1.0f;
  gfloat sy = f->pipeline_height ? (gfloat) t->h / f->pipeline_height : 1.0f;

  rect->left = t->x + rect->left * sx;
  rect->top = t->y + rect->top * sy;
  rect->width *= sx;
  rect->height *= sy;
}

static GstCaps *
gst_ml_tiler_transform_caps (GstBaseTransform *trans,
    GstPadDirection direction, GstCaps *caps, GstCaps *filter)
{
  GstMLTiler *self = GST_ML_TILER (trans);
  GstCaps *out = gst_caps_new_empty ();
  guint w, h;

  GST_OBJECT_LOCK (self);
  w = self->width;
  h = self->height;
  GST_OBJECT_UNLOCK (self);

  for (guint i = 0; i < gst_caps_get_size (caps); i++) {
    GstStructure *s = gst_structure_copy (gst_caps_get_structure (caps, i));

    if (direction == GST_PAD_SINK) {
      gst_structure_set (s, "format", G_TYPE_STRING, "BGRA",
          "width", G_TYPE_INT, (gint) w, "height", G_TYPE_INT, (gint) h,
          "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
    } else {
      GValue formats = G_VALUE_INIT, v = G_VALUE_INIT;
      g_value_init (&formats, GST_TYPE_LIST);
      g_value_init (&v, G_TYPE_STRING);
      g_value_set_static_string (&v, "NV12");
      gst_value_list_append_value (&formats, &v);
      g_value_set_static_string (&v, "BGRA");
      gst_value_list_append_value (&formats, &v);
      gst_structure_set_value (s, "format", &formats);
      g_value_unset (&v);
      g_value_unset (&formats);
      gst_structure_set (s, "width", GST_TYPE_INT_RANGE, 1, G_MAXINT,
          "height", GST_TYPE_INT_RANGE, 1, G_MAXINT, NULL);
      gst_structure_remove_field (s, "pixel-aspect-ratio");
    }
    gst_caps_append_structure_full (out, s,
        gst_caps_features_new (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, NULL));
  }

  if (filter) {
    GstCaps *tmp = gst_caps_intersect_full (filter, out,
        GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (out);
    out = tmp;
  }
  return out;
}

static gboolean
gst_ml_tiler_set_caps (GstBaseTransform *trans, GstCaps *incaps,
    GstCaps *outcaps)
{
  GstMLTiler *self = GST_ML_TILER (trans);
  GstVideoInfo out;

  (void) incaps;
  if (!gst_video_info_from_caps (&out, outcaps))
    return FALSE;

  if (!self->renderer) {
    NSString *err = nil;
    MLTilerRenderer *r = [[MLTilerRenderer alloc] initWithError:&err];
    if (!r) {
      GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL),
          ("Metal init failed: %s", err.UTF8String));
      return FALSE;
    }
    self->renderer = (void *) CFBridgingRetain (r);
  }

  g_clear_pointer (&self->pool, ml_pixel_buffer_pool_unref);
  self->pool = ml_pixel_buffer_pool_new (GST_VIDEO_INFO_WIDTH (&out),
      GST_VIDEO_INFO_HEIGHT (&out), GST_VIDEO_FORMAT_BGRA, 4);
  return self->pool != NULL;
}

static GstFlowReturn
gst_ml_tiler_prepare_output_buffer (GstBaseTransform *trans,
    GstBuffer *inbuf, GstBuffer **outbuf)
{
  GstMLTiler *self = GST_ML_TILER (trans);
  GstMemory *mem;

  if (!self->pool)
    return GST_FLOW_NOT_NEGOTIATED;
  mem = ml_pixel_buffer_pool_acquire (self->pool);
  if (!mem)
    return GST_FLOW_ERROR;

  *outbuf = gst_buffer_new ();
  gst_buffer_append_memory (*outbuf, mem);
  /* META: deep-copies MLBatchMeta; transform() then remaps it. */
  gst_buffer_copy_into (*outbuf, inbuf, GST_BUFFER_COPY_FLAGS |
      GST_BUFFER_COPY_TIMESTAMPS | GST_BUFFER_COPY_META, 0, -1);
  return GST_FLOW_OK;
}

static GstFlowReturn
gst_ml_tiler_transform (GstBaseTransform *trans, GstBuffer *inbuf,
    GstBuffer *outbuf)
{
  GstMLTiler *self = GST_ML_TILER (trans);
  MLBatchMeta *in_batch = ml_buffer_get_batch_meta (inbuf);
  MLBatchMeta *out_batch = ml_buffer_get_batch_meta (outbuf);
  guint max = ML_MAX_BATCH_SIZE + g_hash_table_size (self->sources);
  CVPixelBufferRef *inputs = g_newa (CVPixelBufferRef, max);
  MLTileRect *tiles = g_newa (MLTileRect, max);
  NSUInteger n = 0;
  Layout layout;
  GHashTableIter it;
  MLTilerSource *s;
  NSString *err = nil;

  /* Grid size: as many tiles as the batch can carry, and never fewer than
   * the highest source seen (sticky across EOS). */
  if (in_batch) {
    guint need = in_batch->max_frames;
    for (guint i = 0; i < ml_batch_meta_get_num_frames (in_batch); i++)
      need = MAX (need, ml_batch_meta_get_frame (in_batch, i)->source_id + 1);
    self->n_sources = MAX (self->n_sources, need);
  } else {
    self->n_sources = MAX (self->n_sources, 1);
  }
  layout = compute_layout (self);

  if (in_batch) {
    for (guint i = 0; i < ml_batch_meta_get_num_frames (in_batch) &&
        n < ML_MAX_BATCH_SIZE; i++) {
      MLFrameMeta *f = ml_batch_meta_get_frame (in_batch, i);
      CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (inbuf, f->batch_id);
      if (!pb)
        continue;
      keep_last_frame (self, inbuf, f);
      if (tile_for_source (&layout, f->source_id, &tiles[n]))
        inputs[n++] = pb;
    }
  } else {
    /* Plain single-frame buffer (no mux upstream): source 0. */
    CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (inbuf, 0);
    if (pb && tile_for_source (&layout, 0, &tiles[0]))
      inputs[n++] = pb;
  }

  /* Sources missing from this batch: their last frame again. Its metadata
   * too (mapped with the rest below), so that boxes stay with the picture. */
  g_hash_table_iter_init (&it, self->sources);
  while (g_hash_table_iter_next (&it, NULL, (gpointer *) &s)) {
    MLFrameMeta *f;

    if (s->in_batch) {
      s->in_batch = FALSE;
      continue;
    }
    if (s->buf && last_frame_expired (s, GST_BUFFER_PTS (inbuf)))
      gst_clear_buffer (&s->buf);
    if (!s->buf)
      continue;
    f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (s->buf), 0);
    if (!tile_for_source (&layout, f->source_id, &tiles[n]))
      continue;
    inputs[n++] = ml_buffer_peek_pixel_buffer (s->buf, 0);
    if (out_batch) {
      guint n_frames = ml_batch_meta_get_num_frames (out_batch);
      if (n_frames < ML_MAX_BATCH_SIZE) {
        /* room for more sources than the batch size */
        out_batch->max_frames = MAX (out_batch->max_frames, n_frames + 1);
        ml_batch_meta_copy_frame (out_batch, f);
      }
    }
  }

  if (![renderer_of (self) renderInputs:inputs tiles:tiles count:n
              output:ml_buffer_peek_pixel_buffer (outbuf, 0) error:&err]) {
    GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL), ("%s", err.UTF8String));
    return GST_FLOW_ERROR;
  }

  /* Remap metadata into the tiled frame. */
  if (out_batch) {
    for (gint i = (gint) ml_batch_meta_get_num_frames (out_batch) - 1; i >= 0;
        i--) {
      MLFrameMeta *f = ml_batch_meta_get_frame (out_batch, i);
      MLTileRect t;
      guint w, h;

      if (!tile_for_source (&layout, f->source_id, &t)) {
        ml_batch_meta_remove_frame (out_batch, f);
        continue;
      }
      for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
        MLObjectMeta *o = ml_frame_meta_get_object (f, k);
        map_rect (&o->rect, f, &t);
        map_rect (&o->detector_rect, f, &t);
      }
      f->batch_id = 0;
      ml_frame_meta_get_picture_size (f, &w, &h);
      ml_frame_meta_set_picture_size (f, w, h);
      f->pipeline_width = layout.width;
      f->pipeline_height = layout.height;
      f->surface_rect = (MLRect) { t.x, t.y, t.w, t.h };
    }
  }

  return GST_FLOW_OK;
}

static gboolean
gst_ml_tiler_start (GstBaseTransform *trans)
{
  GstMLTiler *self = GST_ML_TILER (trans);

  self->n_sources = 0;
  self->sources = g_hash_table_new_full (NULL, NULL, NULL, source_free);
  return TRUE;
}

static gboolean
gst_ml_tiler_stop (GstBaseTransform *trans)
{
  GstMLTiler *self = GST_ML_TILER (trans);

  g_clear_pointer (&self->sources, g_hash_table_unref);
  g_clear_pointer (&self->pool, ml_pixel_buffer_pool_unref);
  if (self->renderer) {
    CFBridgingRelease (self->renderer);
    self->renderer = NULL;
  }
  return TRUE;
}

static void
gst_ml_tiler_set_property (GObject *object, guint prop_id,
    const GValue *value, GParamSpec *pspec)
{
  GstMLTiler *self = GST_ML_TILER (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_ROWS:
      self->rows = g_value_get_uint (value);
      break;
    case PROP_COLUMNS:
      self->columns = g_value_get_uint (value);
      break;
    case PROP_WIDTH:
      self->width = g_value_get_uint (value);
      break;
    case PROP_HEIGHT:
      self->height = g_value_get_uint (value);
      break;
    case PROP_SHOW_SOURCE:
      self->show_source = g_value_get_int (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_tiler_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLTiler *self = GST_ML_TILER (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_ROWS:
      g_value_set_uint (value, self->rows);
      break;
    case PROP_COLUMNS:
      g_value_set_uint (value, self->columns);
      break;
    case PROP_WIDTH:
      g_value_set_uint (value, self->width);
      break;
    case PROP_HEIGHT:
      g_value_set_uint (value, self->height);
      break;
    case PROP_SHOW_SOURCE:
      g_value_set_int (value, self->show_source);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_tiler_finalize (GObject *object)
{
  gst_ml_tiler_stop (GST_BASE_TRANSFORM (object));
  G_OBJECT_CLASS (gst_ml_tiler_parent_class)->finalize (object);
}

static void
gst_ml_tiler_class_init (GstMLTilerClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);
  const GParamFlags ready = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_READY;

  GST_DEBUG_CATEGORY_INIT (gst_ml_tiler_debug, "mltiler", 0,
      "MLStream multi-stream tiler");

  gobject_class->set_property = gst_ml_tiler_set_property;
  gobject_class->get_property = gst_ml_tiler_get_property;
  gobject_class->finalize = gst_ml_tiler_finalize;

  g_object_class_install_property (gobject_class, PROP_ROWS,
      g_param_spec_uint ("rows", "Rows", "Grid rows (0 = auto)", 0, 16,
          DEFAULT_ROWS, ready));
  g_object_class_install_property (gobject_class, PROP_COLUMNS,
      g_param_spec_uint ("columns", "Columns", "Grid columns (0 = auto)", 0,
          16, DEFAULT_COLUMNS, ready));
  g_object_class_install_property (gobject_class, PROP_WIDTH,
      g_param_spec_uint ("width", "Width", "Output width", 16, 8192,
          DEFAULT_WIDTH, ready));
  g_object_class_install_property (gobject_class, PROP_HEIGHT,
      g_param_spec_uint ("height", "Height", "Output height", 16, 8192,
          DEFAULT_HEIGHT, ready));
  g_object_class_install_property (gobject_class, PROP_SHOW_SOURCE,
      g_param_spec_int ("show-source", "Show source",
          "-1 = grid of all sources, N = only source N, full frame", -1,
          ML_MAX_BATCH_SIZE - 1, DEFAULT_SHOW_SOURCE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_PLAYING));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream tiler", "Filter/Effect/Video",
      "Composites a batch into a grid (like nvmultistreamtiler)", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_caps = GST_DEBUG_FUNCPTR (gst_ml_tiler_transform_caps);
  trans_class->set_caps = GST_DEBUG_FUNCPTR (gst_ml_tiler_set_caps);
  trans_class->prepare_output_buffer =
      GST_DEBUG_FUNCPTR (gst_ml_tiler_prepare_output_buffer);
  trans_class->transform = GST_DEBUG_FUNCPTR (gst_ml_tiler_transform);
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_tiler_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_tiler_stop);
}

static void
gst_ml_tiler_init (GstMLTiler *self)
{
  self->rows = DEFAULT_ROWS;
  self->columns = DEFAULT_COLUMNS;
  self->width = DEFAULT_WIDTH;
  self->height = DEFAULT_HEIGHT;
  self->show_source = DEFAULT_SHOW_SOURCE;
}
