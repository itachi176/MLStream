/*
 * YCbCr -> RGB coefficients for a pixel buffer, shared by the Metal
 * shaders (mltiler, mlinfer preprocessing).
 */
#ifndef __ML_COLOR_H__
#define __ML_COLOR_H__

#include <CoreVideo/CoreVideo.h>

/* rgb = M * (ycc - offset), ycc = normalized (Y, Cb, Cr) samples.
 * BT.709 unless the buffer is tagged BT.601; video or full range from the
 * pixel format. */
static inline void
ml_ycbcr_coefficients (CVPixelBufferRef pb, float m[3][3], float offset[3])
{
  OSType fmt = CVPixelBufferGetPixelFormatType (pb);
  int full = fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
  CFTypeRef tag = CVBufferCopyAttachment (pb, kCVImageBufferYCbCrMatrixKey,
      NULL);
  int bt601 = tag && CFEqual (tag, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
  float kr, kb, kg, ys, cs;

  if (tag)
    CFRelease (tag);

  kr = bt601 ? 0.299f : 0.2126f;
  kb = bt601 ? 0.114f : 0.0722f;
  kg = 1.0f - kr - kb;
  ys = full ? 1.0f : 255.0f / 219.0f;
  cs = full ? 1.0f : 255.0f / 224.0f;

  offset[0] = full ? 0.0f : 16.0f / 255.0f;
  offset[1] = offset[2] = 128.0f / 255.0f;

  m[0][0] = ys; m[0][1] = 0.0f;                        m[0][2] = cs * 2.0f * (1.0f - kr);
  m[1][0] = ys; m[1][1] = -cs * 2.0f * (1.0f - kb) * kb / kg;
                m[1][2] = -cs * 2.0f * (1.0f - kr) * kr / kg;
  m[2][0] = ys; m[2][1] = cs * 2.0f * (1.0f - kb);     m[2][2] = 0.0f;
}

#endif /* __ML_COLOR_H__ */
