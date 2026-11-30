/*
 * Metal letterbox/stretch for model inputs. One compute dispatch per frame:
 * for each output pixel, map back through MLNetworkInfo (pad, scale, ROI);
 * outside the ROI -> grey, inside -> bilinear sample + YCbCr->RGB.
 */
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <simd/simd.h>

#include "mlpreprocess.h"
#include "mlcolor.h"

#include <gst/gst.h>

/* Must match `Params` in the shader. */
typedef struct {
  simd_float4 m0, m1, m2;       /* YCbCr -> RGB rows */
  simd_float4 offset;
  simd_float4 map;              /* pad_x, pad_y, 1/scale_x, 1/scale_y */
  simd_float4 roi;              /* left, top, width, height (src px) */
  simd_float4 src_size;         /* w, h, -, - */
  simd_float4 pad;              /* grey rgb, - */
} MLPreParams;

static NSString *const kShader = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Params { float4 m0, m1, m2, offset, map, roi, src_size, pad; };\n"
    "constexpr sampler s(coord::normalized, filter::linear,\n"
    "                    address::clamp_to_edge);\n"
    "static inline bool to_src(uint2 gid, constant Params &p, thread float2 &c) {\n"
    "  float2 m = (float2(gid) + 0.5 - p.map.xy) * p.map.zw;  // ROI px\n"
    "  if (m.x < 0 || m.y < 0 || m.x >= p.roi.z || m.y >= p.roi.w) return false;\n"
    "  c = (m + p.roi.xy) / p.src_size.xy;\n"
    "  return true;\n"
    "}\n"
    "kernel void pre_nv12(texture2d<float, access::sample> y [[texture(0)]],\n"
    "                     texture2d<float, access::sample> uv [[texture(1)]],\n"
    "                     texture2d<float, access::write> out [[texture(2)]],\n"
    "                     constant Params &p [[buffer(0)]],\n"
    "                     uint2 gid [[thread_position_in_grid]]) {\n"
    "  if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;\n"
    "  float2 c;\n"
    "  if (!to_src(gid, p, c)) { out.write(float4(p.pad.rgb, 1), gid); return; }\n"
    "  float3 ycc = float3(y.sample(s, c).r, uv.sample(s, c).rg) - p.offset.xyz;\n"
    "  float3 rgb = float3(dot(p.m0.xyz, ycc), dot(p.m1.xyz, ycc), dot(p.m2.xyz, ycc));\n"
    "  out.write(float4(saturate(rgb), 1), gid);\n"
    "}\n"
    "kernel void pre_bgra(texture2d<float, access::sample> src [[texture(0)]],\n"
    "                     texture2d<float, access::write> out [[texture(2)]],\n"
    "                     constant Params &p [[buffer(0)]],\n"
    "                     uint2 gid [[thread_position_in_grid]]) {\n"
    "  if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;\n"
    "  float2 c;\n"
    "  if (!to_src(gid, p, c)) { out.write(float4(p.pad.rgb, 1), gid); return; }\n"
    "  out.write(float4(src.sample(s, c).rgb, 1), gid);\n"
    "}\n";

struct _MLPreprocessor {
  void *device;                 /* id<MTLDevice>, +1 */
  void *queue;                  /* id<MTLCommandQueue>, +1 */
  void *nv12;                   /* id<MTLComputePipelineState>, +1 */
  void *bgra;
  CVMetalTextureCacheRef cache;
  GMutex cache_lock;            /* texture creation is serialised */
};

#define OBJ(p) ((__bridge id) (p))

static void
set_err (GError **error, NSString *msg)
{
  g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED, "%s",
      msg.UTF8String);
}

MLPreprocessor *
ml_preprocessor_new (GError **error)
{
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice ();
    NSError *e = nil;

    if (!dev) {
      set_err (error, @"no Metal device");
      return NULL;
    }
    id<MTLLibrary> lib = [dev newLibraryWithSource:kShader options:nil
                                             error:&e];
    if (!lib) {
      set_err (error, [NSString stringWithFormat:@"preprocess shader: %@", e]);
      return NULL;
    }
    id<MTLComputePipelineState> nv12 = [dev newComputePipelineStateWithFunction:
        [lib newFunctionWithName:@"pre_nv12"] error:&e];
    id<MTLComputePipelineState> bgra = [dev newComputePipelineStateWithFunction:
        [lib newFunctionWithName:@"pre_bgra"] error:&e];
    if (!nv12 || !bgra) {
      set_err (error, [NSString stringWithFormat:@"preprocess pipeline: %@", e]);
      return NULL;
    }

    MLPreprocessor *p = g_new0 (MLPreprocessor, 1);
    if (CVMetalTextureCacheCreate (kCFAllocatorDefault, NULL, dev, NULL,
            &p->cache) != kCVReturnSuccess) {
      g_free (p);
      set_err (error, @"CVMetalTextureCacheCreate failed");
      return NULL;
    }
    p->device = (void *) CFBridgingRetain (dev);
    p->queue = (void *) CFBridgingRetain ([dev newCommandQueue]);
    p->nv12 = (void *) CFBridgingRetain (nv12);
    p->bgra = (void *) CFBridgingRetain (bgra);
    g_mutex_init (&p->cache_lock);
    return p;
  }
}

void
ml_preprocessor_free (MLPreprocessor *p)
{
  if (!p)
    return;
  CFBridgingRelease (p->bgra);
  CFBridgingRelease (p->nv12);
  CFBridgingRelease (p->queue);
  CFBridgingRelease (p->device);
  if (p->cache)
    CFRelease (p->cache);
  g_mutex_clear (&p->cache_lock);
  g_free (p);
}

static id<MTLTexture>
plane_texture (MLPreprocessor *p, CVPixelBufferRef pb, size_t plane,
    MTLPixelFormat fmt, BOOL write, NSMutableArray *holder)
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
  CVReturn r;

  g_mutex_lock (&p->cache_lock);
  r = CVMetalTextureCacheCreateTextureFromImage (kCFAllocatorDefault, p->cache,
      pb, (__bridge CFDictionaryRef) attrs, fmt, w, h, plane, &tex);
  g_mutex_unlock (&p->cache_lock);
  if (r != kCVReturnSuccess || !tex)
    return nil;
  [holder addObject:(__bridge_transfer id) tex];
  return CVMetalTextureGetTexture (tex);
}

gboolean
ml_preprocessor_run (MLPreprocessor *p, CVPixelBufferRef src,
    CVPixelBufferRef dst, const MLNetworkInfo *net, guint8 pad,
    GError **error)
{
  @autoreleasepool {
    NSMutableArray *holder = [NSMutableArray array];
    OSType fmt = CVPixelBufferGetPixelFormatType (src);
    id<MTLComputePipelineState> pso;
    MLPreParams prm = { 0 };
    float m[3][3], off[3];
    float g = pad / 255.0f;

    id<MTLTexture> out = plane_texture (p, dst, 0, MTLPixelFormatBGRA8Unorm,
        YES, holder);
    if (!out) {
      set_err (error, @"cannot wrap model input as texture");
      return FALSE;
    }

    prm.map = simd_make_float4 (net->pad_x, net->pad_y, 1.0f / net->scale_x,
        1.0f / net->scale_y);
    prm.roi = simd_make_float4 (net->roi.left, net->roi.top, net->roi.width,
        net->roi.height);
    prm.src_size = simd_make_float4 (CVPixelBufferGetWidth (src),
        CVPixelBufferGetHeight (src), 0, 0);
    prm.pad = simd_make_float4 (g, g, g, 1);

    id<MTLCommandBuffer> cb = [OBJ (p->queue) commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setTexture:out atIndex:2];

    if (fmt == kCVPixelFormatType_32BGRA) {
      id<MTLTexture> t = plane_texture (p, src, 0, MTLPixelFormatBGRA8Unorm,
          NO, holder);
      if (!t) {
        [enc endEncoding];
        set_err (error, @"cannot wrap frame as texture");
        return FALSE;
      }
      [enc setTexture:t atIndex:0];
      pso = OBJ (p->bgra);
    } else if (fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
      id<MTLTexture> y = plane_texture (p, src, 0, MTLPixelFormatR8Unorm, NO,
          holder);
      id<MTLTexture> uv = plane_texture (p, src, 1, MTLPixelFormatRG8Unorm, NO,
          holder);
      if (!y || !uv) {
        [enc endEncoding];
        set_err (error, @"cannot wrap frame planes as textures");
        return FALSE;
      }
      ml_ycbcr_coefficients (src, m, off);
      prm.m0 = simd_make_float4 (m[0][0], m[0][1], m[0][2], 0);
      prm.m1 = simd_make_float4 (m[1][0], m[1][1], m[1][2], 0);
      prm.m2 = simd_make_float4 (m[2][0], m[2][1], m[2][2], 0);
      prm.offset = simd_make_float4 (off[0], off[1], off[2], 0);
      [enc setTexture:y atIndex:0];
      [enc setTexture:uv atIndex:1];
      pso = OBJ (p->nv12);
    } else {
      [enc endEncoding];
      set_err (error, @"unsupported frame format (NV12/BGRA only)");
      return FALSE;
    }

    NSUInteger tw = pso.threadExecutionWidth;
    NSUInteger th = MAX (pso.maxTotalThreadsPerThreadgroup / tw, 1);
    [enc setComputePipelineState:pso];
    [enc setBytes:&prm length:sizeof (prm) atIndex:0];
    [enc dispatchThreads:MTLSizeMake (out.width, out.height, 1)
        threadsPerThreadgroup:MTLSizeMake (tw, MIN (th, 16), 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];

    g_mutex_lock (&p->cache_lock);
    CVMetalTextureCacheFlush (p->cache, 0);
    g_mutex_unlock (&p->cache_lock);

    if (cb.status != MTLCommandBufferStatusCompleted) {
      set_err (error, [NSString stringWithFormat:@"GPU error: %@", cb.error]);
      return FALSE;
    }
    return TRUE;
  }
}
