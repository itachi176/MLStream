#ifndef __GST_ML_STREAMMUX_H__
#define __GST_ML_STREAMMUX_H__

#include <VideoToolbox/VideoToolbox.h>
#include <gst/base/gstaggregator.h>
#include <gst/video/video.h>
#include <mlstream/mlpixelbuffermemory.h>

G_BEGIN_DECLS

/* Sink pad: one per input stream. */
#define GST_TYPE_ML_STREAMMUX_PAD (gst_ml_streammux_pad_get_type ())
G_DECLARE_FINAL_TYPE (GstMLStreamMuxPad, gst_ml_streammux_pad, GST,
    ML_STREAMMUX_PAD, GstAggregatorPad)

struct _GstMLStreamMuxPad {
  GstAggregatorPad parent;

  guint pad_index;              /* N of sink_N */
  GstVideoInfo info;
  gboolean have_info;
  gint64 frame_num;             /* next frame number for this source */

  /* Scaling runs in this pad's streaming thread (buffer probe), so N streams
   * scale in parallel. VTPixelTransferSession is not thread-safe: one per
   * pad, guarded by transfer_lock (aggregate() may convert a frame that was
   * queued before negotiation while the probe converts the next one). */
  GMutex transfer_lock;
  VTPixelTransferSessionRef transfer;
};

#define GST_TYPE_ML_STREAMMUX (gst_ml_streammux_get_type ())
G_DECLARE_FINAL_TYPE (GstMLStreamMux, gst_ml_streammux, GST, ML_STREAMMUX,
    GstAggregator)

struct _GstMLStreamMux {
  GstAggregator parent;

  /* properties */
  guint batch_size;             /* 0 = number of sink pads */
  guint width;
  guint height;
  gboolean enable_padding;
  gint64 batched_push_timeout;  /* microseconds, live sources only */
  gboolean sync_inputs;         /* time-slot batching (see .c) */

  /* negotiated output; protected by the object lock (read from every
   * sink pad thread) */
  GstVideoFormat out_format;
  MLPixelBufferPool *pool;

  /* state (aggregate thread) */
  guint rr_start;               /* round-robin start when pads > batch */
  GstClockTime last_pts;
};

G_END_DECLS

#endif /* __GST_ML_STREAMMUX_H__ */
