/*
 * Linked into test_mldec: takes the VideoToolbox session away from the
 * decoder, as macOS does when its decoder service restarts. dyld puts
 * lossy_decode () in place of the system's function in the whole process,
 * the plugin included.
 */
#include <VideoToolbox/VideoToolbox.h>
#include <stdatomic.h>

void vt_lose_session_after (int frames);

static _Atomic int left = -1;   /* -1: leave the sessions alone */
static VTDecompressionSessionRef lost;

/* The session that decodes this many more frames is unusable from then on.
 * New ones work. */
void
vt_lose_session_after (int frames)
{
  left = frames;
}

static OSStatus
lossy_decode (VTDecompressionSessionRef session, CMSampleBufferRef sample,
    VTDecodeFrameFlags flags, void *frame, VTDecodeInfoFlags *info)
{
  if (left >= 0 && left-- == 0)
    lost = (VTDecompressionSessionRef) CFRetain (session);
  if (session == lost)
    return kVTInvalidSessionErr;
  return VTDecompressionSessionDecodeFrame (session, sample, flags, frame,
      info);
}

__attribute__ ((used, section ("__DATA,__interpose")))
static const struct
{
  const void *replacement, *original;
} interpose = {
  (const void *) lossy_decode,
  (const void *) VTDecompressionSessionDecodeFrame
};
