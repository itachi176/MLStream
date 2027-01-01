#ifndef __GST_ML_URI_SRC_BIN_H__
#define __GST_ML_URI_SRC_BIN_H__

#include <gst/gst.h>

#include "mlclockdrift.h"

G_BEGIN_DECLS

#define GST_TYPE_ML_URI_SRC_BIN (gst_ml_uri_src_bin_get_type ())
G_DECLARE_FINAL_TYPE (GstMLUriSrcBin, gst_ml_uri_src_bin, GST,
    ML_URI_SRC_BIN, GstBin)

struct _GstMLUriSrcBin {
  GstBin parent;

  /* properties (lock) */
  gchar *uri;
  gchar *shown_uri;             /* the same without the password: for logs
                                 * and messages, never self->uri */
  guint reconnect_interval;     /* s, 0 = never reconnect */
  gint reconnect_attempts;      /* -1 = forever */
  guint data_timeout;           /* s without frames before reconnecting */
  guint latency;                /* ms, RTSP jitterbuffer */
  gchar *rtsp_protocols;        /* rtspsrc "protocols", e.g. "tcp" */

  /* children */
  GstElement *source;           /* urisourcebin, rebuilt on reconnect */
  GList *extras;                /* parser/fakesinks added per connection */
  GstElement *dec;              /* mldec, persistent */

  /* reconnect machinery */
  GMutex lock;
  GCond cond;
  GThread *watchdog;
  gboolean stopping;
  gboolean eos_sent;             /* app sent EOS: finish, never reconnect */
  gboolean reconnect_requested;
  gboolean gave_up;             /* reconnect-attempts exhausted */
  gboolean need_offset;         /* live: no frame yet on this connection */
  gboolean live;
  gint64 last_activity;         /* monotonic us: last frame or (re)connect */
  gint attempts;                /* consecutive, reset on data */
  guint reconnects;             /* total, for stats */

  /* what to say when no pictures come (lock) */
  const gchar *why;             /* code: camera-offline, ...-password, ... */
  gchar *why_text;
  gchar *other_video;           /* live: a stream we cannot decode, "JPEG" */
  GstStreamCollection *streams; /* not live: what is in the file, as long as
                                 * none of it has come to the decoder */
  gint64 streams_time;

  /* live: camera timestamps -> running time (lock) */
  GstCaps *arrival_ref;         /* marks our arrival time on RTP packets */
  GstClockTime arrival;         /* last packet given to the decoder: when it
                                 * came in from the network (clock time) */
  gint64 offset;                /* of this connection, set on the src pad */
  MLClockDrift drift;
};

G_END_DECLS

#endif /* __GST_ML_URI_SRC_BIN_H__ */
