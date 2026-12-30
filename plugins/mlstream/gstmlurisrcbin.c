/*
 * mlurisrcbin: URI source + hardware decode with RTSP reconnection
 * (MLStream's nvurisrcbin).
 *
 *   mlurisrcbin uri=rtsp://cam/stream ! m.sink_0
 *   mlurisrcbin uri=file:///videos/a.mp4 ! m.sink_1
 *
 *   [rebuilt on reconnect]   rtsp://   rtspsrc -> rtph26Xdepay -> h26Xparse
 *                            others    urisourcebin parse-streams -> h26Xparse
 *   [persistent]             mldec -> ghost "src" (MLPixelBuffer)
 *
 * RTSP uses rtspsrc directly (like nvurisrcbin): a re-created urisourcebin
 * in the same process was seen to push EOS ~40 ms after reconnecting, and
 * the explicit chain gives direct control over rtspsrc (latency,
 * buffer-mode).
 *
 * urisourcebin (with parse-streams: internal parsebin + multiqueue) picks
 * the right source, demuxer, depayloader and parser for any URI; the first
 * H.264/HEVC video stream goes to mldec, other streams (audio...) are
 * discarded. (A bare parsebin deadlocks on interleaved files: it blocks all
 * pads until every stream is typed, and the demuxer thread stalls on the
 * blocked audio pad.)
 *
 * Live URIs (rtsp://...) are reconnected, keeping the src pad and the
 * downstream links, when:
 *   - a child posts an ERROR (network, server gone) -> swallowed here, so
 *     the rest of the pipeline keeps running;
 *   - the stream sends EOS (camera/server ended);
 *   - no frame arrived for data-timeout seconds.
 * An EOS sent by the application (gst_element_send_event on the pipeline,
 * gst-launch -e) ends a live source for good: it is pushed into the decoder
 * (which drains its reorder queue), let out of the bin, and every later
 * reconnect trigger is ignored, so the pipeline can finish cleanly.
 * Each reconnect waits reconnect-interval s and posts an element message
 *   ml-source-reconnect, uri=(string), attempt=(int)
 * After reconnect-attempts consecutive failures an ERROR is posted.
 * Files (non-live) behave like a normal source: EOS and errors pass through.
 */
#include "gstmlurisrcbin.h"

#include <mlstream/mlpixelbuffermemory.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_uri_src_bin_debug);
#define GST_CAT_DEFAULT gst_ml_uri_src_bin_debug

enum {
  PROP_0,
  PROP_URI,
  PROP_RECONNECT_INTERVAL,
  PROP_RECONNECT_ATTEMPTS,
  PROP_DATA_TIMEOUT,
  PROP_LATENCY,
  PROP_RTSP_PROTOCOLS,
};

#define DEFAULT_RECONNECT_INTERVAL 5
#define DEFAULT_RECONNECT_ATTEMPTS -1
#define DEFAULT_DATA_TIMEOUT 5
#define DEFAULT_LATENCY 200
#define DEFAULT_RTSP_PROTOCOLS "tcp+udp-mcast+udp"
#define WATCHDOG_PERIOD_US (250 * G_TIME_SPAN_MILLISECOND)

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "{ NV12, BGRA }")));

G_DEFINE_TYPE (GstMLUriSrcBin, gst_ml_uri_src_bin, GST_TYPE_BIN);

static gboolean
uri_is_live (const gchar *uri)
{
  return uri && (g_str_has_prefix (uri, "rtsp://") ||
      g_str_has_prefix (uri, "rtsps://") || g_str_has_prefix (uri, "rtspt://"));
}

static gboolean
reconnect_enabled (GstMLUriSrcBin *self)
{
  return self->live && self->reconnect_interval > 0;
}

/* ------------------------------------------------------------------------ */
/* Source part (urisourcebin + parsebin)                                    */
/* ------------------------------------------------------------------------ */

/* Streams we don't decode still need a sink, or the source errors with
 * not-linked. */
static void
add_extra (GstMLUriSrcBin *self, GstElement *e)
{
  gst_bin_add (GST_BIN (self), e);
  g_mutex_lock (&self->lock);
  self->extras = g_list_prepend (self->extras, gst_object_ref (e));
  g_mutex_unlock (&self->lock);
}

static void
link_to_fakesink (GstMLUriSrcBin *self, GstPad *pad)
{
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstPad *sinkpad;

  g_object_set (sink, "sync", FALSE, "async", FALSE, NULL);
  /* a sink child would make the pipeline wait for this bin's EOS, which a
   * discarded stream (audio...) never gets when the application ends us */
  GST_OBJECT_FLAG_UNSET (sink, GST_ELEMENT_FLAG_SINK);
  add_extra (self, sink);
  sinkpad = gst_element_get_static_pad (sink, "sink");
  gst_pad_link (pad, sinkpad);
  gst_object_unref (sinkpad);
  gst_element_sync_state_with_parent (sink);
}

static gboolean
caps_are_video (GstCaps *caps, gboolean coded_only)
{
  GstStructure *s;
  const gchar *name, *media;

  if (!caps || gst_caps_is_empty (caps) || gst_caps_is_any (caps))
    return !coded_only;         /* unknown yet (file byte stream): accept */
  s = gst_caps_get_structure (caps, 0);
  name = gst_structure_get_name (s);
  if (coded_only)
    return g_str_equal (name, "video/x-h264") ||
        g_str_equal (name, "video/x-h265");
  if (g_str_equal (name, "application/x-rtp")) {
    media = gst_structure_get_string (s, "media");
    return g_strcmp0 (media, "video") == 0;
  }
  return !g_str_has_prefix (name, "audio/") &&
      !g_str_has_prefix (name, "text/") &&
      !g_str_has_prefix (name, "subpicture/");
}

/* source pad -> h26Xparse -> mldec. The parser converts whatever the
 * source produces (byte-stream, avc3, hev1...) to the avc/hvc1 that mldec
 * needs. */
static gboolean
link_video (GstMLUriSrcBin *self, GstPad *pad, const gchar *media)
{
  const gchar *factory = g_str_equal (media, "video/x-h265") ? "h265parse" :
      "h264parse";
  GstElement *parser = gst_element_factory_make (factory, NULL);
  GstPad *psink, *psrc, *decsink;
  gboolean ok;

  if (!parser)
    return FALSE;
  add_extra (self, parser);
  psink = gst_element_get_static_pad (parser, "sink");
  psrc = gst_element_get_static_pad (parser, "src");
  decsink = gst_element_get_static_pad (self->dec, "sink");
  ok = gst_pad_link (pad, psink) == GST_PAD_LINK_OK &&
      gst_pad_link (psrc, decsink) == GST_PAD_LINK_OK;
  gst_object_unref (psink);
  gst_object_unref (psrc);
  gst_object_unref (decsink);
  if (ok)
    gst_element_sync_state_with_parent (parser);
  return ok;
}

/* rtspsrc pad (application/x-rtp): video H.264/H.265 -> depay -> parse. */
static void
on_rtsp_pad (GstElement *src, GstPad *pad, GstMLUriSrcBin *self)
{
  GstCaps *caps = gst_pad_get_current_caps (pad);
  GstPad *decsink = gst_element_get_static_pad (self->dec, "sink");
  const gchar *enc = NULL, *media = NULL;
  gboolean linked = FALSE;

  if (!caps)
    caps = gst_pad_query_caps (pad, NULL);
  if (caps && gst_caps_get_size (caps) > 0) {
    GstStructure *st = gst_caps_get_structure (caps, 0);
    media = gst_structure_get_string (st, "media");
    enc = gst_structure_get_string (st, "encoding-name");
  }

  if (g_strcmp0 (media, "video") == 0 && enc &&
      (g_ascii_strcasecmp (enc, "H264") == 0 ||
          g_ascii_strcasecmp (enc, "H265") == 0) && !gst_pad_is_linked (decsink)) {
    gboolean h265 = g_ascii_strcasecmp (enc, "H265") == 0;
    GstElement *depay = gst_element_factory_make (h265 ? "rtph265depay" :
        "rtph264depay", NULL);
    if (depay) {
      GstPad *dsink = gst_element_get_static_pad (depay, "sink");
      GstPad *dsrc = gst_element_get_static_pad (depay, "src");
      add_extra (self, depay);
      linked = gst_pad_link (pad, dsink) == GST_PAD_LINK_OK &&
          link_video (self, dsrc, h265 ? "video/x-h265" : "video/x-h264");
      if (linked)
        gst_element_sync_state_with_parent (depay);
      gst_object_unref (dsink);
      gst_object_unref (dsrc);
    }
  }
  if (!linked) {
    GST_INFO_OBJECT (self, "discarding RTSP stream %" GST_PTR_FORMAT, caps);
    link_to_fakesink (self, pad);
  }

  gst_object_unref (decsink);
  if (caps)
    gst_caps_unref (caps);
}

static void
on_source_pad (GstElement *src, GstPad *pad, GstMLUriSrcBin *self)
{
  GstCaps *caps = gst_pad_get_current_caps (pad);
  GstPad *decsink = gst_element_get_static_pad (self->dec, "sink");
  gboolean linked = FALSE;

  if (!caps)
    caps = gst_pad_query_caps (pad, NULL);

  if (caps_are_video (caps, TRUE) && !gst_pad_is_linked (decsink))
    linked = link_video (self, pad,
        gst_structure_get_name (gst_caps_get_structure (caps, 0)));
  if (!linked) {
    GST_INFO_OBJECT (self, "discarding stream %" GST_PTR_FORMAT, caps);
    link_to_fakesink (self, pad);
  }

  gst_object_unref (decsink);
  if (caps)
    gst_caps_unref (caps);
}

static void
on_source_setup (GstElement *urisrc, GstElement *source, GstMLUriSrcBin *self)
{
  GObjectClass *k = G_OBJECT_GET_CLASS (source);

  if (g_object_class_find_property (k, "latency"))
    g_object_set (source, "latency", self->latency, NULL);
  /* rtspsrc: timestamps straight from RTP (buffer-mode=none). The default
   * "slave" mode re-derives PTS from packet arrival and jitters them by
   * 10-20 ms, enough to put B-frames out of order. */
  if (g_object_class_find_property (k, "buffer-mode"))
    gst_util_set_object_arg (G_OBJECT (source), "buffer-mode", "none");
}

static gboolean
build_source (GstMLUriSrcBin *self)
{
  GstElement *src;

  if (self->live) {
    src = gst_element_factory_make ("rtspsrc", NULL);
    if (src) {
      g_object_set (src, "location", self->uri, "latency", self->latency,
          NULL);
      /* timestamps straight from RTP (see on_source_setup) */
      gst_util_set_object_arg (G_OBJECT (src), "buffer-mode", "none");
      if (self->rtsp_protocols)
        gst_util_set_object_arg (G_OBJECT (src), "protocols",
            self->rtsp_protocols);
      /* rtspsrc retries over TCP when UDP stays silent for its timeout (5 s
       * by default, like data-timeout): do it well before the watchdog
       * drops the connection */
      if (self->data_timeout > 0)
        g_object_set (src, "timeout",
            (guint64) self->data_timeout * G_USEC_PER_SEC / 2, NULL);
      g_signal_connect (src, "pad-added", G_CALLBACK (on_rtsp_pad), self);
    }
  } else {
    src = gst_element_factory_make ("urisourcebin", NULL);
    if (src) {
      g_object_set (src, "uri", self->uri, "parse-streams", TRUE, NULL);
      g_signal_connect (src, "pad-added", G_CALLBACK (on_source_pad), self);
      g_signal_connect (src, "source-setup", G_CALLBACK (on_source_setup),
          self);
    }
  }
  if (!src) {
    GST_ELEMENT_ERROR (self, CORE, MISSING_PLUGIN, (NULL),
        ("%s not available", self->live ? "rtspsrc" : "urisourcebin"));
    return FALSE;
  }

  g_mutex_lock (&self->lock);
  self->source = gst_object_ref (src);
  g_mutex_unlock (&self->lock);

  gst_bin_add (GST_BIN (self), src);
  return TRUE;
}

/* Remove the source and the elements added for it (parser, fakesinks). */
static void
teardown_source (GstMLUriSrcBin *self)
{
  GstElement *src;
  GList *extras;

  g_mutex_lock (&self->lock);
  src = self->source;
  self->source = NULL;
  extras = self->extras;
  self->extras = NULL;
  g_mutex_unlock (&self->lock);

  if (src) {
    gst_element_set_state (src, GST_STATE_NULL);
    gst_bin_remove (GST_BIN (self), src);
    gst_object_unref (src);
  }
  for (GList *l = extras; l; l = l->next) {
    gst_element_set_state (l->data, GST_STATE_NULL);
    gst_bin_remove (GST_BIN (self), l->data);
  }
  g_list_free_full (extras, gst_object_unref);

  /* GstBin drops the SOURCE flag when its last source child goes; the
   * pipeline would then skip this bin when sending EOS (or other downstream
   * events) to its sources while a reconnect is pending. */
  GST_OBJECT_LOCK (self);
  GST_OBJECT_FLAG_SET (self, GST_ELEMENT_FLAG_SOURCE);
  GST_OBJECT_UNLOCK (self);
}

/* ------------------------------------------------------------------------ */
/* Reconnect                                                                */
/* ------------------------------------------------------------------------ */

static void
request_reconnect (GstMLUriSrcBin *self, const gchar *why)
{
  g_mutex_lock (&self->lock);
  if (!self->reconnect_requested && !self->stopping && !self->eos_sent &&
      !self->gave_up) {
    GST_WARNING_OBJECT (self, "%s: reconnecting %s", why, self->uri);
    self->reconnect_requested = TRUE;
    g_cond_signal (&self->cond);
  }
  g_mutex_unlock (&self->lock);
}

/* The streaming thread holds the decoder's sink pad while a frame is being
 * decoded or pushed: downstream is busy, the camera is not dead. */
static gboolean
downstream_busy (GstMLUriSrcBin *self)
{
  GstPad *pad = gst_element_get_static_pad (self->dec, "sink");
  gboolean busy = !GST_PAD_STREAM_TRYLOCK (pad);

  if (!busy)
    GST_PAD_STREAM_UNLOCK (pad);
  gst_object_unref (pad);
  return busy;
}

/* Runs on the watchdog thread. */
static void
do_reconnect (GstMLUriSrcBin *self)
{
  gint attempt;
  gint64 until;

  g_mutex_lock (&self->lock);
  attempt = ++self->attempts;
  self->reconnects++;
  g_mutex_unlock (&self->lock);

  if (self->reconnect_attempts >= 0 && attempt > self->reconnect_attempts) {
    g_mutex_lock (&self->lock);
    self->gave_up = TRUE;       /* one ERROR, then the watchdog rests */
    g_mutex_unlock (&self->lock);
    GST_ELEMENT_ERROR (self, RESOURCE, READ,
        ("%s: giving up after %d reconnect attempts", self->uri,
            self->reconnect_attempts), (NULL));
    return;
  }

  gst_element_post_message (GST_ELEMENT (self),
      gst_message_new_element (GST_OBJECT (self),
          gst_structure_new ("ml-source-reconnect", "uri", G_TYPE_STRING,
              self->uri, "attempt", G_TYPE_INT, attempt, NULL)));

  /* Stopping the source waits for its streaming thread: not while that is
   * blocked pushing downstream (with the application stopping meanwhile,
   * both would wait for each other). */
  g_mutex_lock (&self->lock);
  while (!self->stopping && !self->eos_sent && downstream_busy (self))
    g_cond_wait_until (&self->cond, &self->lock,
        g_get_monotonic_time () + WATCHDOG_PERIOD_US);
  if (self->stopping || self->eos_sent) {
    g_mutex_unlock (&self->lock);
    return;
  }
  g_mutex_unlock (&self->lock);

  teardown_source (self);

  /* Wait reconnect-interval (interruptible by stop). */
  g_mutex_lock (&self->lock);
  until = g_get_monotonic_time () + self->reconnect_interval * G_TIME_SPAN_SECOND;
  while (!self->stopping && !self->eos_sent &&
      g_cond_wait_until (&self->cond, &self->lock, until));
  if (self->stopping || self->eos_sent) {
    g_mutex_unlock (&self->lock);
    return;
  }
  self->reconnect_requested = FALSE;    /* drop requests from the old source */
  self->need_offset = TRUE;
  self->last_activity = g_get_monotonic_time ();
  g_mutex_unlock (&self->lock);

  GST_INFO_OBJECT (self, "reconnect attempt %d: %s", attempt, self->uri);
  if (!build_source (self))
    return;

  /* The new source restarts its timestamps at 0 (buffer-mode=none) while
   * the pipeline has been running for a while. Give the source its own
   * time base starting now, so its jitterbuffer behaves as in a fresh
   * pipeline (otherwise it hits the NPT stop of finite streams at once and
   * sends EOS). dec_sink_probe shifts what leaves the bin to the running
   * time of the first frame, so downstream (mux, sync'ed sinks) sees
   * continuous timestamps instead of "late" frames. */
  GstClock *clock = gst_element_get_clock (GST_ELEMENT (self));
  if (clock) {
    GstClockTime now = gst_clock_get_time (clock);

    gst_element_set_start_time (self->source, GST_CLOCK_TIME_NONE);
    gst_element_set_base_time (self->source, now);
    gst_object_unref (clock);
  }
  gst_element_sync_state_with_parent (self->source);
}

static gpointer
watchdog_thread (gpointer data)
{
  GstMLUriSrcBin *self = data;

  g_mutex_lock (&self->lock);
  while (!self->stopping) {
    gint64 now = g_get_monotonic_time ();
    gint64 limit = self->data_timeout * G_TIME_SPAN_SECOND;

    /* the first frame may come only after a try over UDP */
    if (self->need_offset)
      limit += limit / 2;

    if (self->reconnect_requested) {
      self->reconnect_requested = FALSE;
      g_mutex_unlock (&self->lock);
      do_reconnect (self);
      g_mutex_lock (&self->lock);
      continue;
    }

    if (reconnect_enabled (self) && !self->eos_sent && !self->gave_up &&
        self->data_timeout > 0 && GST_STATE (self) == GST_STATE_PLAYING &&
        now - self->last_activity > limit) {
      if (downstream_busy (self)) {
        self->last_activity = now;
        continue;
      }
      GST_WARNING_OBJECT (self, "no data for %u s: reconnecting %s",
          self->data_timeout, self->uri);
      self->reconnect_requested = TRUE;
      continue;
    }

    g_cond_wait_until (&self->cond, &self->lock, now + WATCHDOG_PERIOD_US);
  }
  g_mutex_unlock (&self->lock);
  return NULL;
}

/* Timestamps start at 0 with every connection (buffer-mode=none), however
 * long it took: shift them so the first frame gets the current running time.
 * Otherwise cameras that connect at different times never share a batch and
 * sync'ed sinks take every frame for late. Called with the lock. */
static void
align_first_frame (GstMLUriSrcBin *self, GstPad *pad, GstBuffer *buf)
{
  GstClock *clock = gst_element_get_clock (GST_ELEMENT (self));
  GstEvent *ev = gst_pad_get_sticky_event (pad, GST_EVENT_SEGMENT, 0);
  const GstSegment *seg = NULL;
  GstClockTime rt = GST_CLOCK_TIME_NONE;

  if (ev)
    gst_event_parse_segment (ev, &seg);
  if (seg && seg->format == GST_FORMAT_TIME && GST_BUFFER_PTS_IS_VALID (buf))
    rt = gst_segment_to_running_time (seg, GST_FORMAT_TIME,
        GST_BUFFER_PTS (buf));
  if (clock && GST_CLOCK_TIME_IS_VALID (rt)) {
    GstClockTime now = gst_clock_get_time (clock);
    GstClockTime base = gst_element_get_base_time (GST_ELEMENT (self));
    GstPad *srcpad = gst_element_get_static_pad (GST_ELEMENT (self), "src");
    gint64 offset = now > base + rt ? (gint64) (now - base - rt) : 0;

    gst_pad_set_offset (srcpad, offset);
    GST_INFO_OBJECT (self, "first frame, offset %" GST_TIME_FORMAT,
        GST_TIME_ARGS (offset));
    gst_object_unref (srcpad);
    self->need_offset = FALSE;
  }
  if (ev)
    gst_event_unref (ev);
  if (clock)
    gst_object_unref (clock);
}

/* Frames reset the watchdog. */
static GstPadProbeReturn
dec_sink_probe (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  GstMLUriSrcBin *self = data;

  g_mutex_lock (&self->lock);
  self->last_activity = g_get_monotonic_time ();
  self->attempts = 0;
  if (self->live && self->need_offset)
    align_first_frame (self, pad, GST_PAD_PROBE_INFO_BUFFER (info));
  g_mutex_unlock (&self->lock);
  return GST_PAD_PROBE_OK;
}

/* Upstream LATENCY queries fail while a camera is connecting (or gone);
 * mlstreammux would then wait for it forever and hold back every other
 * camera. Answer for the live source ourselves. */
static gboolean
src_query (GstPad *pad, GstObject *parent, GstQuery *query)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (parent);

  /* also before READY, when self->live is not set yet */
  if (GST_QUERY_TYPE (query) == GST_QUERY_LATENCY && uri_is_live (self->uri)) {
    GstClockTime min = self->latency * GST_MSECOND, inner_min, inner_max;
    GstQuery *inner = gst_query_new_latency ();
    gboolean live;

    if (gst_pad_query_default (pad, parent, inner)) {
      gst_query_parse_latency (inner, &live, &inner_min, &inner_max);
      min = MAX (min, inner_min);
    }
    gst_query_unref (inner);
    gst_query_set_latency (query, TRUE, min, GST_CLOCK_TIME_NONE);
    return TRUE;
  }
  return gst_pad_query_default (pad, parent, query);
}

/* EOS of a live stream means reconnect. It is let through the decoder
 * (which then outputs the frames it holds for reordering, with this
 * connection's timestamps) and swallowed here, at the decoder's output. The
 * next connection's stream-start clears the decoder's EOS state. */
static GstPadProbeReturn
dec_src_probe (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  GstMLUriSrcBin *self = data;
  GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);

  if (GST_EVENT_TYPE (ev) == GST_EVENT_EOS && reconnect_enabled (self) &&
      !g_atomic_int_get (&self->eos_sent)) {
    request_reconnect (self, "stream ended");
    return GST_PAD_PROBE_DROP;
  }
  return GST_PAD_PROBE_OK;
}

/* ------------------------------------------------------------------------ */
/* GstBin / GstElement                                                      */
/* ------------------------------------------------------------------------ */

/* Anything inside the bin except the persistent decoder: the current
 * source, its parser/fakesinks, and also a source being torn down (its
 * pointer is already cleared then, and it often errors while stopping). */
static gboolean
from_source_part (GstMLUriSrcBin *self, GstObject *obj)
{
  if (obj == GST_OBJECT (self))
    return FALSE;
  if (obj == GST_OBJECT (self->dec) ||
      gst_object_has_as_ancestor (obj, GST_OBJECT (self->dec)))
    return FALSE;
  return gst_object_has_as_ancestor (obj, GST_OBJECT (self));
}

static void
gst_ml_uri_src_bin_handle_message (GstBin *bin, GstMessage *msg)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (bin);

  if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR && reconnect_enabled (self)
      && from_source_part (self, GST_MESSAGE_SRC (msg))) {
    GError *err = NULL;
    gst_message_parse_error (msg, &err, NULL);
    request_reconnect (self, err ? err->message : "source error");
    g_clear_error (&err);
    gst_message_unref (msg);
    return;
  }
  GST_BIN_CLASS (gst_ml_uri_src_bin_parent_class)->handle_message (bin, msg);
}

/* Application EOS on a live source: see the header comment. GstBin would
 * forward it to the current source, where it is indistinguishable from the
 * camera ending the stream (and the source may be mid-reconnect). */
static gboolean
gst_ml_uri_src_bin_send_event (GstElement *element, GstEvent *event)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (element);

  if (GST_EVENT_TYPE (event) == GST_EVENT_EOS && reconnect_enabled (self)) {
    GstPad *decsink;
    gboolean ret;

    g_mutex_lock (&self->lock);
    g_atomic_int_set (&self->eos_sent, TRUE);
    self->reconnect_requested = FALSE;
    g_cond_broadcast (&self->cond);
    g_mutex_unlock (&self->lock);

    GST_INFO_OBJECT (self, "EOS from the application: finishing %s",
        self->uri);
    /* Under the decoder's stream lock, so the connection cannot end (or
     * start) in between. Normally the EOS goes into the decoder, which
     * drains its reorder queue and lets it out. If the current connection
     * already ended (reconnect pending), the decoder is drained and both of
     * its pads are EOS (the src probe dropped that EOS, but the pad keeps
     * it as sticky), so the EOS is pushed from the bin's src pad. */
    decsink = gst_element_get_static_pad (self->dec, "sink");
    GST_PAD_STREAM_LOCK (decsink);
    if (GST_PAD_IS_EOS (decsink)) {
      GstPad *srcpad = gst_element_get_static_pad (element, "src");
      ret = gst_pad_push_event (srcpad, event);
      gst_object_unref (srcpad);
    } else {
      ret = gst_pad_send_event (decsink, event);
    }
    GST_PAD_STREAM_UNLOCK (decsink);
    gst_object_unref (decsink);
    return ret;
  }
  return GST_ELEMENT_CLASS (gst_ml_uri_src_bin_parent_class)->send_event
      (element, event);
}

static GstStateChangeReturn
gst_ml_uri_src_bin_change_state (GstElement *element, GstStateChange t)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (element);
  GstStateChangeReturn ret;

  if (t == GST_STATE_CHANGE_NULL_TO_READY) {
    if (!self->uri) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("uri property not set"));
      return GST_STATE_CHANGE_FAILURE;
    }
    self->live = uri_is_live (self->uri);
    self->attempts = 0;
    self->reconnects = 0;
    self->stopping = FALSE;
    self->eos_sent = FALSE;
    self->reconnect_requested = FALSE;
    self->gave_up = FALSE;
    self->need_offset = self->live;
    self->last_activity = g_get_monotonic_time ();
    if (!build_source (self))
      return GST_STATE_CHANGE_FAILURE;
    self->watchdog = g_thread_new ("mlurisrcbin-watchdog", watchdog_thread,
        self);
  }

  ret = GST_ELEMENT_CLASS (gst_ml_uri_src_bin_parent_class)->change_state
      (element, t);

  if (t == GST_STATE_CHANGE_PAUSED_TO_PLAYING) {
    g_mutex_lock (&self->lock);
    self->last_activity = g_get_monotonic_time ();      /* grace period */
    g_mutex_unlock (&self->lock);
  }

  if (t == GST_STATE_CHANGE_READY_TO_NULL) {
    g_mutex_lock (&self->lock);
    self->stopping = TRUE;
    g_cond_broadcast (&self->cond);
    g_mutex_unlock (&self->lock);
    if (self->watchdog) {
      g_thread_join (self->watchdog);
      self->watchdog = NULL;
    }
    teardown_source (self);
  }
  return ret;
}

static void
gst_ml_uri_src_bin_set_property (GObject *object, guint prop_id,
    const GValue *value, GParamSpec *pspec)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (object);

  switch (prop_id) {
    case PROP_URI:
      g_free (self->uri);
      self->uri = g_value_dup_string (value);
      break;
    case PROP_RECONNECT_INTERVAL:
      self->reconnect_interval = g_value_get_uint (value);
      break;
    case PROP_RECONNECT_ATTEMPTS:
      self->reconnect_attempts = g_value_get_int (value);
      break;
    case PROP_DATA_TIMEOUT:
      self->data_timeout = g_value_get_uint (value);
      break;
    case PROP_LATENCY:
      self->latency = g_value_get_uint (value);
      break;
    case PROP_RTSP_PROTOCOLS:
      g_free (self->rtsp_protocols);
      self->rtsp_protocols = g_value_dup_string (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_uri_src_bin_get_property (GObject *object, guint prop_id,
    GValue *value, GParamSpec *pspec)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (object);

  switch (prop_id) {
    case PROP_URI:
      g_value_set_string (value, self->uri);
      break;
    case PROP_RECONNECT_INTERVAL:
      g_value_set_uint (value, self->reconnect_interval);
      break;
    case PROP_RECONNECT_ATTEMPTS:
      g_value_set_int (value, self->reconnect_attempts);
      break;
    case PROP_DATA_TIMEOUT:
      g_value_set_uint (value, self->data_timeout);
      break;
    case PROP_LATENCY:
      g_value_set_uint (value, self->latency);
      break;
    case PROP_RTSP_PROTOCOLS:
      g_value_set_string (value, self->rtsp_protocols);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_uri_src_bin_finalize (GObject *object)
{
  GstMLUriSrcBin *self = GST_ML_URI_SRC_BIN (object);

  g_free (self->uri);
  g_free (self->rtsp_protocols);
  g_mutex_clear (&self->lock);
  g_cond_clear (&self->cond);
  G_OBJECT_CLASS (gst_ml_uri_src_bin_parent_class)->finalize (object);
}

static void
gst_ml_uri_src_bin_class_init (GstMLUriSrcBinClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBinClass *bin_class = GST_BIN_CLASS (klass);
  const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_READY;

  GST_DEBUG_CATEGORY_INIT (gst_ml_uri_src_bin_debug, "mlurisrcbin", 0,
      "MLStream URI source bin");

  gobject_class->set_property = gst_ml_uri_src_bin_set_property;
  gobject_class->get_property = gst_ml_uri_src_bin_get_property;
  gobject_class->finalize = gst_ml_uri_src_bin_finalize;

  g_object_class_install_property (gobject_class, PROP_URI,
      g_param_spec_string ("uri", "URI",
          "file://, rtsp://, http(s):// ... (H.264/HEVC video)", NULL, flags));
  g_object_class_install_property (gobject_class, PROP_RECONNECT_INTERVAL,
      g_param_spec_uint ("reconnect-interval", "Reconnect interval",
          "Live URIs: seconds to wait before reconnecting (0 = never)", 0,
          3600, DEFAULT_RECONNECT_INTERVAL, flags));
  g_object_class_install_property (gobject_class, PROP_RECONNECT_ATTEMPTS,
      g_param_spec_int ("reconnect-attempts", "Reconnect attempts",
          "Consecutive failed reconnects before erroring (-1 = forever)", -1,
          G_MAXINT, DEFAULT_RECONNECT_ATTEMPTS, flags));
  g_object_class_install_property (gobject_class, PROP_DATA_TIMEOUT,
      g_param_spec_uint ("data-timeout", "Data timeout",
          "Live URIs: reconnect after this many seconds without frames "
          "(0 = only on error/EOS)", 0, 3600, DEFAULT_DATA_TIMEOUT, flags));
  g_object_class_install_property (gobject_class, PROP_LATENCY,
      g_param_spec_uint ("latency", "Latency",
          "RTSP jitterbuffer latency in ms", 0, 10000, DEFAULT_LATENCY,
          flags));

  g_object_class_install_property (gobject_class, PROP_RTSP_PROTOCOLS,
      g_param_spec_string ("rtsp-protocols", "RTSP protocols",
          "Allowed RTSP lower transports (rtspsrc 'protocols'), "
          "e.g. \"tcp\" for cameras behind NAT/firewalls",
          DEFAULT_RTSP_PROTOCOLS, flags));

  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream URI source", "Source/Video/Bin",
      "Any URI -> hardware-decoded MLPixelBuffer frames, with RTSP "
      "reconnection (like nvurisrcbin)", "MLStream");

  element_class->change_state =
      GST_DEBUG_FUNCPTR (gst_ml_uri_src_bin_change_state);
  element_class->send_event =
      GST_DEBUG_FUNCPTR (gst_ml_uri_src_bin_send_event);
  bin_class->handle_message =
      GST_DEBUG_FUNCPTR (gst_ml_uri_src_bin_handle_message);
}

static void
gst_ml_uri_src_bin_init (GstMLUriSrcBin *self)
{
  GstPad *decsrc, *decsink, *ghost;

  g_mutex_init (&self->lock);
  g_cond_init (&self->cond);
  self->reconnect_interval = DEFAULT_RECONNECT_INTERVAL;
  self->reconnect_attempts = DEFAULT_RECONNECT_ATTEMPTS;
  self->data_timeout = DEFAULT_DATA_TIMEOUT;
  self->latency = DEFAULT_LATENCY;
  self->rtsp_protocols = g_strdup (DEFAULT_RTSP_PROTOCOLS);

  /* Live sources produce no preroll: let the bin report NO_PREROLL. */
  GST_OBJECT_FLAG_SET (self, GST_ELEMENT_FLAG_SOURCE);

  self->dec = gst_element_factory_make ("mldec", NULL);
  gst_bin_add (GST_BIN (self), self->dec);

  decsink = gst_element_get_static_pad (self->dec, "sink");
  gst_pad_add_probe (decsink, GST_PAD_PROBE_TYPE_BUFFER, dec_sink_probe, self,
      NULL);
  gst_object_unref (decsink);

  decsrc = gst_element_get_static_pad (self->dec, "src");
  gst_pad_add_probe (decsrc, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
      dec_src_probe, self, NULL);
  /* the class's template: gst_static_pad_template_get () would create (and
   * leak) a new one per instance */
  ghost = gst_ghost_pad_new_from_template ("src", decsrc,
      gst_element_class_get_pad_template (GST_ELEMENT_GET_CLASS (self),
          "src"));
  gst_pad_set_query_function (ghost, src_query);
  gst_element_add_pad (GST_ELEMENT (self), ghost);
  gst_object_unref (decsrc);
}
