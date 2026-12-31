/*
 * mlstreammux: batches frames from N streams into one buffer
 * (MLStream's nvstreammux).
 *
 *   mlstreammux name=m batch-size=8 width=1280 height=720 ! ...
 *   ... ! mldec ! m.sink_0
 *   ... ! mldec ! m.sink_1
 *
 * Output buffer: up to batch-size MLPixelBufferMemory (memory i = frame with
 * batch_id i), all width x height, plus one MLBatchMeta.
 *
 * Batching policy:
 *   - at most one frame per source per batch;
 *   - sync-inputs (default): a batch is a time slot [t0, t0 + d) where t0 is
 *     the earliest pending frame (running time) and d the shortest frame
 *     duration among the sources; a source contributes only if its next
 *     frame falls in the slot. Sources with different frame rates then keep
 *     their real pace (a 25 fps source appears in 5 of 6 batches next to a
 *     30 fps one) instead of all advancing one frame per batch. No frame is
 *     duplicated or dropped;
 *   - non-live: wait until every non-EOS source has a frame (lossless);
 *   - live: additionally push a partial batch when batched-push-timeout
 *     expires (GstAggregator timeout);
 *   - more sources than batch-size: round-robin across batches;
 *   - per-stream EOS: that source simply stops contributing; EOS goes
 *     downstream once all sources are EOS.
 *
 * Scaling: frames not already width x height in the output format are
 * converted with VTPixelTransferSession (hardware) into a pool buffer;
 * matching frames are passed through without a copy. Conversion happens in
 * a buffer probe on each sink pad, i.e. in each input's own streaming
 * thread, so N streams scale in parallel; aggregate() only assembles
 * batches.
 */
#include "gstmlstreammux.h"

#include <mlstream/mlbatchmeta.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_streammux_debug);
#define GST_CAT_DEFAULT gst_ml_streammux_debug

#define FORMATS "{ NV12, BGRA }"

enum {
  PROP_0,
  PROP_BATCH_SIZE,
  PROP_WIDTH,
  PROP_HEIGHT,
  PROP_ENABLE_PADDING,
  PROP_BATCHED_PUSH_TIMEOUT,
  PROP_SYNC_INPUTS,
};

#define DEFAULT_BATCH_SIZE 0
#define DEFAULT_WIDTH 1920
#define DEFAULT_HEIGHT 1080
#define DEFAULT_ENABLE_PADDING FALSE
#define DEFAULT_BATCHED_PUSH_TIMEOUT 40000      /* 40 ms */
#define DEFAULT_SYNC_INPUTS TRUE
#define FALLBACK_FRAME_DURATION (GST_SECOND / 30)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink_%u",
    GST_PAD_SINK, GST_PAD_REQUEST,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, FORMATS)));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, FORMATS)));

/* ------------------------------------------------------------------------ */
/* Pad                                                                      */
/* ------------------------------------------------------------------------ */

static GstPadProbeReturn scale_probe (GstPad *pad, GstPadProbeInfo *info,
    gpointer user_data);

G_DEFINE_TYPE (GstMLStreamMuxPad, gst_ml_streammux_pad,
    GST_TYPE_AGGREGATOR_PAD);

static void
gst_ml_streammux_pad_constructed (GObject *object)
{
  GstMLStreamMuxPad *pad = GST_ML_STREAMMUX_PAD (object);
  const gchar *name;

  G_OBJECT_CLASS (gst_ml_streammux_pad_parent_class)->constructed (object);

  name = GST_PAD_NAME (pad);
  if (name && g_str_has_prefix (name, "sink_"))
    pad->pad_index = (guint) g_ascii_strtoull (name + 5, NULL, 10);

  gst_pad_add_probe (GST_PAD (pad), GST_PAD_PROBE_TYPE_BUFFER, scale_probe,
      NULL, NULL);
}

static gboolean
gst_ml_streammux_pad_flush (GstAggregatorPad *apad, GstAggregator *agg)
{
  (void) agg;
  GST_ML_STREAMMUX_PAD (apad)->frame_num = 0;
  return TRUE;
}

static void
pad_release_transfer (GstMLStreamMuxPad *pad)
{
  if (pad->transfer) {
    VTPixelTransferSessionInvalidate (pad->transfer);
    CFRelease (pad->transfer);
    pad->transfer = NULL;
  }
}

static void
gst_ml_streammux_pad_finalize (GObject *object)
{
  pad_release_transfer (GST_ML_STREAMMUX_PAD (object));
  g_mutex_clear (&GST_ML_STREAMMUX_PAD (object)->transfer_lock);
  G_OBJECT_CLASS (gst_ml_streammux_pad_parent_class)->finalize (object);
}

static void
gst_ml_streammux_pad_class_init (GstMLStreamMuxPadClass *klass)
{
  G_OBJECT_CLASS (klass)->constructed = gst_ml_streammux_pad_constructed;
  G_OBJECT_CLASS (klass)->finalize = gst_ml_streammux_pad_finalize;
  GST_AGGREGATOR_PAD_CLASS (klass)->flush = gst_ml_streammux_pad_flush;
}

static void
gst_ml_streammux_pad_init (GstMLStreamMuxPad *pad)
{
  gst_video_info_init (&pad->info);
  g_mutex_init (&pad->transfer_lock);
}

/* ------------------------------------------------------------------------ */
/* Element                                                                  */
/* ------------------------------------------------------------------------ */

G_DEFINE_TYPE (GstMLStreamMux, gst_ml_streammux, GST_TYPE_AGGREGATOR);

static gpointer
ref_pad (gconstpointer pad, gpointer user_data)
{
  (void) user_data;
  return gst_object_ref ((gpointer) pad);
}

static GList *
ref_sink_pads (GstMLStreamMux *self)
{
  GList *pads;

  GST_OBJECT_LOCK (self);
  pads = g_list_copy_deep (GST_ELEMENT (self)->sinkpads, ref_pad, NULL);
  GST_OBJECT_UNLOCK (self);
  return pads;
}

static void
release_output_resources (GstMLStreamMux *self)
{
  MLPixelBufferPool *pool;

  GST_OBJECT_LOCK (self);
  pool = self->pool;
  self->pool = NULL;
  for (GList *l = GST_ELEMENT (self)->sinkpads; l; l = l->next) {
    GstMLStreamMuxPad *pad = l->data;
    g_mutex_lock (&pad->transfer_lock);
    pad_release_transfer (pad);
    g_mutex_unlock (&pad->transfer_lock);
  }
  GST_OBJECT_UNLOCK (self);

  if (pool)
    ml_pixel_buffer_pool_unref (pool);
}

static gboolean
create_output_resources (GstMLStreamMux *self, GstVideoFormat format)
{
  MLPixelBufferPool *pool;

  release_output_resources (self);

  /* Enough for batches in flight downstream (queue + infer + osd). */
  pool = ml_pixel_buffer_pool_new (self->width, self->height, format,
      ML_MAX_BATCH_SIZE * 2);
  if (!pool)
    return FALSE;

  GST_OBJECT_LOCK (self);
  self->out_format = format;
  self->pool = pool;
  GST_OBJECT_UNLOCK (self);
  return TRUE;
}

static VTPixelTransferSessionRef
pad_get_transfer (GstMLStreamMux *self, GstMLStreamMuxPad *pad)
{
  if (!pad->transfer) {
    OSStatus status = VTPixelTransferSessionCreate (kCFAllocatorDefault,
        &pad->transfer);
    if (status != noErr) {
      GST_ERROR_OBJECT (pad, "VTPixelTransferSessionCreate failed: %d",
          (gint) status);
      pad->transfer = NULL;
      return NULL;
    }
    VTSessionSetProperty (pad->transfer,
        kVTPixelTransferPropertyKey_ScalingMode,
        self->enable_padding ? kVTScalingMode_Letterbox :
        kVTScalingMode_Normal);
  }
  return pad->transfer;
}

/* Frame -> memory of the output size/format (pass-through or converted).
 * Returns NULL on failure, or if output caps are not negotiated yet (then
 * *not_ready is set). */
static GstMemory *
convert_frame (GstMLStreamMux *self, GstMLStreamMuxPad *pad,
    CVPixelBufferRef src, gboolean *not_ready)
{
  MLPixelBufferPool *pool = NULL;
  GstVideoFormat format;
  VTPixelTransferSessionRef transfer;
  GstMemory *mem;
  OSStatus status;

  *not_ready = FALSE;
  GST_OBJECT_LOCK (self);
  if (self->pool)
    pool = ml_pixel_buffer_pool_ref (self->pool);
  format = self->out_format;
  GST_OBJECT_UNLOCK (self);

  if (!pool) {
    *not_ready = TRUE;
    return NULL;
  }

  if (CVPixelBufferGetWidth (src) == self->width &&
      CVPixelBufferGetHeight (src) == self->height &&
      ml_video_format_from_cv (CVPixelBufferGetPixelFormatType (src)) ==
      format) {
    ml_pixel_buffer_pool_unref (pool);
    return ml_pixel_buffer_memory_wrap (src);
  }

  mem = ml_pixel_buffer_pool_acquire (pool);
  ml_pixel_buffer_pool_unref (pool);
  if (!mem)
    return NULL;

  /* The pad's probe thread and the aggregate thread may both get here. */
  g_mutex_lock (&pad->transfer_lock);
  transfer = pad_get_transfer (self, pad);
  status = transfer ? VTPixelTransferSessionTransferImage (transfer, src,
      ml_pixel_buffer_memory_get_pixel_buffer (mem)) : kVTParameterErr;
  g_mutex_unlock (&pad->transfer_lock);
  if (status != noErr) {
    GST_ERROR_OBJECT (pad, "VTPixelTransferSessionTransferImage: %d",
        (gint) status);
    gst_memory_unref (mem);
    return NULL;
  }
  return mem;
}

/* Buffer probe on every sink pad: runs in that input's streaming thread
 * before the aggregator queues the buffer, so N inputs scale in parallel.
 * (The aggregator's clip vfunc can't be used: it must not grow buffers.) */
static GstPadProbeReturn
scale_probe (GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (GST_OBJECT_PARENT (pad));
  GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER (info);
  CVPixelBufferRef src = ml_buffer_peek_pixel_buffer (buf, 0);
  gboolean not_ready;
  GstMemory *mem;
  GstBuffer *out;

  (void) user_data;
  if (!self || !src)
    return GST_PAD_PROBE_OK;    /* aggregate() reports the error */

  mem = convert_frame (self, GST_ML_STREAMMUX_PAD (pad), src, &not_ready);
  if (!mem)
    return GST_PAD_PROBE_OK;    /* not negotiated yet / failed: aggregate()
                                 * retries and reports */

  out = gst_buffer_new ();
  gst_buffer_append_memory (out, mem);
  gst_buffer_copy_into (out, buf, GST_BUFFER_COPY_FLAGS |
      GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  gst_buffer_unref (buf);
  GST_PAD_PROBE_INFO_DATA (info) = out;
  return GST_PAD_PROBE_OK;
}

static GstClockTime
head_running_time (GstMLStreamMuxPad *pad, GstClockTime *duration)
{
  GstAggregatorPad *apad = GST_AGGREGATOR_PAD (pad);
  GstBuffer *buf = gst_aggregator_pad_peek_buffer (apad);
  GstClockTime rt = GST_CLOCK_TIME_NONE;

  *duration = GST_CLOCK_TIME_NONE;
  if (!buf)
    return rt;
  if (GST_BUFFER_PTS_IS_VALID (buf))
    rt = gst_segment_to_running_time (&apad->segment, GST_FORMAT_TIME,
        GST_BUFFER_PTS (buf));
  if (pad->have_info && GST_VIDEO_INFO_FPS_N (&pad->info) > 0)
    *duration = gst_util_uint64_scale_int (GST_SECOND,
        GST_VIDEO_INFO_FPS_D (&pad->info), GST_VIDEO_INFO_FPS_N (&pad->info));
  else if (GST_BUFFER_DURATION_IS_VALID (buf))
    *duration = GST_BUFFER_DURATION (buf);
  gst_buffer_unref (buf);
  return rt;
}

/* End of the current time slot (sync-inputs), or NONE = take everything. */
static GstClockTime
slot_deadline (GstMLStreamMux *self, GList *pads)
{
  GstClockTime t0 = GST_CLOCK_TIME_NONE, d = GST_CLOCK_TIME_NONE;

  for (GList *l = pads; l; l = l->next) {
    GstClockTime dur, rt = head_running_time (l->data, &dur);
    if (GST_CLOCK_TIME_IS_VALID (rt) && (!GST_CLOCK_TIME_IS_VALID (t0) ||
            rt < t0))
      t0 = rt;
    if (GST_CLOCK_TIME_IS_VALID (dur) && dur > 0 &&
        (!GST_CLOCK_TIME_IS_VALID (d) || dur < d))
      d = dur;
  }
  if (!GST_CLOCK_TIME_IS_VALID (t0))
    return GST_CLOCK_TIME_NONE;
  return t0 + (GST_CLOCK_TIME_IS_VALID (d) ? d : FALLBACK_FRAME_DURATION);
}

/* When to stop waiting for more frames (live). With nothing queued there is
 * nothing to push: wait for data instead of timing out again and again (the
 * default is the end of the last batch, which is long past once all cameras
 * have stopped). */
static GstClockTime
gst_ml_streammux_get_next_time (GstAggregator *agg)
{
  GList *pads = ref_sink_pads (GST_ML_STREAMMUX (agg));
  GstClockTime first = GST_CLOCK_TIME_NONE, next;

  for (GList *l = pads; l; l = l->next) {
    GstClockTime dur, rt;
    if (!gst_aggregator_pad_has_buffer (l->data))
      continue;
    rt = head_running_time (l->data, &dur);
    if (!GST_CLOCK_TIME_IS_VALID (rt))
      rt = 0;                   /* no timestamp: do not hold it back */
    if (!GST_CLOCK_TIME_IS_VALID (first) || rt < first)
      first = rt;
  }
  g_list_free_full (pads, gst_object_unref);
  if (!GST_CLOCK_TIME_IS_VALID (first))
    return GST_CLOCK_TIME_NONE;
  next = gst_aggregator_simple_get_next_time (agg);
  return GST_CLOCK_TIME_IS_VALID (next) ? MAX (next, first) : first;
}

/* Since the beginning of the source, also just outside of the segment. */
static GstClockTime
video_time (GstMLStreamMuxPad *pad, GstClockTime pts)
{
  guint64 t;

  return gst_segment_to_stream_time_full (&GST_AGGREGATOR_PAD (pad)->segment,
      GST_FORMAT_TIME, pts, &t) > 0 ? t : GST_CLOCK_TIME_IS_VALID (pts) ? 0 :
      GST_CLOCK_TIME_NONE;
}

/* Live: what time it is, and in running time. Else 0 and -1. */
static void
get_now (GstMLStreamMux *self, gint64 *wall, gint64 *running_time)
{
  GstClock *clock;

  *wall = 0;
  *running_time = -1;
  if (!GST_CLOCK_TIME_IS_VALID (gst_aggregator_get_latency (GST_AGGREGATOR
              (self))))
    return;
  *wall = g_get_real_time ();
  clock = gst_element_get_clock (GST_ELEMENT (self));
  if (clock) {
    *running_time = (gint64) gst_clock_get_time (clock) -
        (gint64) gst_element_get_base_time (GST_ELEMENT (self));
    gst_object_unref (clock);
  }
}

static GstFlowReturn
gst_ml_streammux_aggregate (GstAggregator *agg, gboolean timeout)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (agg);
  GList *pads = ref_sink_pads (self);
  guint n_pads = g_list_length (pads);
  guint max_frames;
  GstMLStreamMuxPad *chosen[ML_MAX_BATCH_SIZE];
  GstBuffer *inbufs[ML_MAX_BATCH_SIZE];
  guint n = 0;
  gboolean all_eos = TRUE;
  GstBuffer *out;
  MLBatchMeta *batch;
  GstClockTime min_rt = GST_CLOCK_TIME_NONE;
  GstClockTime duration = GST_CLOCK_TIME_NONE;
  GstFlowReturn ret = GST_FLOW_OK;
  gint64 now_wall, now_rt;

  if (n_pads == 0) {
    g_list_free (pads);
    return GST_AGGREGATOR_FLOW_NEED_DATA;
  }

  max_frames = self->batch_size ? self->batch_size : n_pads;
  max_frames = MIN (max_frames, ML_MAX_BATCH_SIZE);

  for (GList *l = pads; l; l = l->next) {
    GstAggregatorPad *apad = l->data;
    if (!gst_aggregator_pad_is_eos (apad) || gst_aggregator_pad_has_buffer (apad))
      all_eos = FALSE;
  }

  GstClockTime deadline = self->sync_inputs ? slot_deadline (self, pads) :
      GST_CLOCK_TIME_NONE;

  /* Take at most one frame per source, starting at the round-robin index;
   * with sync-inputs only frames inside the current time slot. */
  for (guint i = 0; i < n_pads && n < max_frames; i++) {
    GstMLStreamMuxPad *pad =
        g_list_nth_data (pads, (self->rr_start + i) % n_pads);
    GstBuffer *buf;

    if (GST_CLOCK_TIME_IS_VALID (deadline)) {
      GstClockTime dur, rt = head_running_time (pad, &dur);
      if (GST_CLOCK_TIME_IS_VALID (rt) && rt >= deadline)
        continue;               /* belongs to a later batch */
    }
    buf = gst_aggregator_pad_pop_buffer (GST_AGGREGATOR_PAD (pad));
    if (!buf)
      continue;
    chosen[n] = pad;
    inbufs[n] = buf;
    n++;
  }
  if (n_pads > max_frames)
    self->rr_start = (self->rr_start + max_frames) % n_pads;

  if (n == 0) {
    g_list_free_full (pads, gst_object_unref);
    return all_eos ? GST_FLOW_EOS : GST_FLOW_OK;
  }

  GST_LOG_OBJECT (self, "batch of %u/%u frames (timeout=%d)", n, max_frames,
      timeout);

  out = gst_buffer_new ();
  batch = ml_buffer_add_batch_meta (out, max_frames);
  get_now (self, &now_wall, &now_rt);

  for (guint k = 0; k < n; k++) {
    GstMLStreamMuxPad *pad = chosen[k];
    GstBuffer *buf = inbufs[k];
    CVPixelBufferRef src = ml_buffer_peek_pixel_buffer (buf, 0);
    GstMemory *mem;
    gboolean not_ready;
    MLFrameMeta *frame;
    GstClockTime pts = GST_BUFFER_PTS (buf);
    GstClockTime rt;

    if (!src) {
      GST_ELEMENT_ERROR (self, STREAM, FORMAT, (NULL),
          ("buffer on %s has no MLPixelBufferMemory", GST_PAD_NAME (pad)));
      ret = GST_FLOW_ERROR;
      break;
    }
    /* Usually already converted by scale_probe; this catches buffers queued
     * before the output caps were negotiated. */
    mem = convert_frame (self, pad, src, &not_ready);
    if (!mem) {
      if (not_ready) {
        ret = GST_FLOW_NOT_NEGOTIATED;
      } else {
        GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL),
            ("failed to scale frame from %s", GST_PAD_NAME (pad)));
        ret = GST_FLOW_ERROR;
      }
      break;
    }
    gst_buffer_append_memory (out, mem);

    frame = ml_batch_meta_acquire_frame (batch);
    frame->batch_id = k;
    frame->pad_index = pad->pad_index;
    frame->source_id = pad->pad_index;
    frame->frame_num = pad->frame_num++;
    frame->pts = pts;
    /* scale_probe may already have scaled the buffer: take the source size
     * from the input caps. */
    frame->source_width = GST_VIDEO_INFO_WIDTH (&pad->info);
    frame->source_height = GST_VIDEO_INFO_HEIGHT (&pad->info);
    frame->pipeline_width = self->width;
    frame->pipeline_height = self->height;
    ml_batch_meta_add_frame (batch, frame);

    rt = gst_segment_to_running_time (&GST_AGGREGATOR_PAD (pad)->segment,
        GST_FORMAT_TIME, pts);
    ml_frame_meta_set_times (frame, video_time (pad, pts),
        GST_CLOCK_TIME_IS_VALID (rt) && now_rt >= 0 ?
        now_wall - (now_rt - (gint64) rt) / 1000 : now_wall);
    if (GST_CLOCK_TIME_IS_VALID (rt) &&
        (!GST_CLOCK_TIME_IS_VALID (min_rt) || rt < min_rt))
      min_rt = rt;
    if (!GST_CLOCK_TIME_IS_VALID (duration))
      duration = GST_BUFFER_DURATION (buf);
  }

  for (guint k = 0; k < n; k++)
    gst_buffer_unref (inbufs[k]);
  g_list_free_full (pads, gst_object_unref);

  if (ret != GST_FLOW_OK) {
    gst_buffer_unref (out);
    return ret;
  }

  /* Output timeline = running time of the earliest frame, kept monotonic. */
  if (!GST_CLOCK_TIME_IS_VALID (min_rt))
    min_rt = self->last_pts;
  if (GST_CLOCK_TIME_IS_VALID (self->last_pts) &&
      GST_CLOCK_TIME_IS_VALID (min_rt) && min_rt < self->last_pts)
    min_rt = self->last_pts;
  self->last_pts = min_rt;

  GST_BUFFER_PTS (out) = min_rt;
  GST_BUFFER_DURATION (out) = duration;

  if (GST_CLOCK_TIME_IS_VALID (min_rt)) {
    GstSegment *seg = &GST_AGGREGATOR_PAD (agg->srcpad)->segment;
    GstClockTime pts;

    /* The same number, unless a seek has set another start. */
    GST_OBJECT_LOCK (self);
    pts = gst_segment_position_from_running_time (seg, GST_FORMAT_TIME,
        min_rt);
    if (GST_CLOCK_TIME_IS_VALID (pts))
      GST_BUFFER_PTS (out) = pts;
    seg->position = GST_BUFFER_PTS (out) +
        (GST_CLOCK_TIME_IS_VALID (duration) ? duration : 0);
    GST_OBJECT_UNLOCK (self);
  }

  return gst_aggregator_finish_buffer (agg, out);
}

static gboolean
gst_ml_streammux_sink_event (GstAggregator *agg, GstAggregatorPad *apad,
    GstEvent *event)
{
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstMLStreamMuxPad *pad = GST_ML_STREAMMUX_PAD (apad);
    GstCaps *caps;

    gst_event_parse_caps (event, &caps);
    if (!gst_video_info_from_caps (&pad->info, caps)) {
      GST_ERROR_OBJECT (pad, "invalid caps %" GST_PTR_FORMAT, caps);
      gst_event_unref (event);
      return FALSE;
    }
    GST_OBJECT_LOCK (agg);
    pad->have_info = TRUE;
    GST_OBJECT_UNLOCK (agg);
    GST_INFO_OBJECT (pad, "input %dx%d %s",
        GST_VIDEO_INFO_WIDTH (&pad->info), GST_VIDEO_INFO_HEIGHT (&pad->info),
        gst_video_format_to_string (GST_VIDEO_INFO_FORMAT (&pad->info)));
    gst_pad_mark_reconfigure (agg->srcpad);
  }

  return GST_AGGREGATOR_CLASS (gst_ml_streammux_parent_class)->sink_event (agg,
      apad, event);
}

/* Output caps: width x height from properties, framerate from the first
 * stream that has caps, format chosen by downstream (NV12 preferred). */
static GstFlowReturn
gst_ml_streammux_update_src_caps (GstAggregator *agg, GstCaps *caps,
    GstCaps **ret)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (agg);
  gint fps_n = 0, fps_d = 1;
  gboolean any = FALSE;
  GstCaps *ours;

  GST_OBJECT_LOCK (self);
  for (GList *l = GST_ELEMENT (self)->sinkpads; l; l = l->next) {
    GstMLStreamMuxPad *pad = l->data;
    if (!pad->have_info)
      continue;
    if (!any) {
      fps_n = GST_VIDEO_INFO_FPS_N (&pad->info);
      fps_d = GST_VIDEO_INFO_FPS_D (&pad->info);
    }
    any = TRUE;
  }
  GST_OBJECT_UNLOCK (self);

  if (!any)
    return GST_AGGREGATOR_FLOW_NEED_DATA;

  ours = gst_caps_new_simple ("video/x-raw",
      "width", G_TYPE_INT, (gint) self->width,
      "height", G_TYPE_INT, (gint) self->height,
      "framerate", GST_TYPE_FRACTION, fps_n, fps_d,
      "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
  gst_caps_set_features (ours, 0,
      gst_caps_features_new (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, NULL));

  *ret = gst_caps_intersect (caps, ours);
  gst_caps_unref (ours);
  if (gst_caps_is_empty (*ret)) {
    gst_caps_unref (*ret);
    *ret = NULL;
    return GST_FLOW_NOT_NEGOTIATED;
  }
  *ret = gst_caps_fixate (*ret);
  return GST_FLOW_OK;
}

static gboolean
gst_ml_streammux_negotiated_src_caps (GstAggregator *agg, GstCaps *caps)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (agg);
  GstVideoInfo info;

  if (!gst_video_info_from_caps (&info, caps))
    return FALSE;
  GST_INFO_OBJECT (self, "output %ux%u %s batch-size=%u", self->width,
      self->height, gst_video_format_to_string (GST_VIDEO_INFO_FORMAT (&info)),
      self->batch_size);
  return create_output_resources (self, GST_VIDEO_INFO_FORMAT (&info));
}

static gboolean
gst_ml_streammux_start (GstAggregator *agg)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (agg);

  self->rr_start = 0;
  self->last_pts = GST_CLOCK_TIME_NONE;
  return TRUE;
}

/* A seek: time starts again. */
static GstFlowReturn
gst_ml_streammux_flush (GstAggregator *agg)
{
  gst_ml_streammux_start (agg);
  return GST_FLOW_OK;
}

static gboolean
gst_ml_streammux_stop (GstAggregator *agg)
{
  release_output_resources (GST_ML_STREAMMUX (agg));
  return TRUE;
}

static void
apply_latency (GstMLStreamMux *self)
{
  GstClockTime t = self->batched_push_timeout > 0 ?
      (GstClockTime) self->batched_push_timeout * GST_USECOND : 0;
  /* Extra time the base class waits for missing streams (live only). */
  gst_aggregator_set_latency (GST_AGGREGATOR (self), t, t);
}

static void
gst_ml_streammux_set_property (GObject *object, guint prop_id,
    const GValue *value, GParamSpec *pspec)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (object);

  switch (prop_id) {
    case PROP_BATCH_SIZE:
      self->batch_size = g_value_get_uint (value);
      break;
    case PROP_WIDTH:
      self->width = g_value_get_uint (value);
      break;
    case PROP_HEIGHT:
      self->height = g_value_get_uint (value);
      break;
    case PROP_ENABLE_PADDING:
      self->enable_padding = g_value_get_boolean (value);
      break;
    case PROP_SYNC_INPUTS:
      self->sync_inputs = g_value_get_boolean (value);
      break;
    case PROP_BATCHED_PUSH_TIMEOUT:
      self->batched_push_timeout = g_value_get_int64 (value);
      apply_latency (self);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_streammux_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLStreamMux *self = GST_ML_STREAMMUX (object);

  switch (prop_id) {
    case PROP_BATCH_SIZE:
      g_value_set_uint (value, self->batch_size);
      break;
    case PROP_WIDTH:
      g_value_set_uint (value, self->width);
      break;
    case PROP_HEIGHT:
      g_value_set_uint (value, self->height);
      break;
    case PROP_ENABLE_PADDING:
      g_value_set_boolean (value, self->enable_padding);
      break;
    case PROP_SYNC_INPUTS:
      g_value_set_boolean (value, self->sync_inputs);
      break;
    case PROP_BATCHED_PUSH_TIMEOUT:
      g_value_set_int64 (value, self->batched_push_timeout);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_streammux_finalize (GObject *object)
{
  release_output_resources (GST_ML_STREAMMUX (object));
  G_OBJECT_CLASS (gst_ml_streammux_parent_class)->finalize (object);
}

static void
gst_ml_streammux_class_init (GstMLStreamMuxClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstAggregatorClass *agg_class = GST_AGGREGATOR_CLASS (klass);
  const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_READY;

  GST_DEBUG_CATEGORY_INIT (gst_ml_streammux_debug, "mlstreammux", 0,
      "MLStream stream muxer / batcher");

  gobject_class->set_property = gst_ml_streammux_set_property;
  gobject_class->get_property = gst_ml_streammux_get_property;
  gobject_class->finalize = gst_ml_streammux_finalize;

  g_object_class_install_property (gobject_class, PROP_BATCH_SIZE,
      g_param_spec_uint ("batch-size", "Batch size",
          "Maximum frames per batch (0 = number of sink pads)", 0,
          ML_MAX_BATCH_SIZE, DEFAULT_BATCH_SIZE, flags));
  g_object_class_install_property (gobject_class, PROP_WIDTH,
      g_param_spec_uint ("width", "Width", "Output frame width", 16, 8192,
          DEFAULT_WIDTH, flags));
  g_object_class_install_property (gobject_class, PROP_HEIGHT,
      g_param_spec_uint ("height", "Height", "Output frame height", 16, 8192,
          DEFAULT_HEIGHT, flags));
  g_object_class_install_property (gobject_class, PROP_ENABLE_PADDING,
      g_param_spec_boolean ("enable-padding", "Enable padding",
          "Keep aspect ratio when scaling (letterbox)",
          DEFAULT_ENABLE_PADDING, flags));
  g_object_class_install_property (gobject_class, PROP_SYNC_INPUTS,
      g_param_spec_boolean ("sync-inputs", "Sync inputs",
          "Batch by time slot so sources keep their own frame rate "
          "(FALSE: every source advances one frame per batch)",
          DEFAULT_SYNC_INPUTS, flags));
  g_object_class_install_property (gobject_class, PROP_BATCHED_PUSH_TIMEOUT,
      g_param_spec_int64 ("batched-push-timeout", "Batched push timeout",
          "Live sources: microseconds to wait for missing streams before "
          "pushing a partial batch (0 = no extra wait)", 0, G_MAXINT64,
          DEFAULT_BATCHED_PUSH_TIMEOUT, flags));

  gst_element_class_add_static_pad_template_with_gtype (element_class,
      &sink_template, GST_TYPE_ML_STREAMMUX_PAD);
  gst_element_class_add_static_pad_template_with_gtype (element_class,
      &src_template, GST_TYPE_AGGREGATOR_PAD);
  gst_element_class_set_static_metadata (element_class,
      "MLStream stream muxer", "Generic/Video/Aggregator",
      "Batches frames from multiple streams (like nvstreammux)", "MLStream");

  agg_class->aggregate = GST_DEBUG_FUNCPTR (gst_ml_streammux_aggregate);
  agg_class->sink_event = GST_DEBUG_FUNCPTR (gst_ml_streammux_sink_event);
  agg_class->update_src_caps =
      GST_DEBUG_FUNCPTR (gst_ml_streammux_update_src_caps);
  agg_class->negotiated_src_caps =
      GST_DEBUG_FUNCPTR (gst_ml_streammux_negotiated_src_caps);
  agg_class->get_next_time = gst_ml_streammux_get_next_time;
  agg_class->flush = GST_DEBUG_FUNCPTR (gst_ml_streammux_flush);
  agg_class->start = GST_DEBUG_FUNCPTR (gst_ml_streammux_start);
  agg_class->stop = GST_DEBUG_FUNCPTR (gst_ml_streammux_stop);

  gst_type_mark_as_plugin_api (GST_TYPE_ML_STREAMMUX_PAD, 0);
}

static void
gst_ml_streammux_init (GstMLStreamMux *self)
{
  self->batch_size = DEFAULT_BATCH_SIZE;
  self->width = DEFAULT_WIDTH;
  self->height = DEFAULT_HEIGHT;
  self->enable_padding = DEFAULT_ENABLE_PADDING;
  self->sync_inputs = DEFAULT_SYNC_INPUTS;
  self->batched_push_timeout = DEFAULT_BATCHED_PUSH_TIMEOUT;
  self->out_format = GST_VIDEO_FORMAT_NV12;
  self->last_pts = GST_CLOCK_TIME_NONE;
  apply_latency (self);
}
