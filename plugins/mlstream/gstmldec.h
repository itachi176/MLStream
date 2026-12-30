#ifndef __GST_ML_DEC_H__
#define __GST_ML_DEC_H__

#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <gst/video/gstvideodecoder.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_DEC (gst_ml_dec_get_type ())
G_DECLARE_FINAL_TYPE (GstMLDec, gst_ml_dec, GST, ML_DEC, GstVideoDecoder)

struct _GstMLDec {
  GstVideoDecoder parent;

  GstVideoCodecState *input_state;
  CMVideoFormatDescriptionRef format_desc;
  VTDecompressionSessionRef session;
  GstVideoFormat out_format;

  /* Filled by the VideoToolbox output callback (any thread), drained on the
   * streaming thread. Items are MLDecOutput*. */
  GMutex out_lock;
  GQueue out_queue;

  /* Streaming thread only: decoded frames waiting for presentation order,
   * sorted by PTS (MLDecOutput*), and the DTS of the last submitted frame. */
  GQueue reorder_queue;
  GstClockTime last_dts;
  gboolean session_lost;        /* VideoToolbox dropped it: need a new one */
  /* Without DTS (RTP): frames to hold back, from the SPS. */
  guint reorder_depth;

  /* properties */
  gboolean require_hardware;
};

G_END_DECLS

#endif /* __GST_ML_DEC_H__ */
