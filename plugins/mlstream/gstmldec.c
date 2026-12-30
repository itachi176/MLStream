/*
 * mldec: hardware H.264/HEVC decoder (VideoToolbox) producing zero-copy
 * MLPixelBufferMemory.
 *
 *   filesrc ! qtdemux ! h264parse ! mldec ! ...
 *
 * Output: video/x-raw(memory:MLPixelBuffer), format=NV12|BGRA, one memory
 * per buffer (an IOSurface-backed CVPixelBuffer owned by VideoToolbox).
 *
 * Threading: VTDecompressionSessionDecodeFrame() is called on the streaming
 * thread. The VT output callback only queues the result; frames are
 * finished from the streaming thread (handle_frame / drain / finish), so no
 * GstVideoDecoder API is touched from VideoToolbox threads.
 *
 * Reordering: VideoToolbox returns frames in decode order (the
 * EnableTemporalProcessing flag is only a hint and is not honoured), so
 * decoded frames wait in a PTS-sorted queue. A frame with PTS P is output
 * once a frame with DTS >= P has been submitted: in a conforming stream
 * every frame with PTS < P has DTS < P, i.e. it is already decoded. This
 * adds exactly the stream's reorder delay. Without DTS, frames are output
 * in decode order.
 */
#include "gstmldec.h"

#include <mlstream/mlpixelbuffermemory.h>

#include "mlreorder.h"

GST_DEBUG_CATEGORY_STATIC (gst_ml_dec_debug);
#define GST_CAT_DEFAULT gst_ml_dec_debug

enum {
  PROP_0,
  PROP_REQUIRE_HARDWARE,
};

#define DEFAULT_REQUIRE_HARDWARE FALSE
/* Reorder depth when the SPS doesn't tell (only used without DTS). */
#define FALLBACK_REORDER_DEPTH 4

typedef struct {
  guint32 frame_number;
  CVPixelBufferRef pixbuf;      /* +1, NULL if dropped/failed */
  OSStatus status;
  GstClockTime pts;             /* filled on the streaming thread */
} MLDecOutput;

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-h264, stream-format = (string) avc, "
        "alignment = (string) au; "
        "video/x-h265, stream-format = (string) hvc1, "
        "alignment = (string) au"));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE_WITH_FEATURES
        (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "{ NV12, BGRA }")));

G_DEFINE_TYPE (GstMLDec, gst_ml_dec, GST_TYPE_VIDEO_DECODER);

/* ------------------------------------------------------------------------ */
/* Output queue                                                             */
/* ------------------------------------------------------------------------ */

static void
output_free (MLDecOutput *out)
{
  if (out->pixbuf)
    CVPixelBufferRelease (out->pixbuf);
  g_free (out);
}

static void
clear_output_queue (GstMLDec *self)
{
  MLDecOutput *out;

  g_mutex_lock (&self->out_lock);
  while ((out = g_queue_pop_head (&self->out_queue)))
    output_free (out);
  g_mutex_unlock (&self->out_lock);

  while ((out = g_queue_pop_head (&self->reorder_queue)))
    output_free (out);
  self->last_dts = GST_CLOCK_TIME_NONE;
}

static gint
compare_pts (gconstpointer a, gconstpointer b, gpointer user_data)
{
  GstClockTime pa = ((const MLDecOutput *) a)->pts;
  GstClockTime pb = ((const MLDecOutput *) b)->pts;

  (void) user_data;
  return pa < pb ? -1 : (pa > pb ? 1 : 0);
}

/* Called by VideoToolbox, possibly on its own thread. */
static void
decode_callback (void *decompression_refcon, void *frame_refcon,
    OSStatus status, VTDecodeInfoFlags info_flags, CVImageBufferRef image,
    CMTime pts, CMTime duration)
{
  GstMLDec *self = decompression_refcon;
  MLDecOutput *out = g_new0 (MLDecOutput, 1);

  (void) pts;
  (void) duration;

  out->frame_number = GPOINTER_TO_UINT (frame_refcon);
  out->status = status;
  if (status == noErr && image != NULL &&
      !(info_flags & kVTDecodeInfo_FrameDropped))
    out->pixbuf = CVPixelBufferRetain (image);

  g_mutex_lock (&self->out_lock);
  g_queue_push_tail (&self->out_queue, out);
  g_mutex_unlock (&self->out_lock);
}

/* (Re)negotiate output caps if the decoded picture changed size/format. */
static gboolean
ensure_output_state (GstMLDec *self, CVPixelBufferRef pixbuf)
{
  GstVideoDecoder *dec = GST_VIDEO_DECODER (self);
  guint width = CVPixelBufferGetWidth (pixbuf);
  guint height = CVPixelBufferGetHeight (pixbuf);
  GstVideoFormat fmt =
      ml_video_format_from_cv (CVPixelBufferGetPixelFormatType (pixbuf));
  GstVideoCodecState *state = gst_video_decoder_get_output_state (dec);

  if (state) {
    gboolean same = GST_VIDEO_INFO_WIDTH (&state->info) == (gint) width &&
        GST_VIDEO_INFO_HEIGHT (&state->info) == (gint) height &&
        GST_VIDEO_INFO_FORMAT (&state->info) == fmt;
    gst_video_codec_state_unref (state);
    if (same && !gst_pad_check_reconfigure (GST_VIDEO_DECODER_SRC_PAD (dec)))
      return TRUE;
  }

  if (fmt == GST_VIDEO_FORMAT_UNKNOWN) {
    GST_ERROR_OBJECT (self, "VideoToolbox returned unsupported format 0x%08x",
        (guint) CVPixelBufferGetPixelFormatType (pixbuf));
    return FALSE;
  }

  GST_INFO_OBJECT (self, "output %ux%u %s", width, height,
      gst_video_format_to_string (fmt));

  state = gst_video_decoder_set_output_state (dec, fmt, width, height,
      self->input_state);
  state->caps = gst_video_info_to_caps (&state->info);
  gst_caps_set_features (state->caps, 0,
      gst_caps_features_new (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, NULL));
  gst_video_codec_state_unref (state);

  return gst_video_decoder_negotiate (dec);
}

/* The session is unusable for good (e.g. the decoder service restarted). */
static gboolean
is_session_error (OSStatus status)
{
  return status == kVTInvalidSessionErr ||
      status == kVTVideoDecoderMalfunctionErr;
}

/* A frame that will not come out. (gst_video_decoder_drop_frame () counts it
 * as if it had: decoded frames that wait here for their turn, behind a
 * B-frame, would get its timestamp instead of their own.) */
static void
discard_frame (GstMLDec *self, GstVideoCodecFrame *frame)
{
  GST_DEBUG_OBJECT (self, "frame %u lost", frame->system_frame_number);
  gst_video_decoder_release_frame (GST_VIDEO_DECODER (self), frame);
}

static void
merge_flow (GstFlowReturn *ret, GstFlowReturn r)
{
  if (r != GST_FLOW_OK && *ret == GST_FLOW_OK)
    *ret = r;
}

/* Push one decoded picture downstream (takes ownership of out). */
static GstFlowReturn
finish_output (GstMLDec *self, MLDecOutput *out)
{
  GstVideoDecoder *dec = GST_VIDEO_DECODER (self);
  GstVideoCodecFrame *frame = gst_video_decoder_get_frame (dec,
      out->frame_number);

  if (!frame) {
    GST_DEBUG_OBJECT (self, "frame %u already gone", out->frame_number);
    output_free (out);
    return GST_FLOW_OK;
  }

  if (!ensure_output_state (self, out->pixbuf)) {
    gst_video_decoder_drop_frame (dec, frame);
    output_free (out);
    return GST_FLOW_NOT_NEGOTIATED;
  }

  frame->output_buffer = gst_buffer_new ();
  gst_buffer_append_memory (frame->output_buffer,
      ml_pixel_buffer_memory_wrap (out->pixbuf));
  output_free (out);
  return gst_video_decoder_finish_frame (dec, frame);
}

/* Move VideoToolbox results into the reorder queue, then output every
 * frame that is safe to present (all of them if force). */
static GstFlowReturn
drain_output_queue (GstMLDec *self, gboolean force)
{
  GstVideoDecoder *dec = GST_VIDEO_DECODER (self);
  GstFlowReturn ret = GST_FLOW_OK;
  MLDecOutput *out;

  for (;;) {
    GstVideoCodecFrame *frame;

    g_mutex_lock (&self->out_lock);
    out = g_queue_pop_head (&self->out_queue);
    g_mutex_unlock (&self->out_lock);
    if (!out)
      break;

    frame = gst_video_decoder_get_frame (dec, out->frame_number);
    if (!frame) {
      output_free (out);
      continue;
    }

    if (!out->pixbuf) {
      if (is_session_error (out->status)) {
        self->session_lost = TRUE;
      } else if (out->status != noErr) {
        GstFlowReturn err = GST_FLOW_OK;
        GST_VIDEO_DECODER_ERROR (dec, 1, STREAM, DECODE, (NULL),
            ("VideoToolbox decode error %d", (gint) out->status), err);
        merge_flow (&ret, err);
      }
      discard_frame (self, frame);
      output_free (out);
      continue;
    }

    out->pts = frame->pts;
    gst_video_codec_frame_unref (frame);
    g_queue_insert_sorted (&self->reorder_queue, out, compare_pts, NULL);
  }

  while ((out = g_queue_peek_head (&self->reorder_queue))) {
    gboolean ready;
    if (force || !GST_CLOCK_TIME_IS_VALID (out->pts))
      ready = TRUE;
    else if (GST_CLOCK_TIME_IS_VALID (self->last_dts))
      ready = out->pts <= self->last_dts;
    else                        /* no DTS: hold reorder_depth frames */
      ready = g_queue_get_length (&self->reorder_queue) > self->reorder_depth;
    if (!ready)
      break;
    g_queue_pop_head (&self->reorder_queue);
    merge_flow (&ret, finish_output (self, out));
  }

  return ret;
}

/* Flush frames held back by VideoToolbox for reordering. */
static void
wait_for_delayed_frames (GstMLDec *self)
{
  if (!self->session)
    return;
  VTDecompressionSessionFinishDelayedFrames (self->session);
  VTDecompressionSessionWaitForAsynchronousFrames (self->session);
}

/* ------------------------------------------------------------------------ */
/* Session management                                                       */
/* ------------------------------------------------------------------------ */

static void
destroy_session (GstMLDec *self)
{
  if (self->session) {
    wait_for_delayed_frames (self);
    VTDecompressionSessionInvalidate (self->session);
    CFRelease (self->session);
    self->session = NULL;
  }
  if (self->format_desc) {
    CFRelease (self->format_desc);
    self->format_desc = NULL;
  }
  clear_output_queue (self);
}

static CMVideoFormatDescriptionRef
create_format_description (GstMLDec *self, GstCaps *caps)
{
  GstStructure *s = gst_caps_get_structure (caps, 0);
  const gchar *name = gst_structure_get_name (s);
  const GValue *codec_data_val = gst_structure_get_value (s, "codec_data");
  CMVideoCodecType codec;
  CFStringRef atom_name;
  gint width = 0, height = 0;
  GstBuffer *codec_data;
  GstMapInfo map;
  CFDataRef data;
  CFMutableDictionaryRef atoms, extensions;
  CMVideoFormatDescriptionRef desc = NULL;
  OSStatus status;

  if (g_str_equal (name, "video/x-h264")) {
    codec = kCMVideoCodecType_H264;
    atom_name = CFSTR ("avcC");
  } else if (g_str_equal (name, "video/x-h265")) {
    codec = kCMVideoCodecType_HEVC;
    atom_name = CFSTR ("hvcC");
  } else {
    GST_ERROR_OBJECT (self, "unsupported caps %s", name);
    return NULL;
  }

  if (!codec_data_val || !GST_VALUE_HOLDS_BUFFER (codec_data_val)) {
    GST_ERROR_OBJECT (self, "missing codec_data (need a parser upstream)");
    return NULL;
  }
  gst_structure_get_int (s, "width", &width);
  gst_structure_get_int (s, "height", &height);

  codec_data = gst_value_get_buffer (codec_data_val);
  if (!gst_buffer_map (codec_data, &map, GST_MAP_READ))
    return NULL;
  data = CFDataCreate (kCFAllocatorDefault, map.data, map.size);
  gst_buffer_unmap (codec_data, &map);

  atoms = CFDictionaryCreateMutable (kCFAllocatorDefault, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue (atoms, atom_name, data);
  CFRelease (data);

  extensions = CFDictionaryCreateMutable (kCFAllocatorDefault, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue (extensions,
      kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms, atoms);
  CFRelease (atoms);

  status = CMVideoFormatDescriptionCreate (kCFAllocatorDefault, codec,
      width, height, extensions, &desc);
  CFRelease (extensions);

  if (status != noErr) {
    GST_ERROR_OBJECT (self, "CMVideoFormatDescriptionCreate failed: %d",
        (gint) status);
    return NULL;
  }
  return desc;
}

/* Pick NV12/BGRA based on what downstream accepts. */
static GstVideoFormat
choose_output_format (GstMLDec *self)
{
  GstCaps *allowed =
      gst_pad_get_allowed_caps (GST_VIDEO_DECODER_SRC_PAD (self));
  GstVideoFormat fmt = GST_VIDEO_FORMAT_NV12;

  if (allowed && !gst_caps_is_empty (allowed) && !gst_caps_is_any (allowed)) {
    allowed = gst_caps_fixate (allowed);
    const gchar *s = gst_structure_get_string (gst_caps_get_structure (allowed,
            0), "format");
    GstVideoFormat f = s ? gst_video_format_from_string (s)
        : GST_VIDEO_FORMAT_UNKNOWN;
    if (f == GST_VIDEO_FORMAT_NV12 || f == GST_VIDEO_FORMAT_BGRA)
      fmt = f;
  }
  if (allowed)
    gst_caps_unref (allowed);
  return fmt;
}

static gboolean create_session (GstMLDec * self);

/* Replace a lost session (session_lost), same format. */
static gboolean
recreate_session (GstMLDec *self)
{
  CMVideoFormatDescriptionRef desc = self->input_state ?
      create_format_description (self, self->input_state->caps) : NULL;

  if (!desc)
    return FALSE;
  destroy_session (self);
  self->format_desc = desc;
  GST_WARNING_OBJECT (self, "VideoToolbox session lost: new one");
  return create_session (self);
}

static gboolean
create_session (GstMLDec *self)
{
  CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions
      (self->format_desc);
  CFDictionaryRef base_attrs;
  CFMutableDictionaryRef dest_attrs, spec;
  VTDecompressionOutputCallbackRecord cb = { decode_callback, self };
  OSStatus status;

  base_attrs = ml_pixel_buffer_attributes_create (MAX (dims.width, 1),
      MAX (dims.height, 1), self->out_format);
  if (!base_attrs)
    return FALSE;
  /* Keep native size: no width/height means "don't scale". */
  dest_attrs = CFDictionaryCreateMutableCopy (kCFAllocatorDefault, 0,
      base_attrs);
  CFRelease (base_attrs);
  CFDictionaryRemoveValue (dest_attrs, kCVPixelBufferWidthKey);
  CFDictionaryRemoveValue (dest_attrs, kCVPixelBufferHeightKey);

  spec = CFDictionaryCreateMutable (kCFAllocatorDefault, 0,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue (spec,
      kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder,
      kCFBooleanTrue);
  if (self->require_hardware)
    CFDictionarySetValue (spec,
        kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder,
        kCFBooleanTrue);

  status = VTDecompressionSessionCreate (kCFAllocatorDefault,
      self->format_desc, spec, dest_attrs, &cb, &self->session);
  CFRelease (spec);
  CFRelease (dest_attrs);

  if (status != noErr) {
    GST_ELEMENT_ERROR (self, STREAM, DECODE, (NULL),
        ("VTDecompressionSessionCreate failed: %d", (gint) status));
    self->session = NULL;
    return FALSE;
  }

  CFBooleanRef hw = NULL;
  if (VTSessionCopyProperty (self->session,
          kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
          kCFAllocatorDefault, &hw) == noErr && hw) {
    GST_INFO_OBJECT (self, "hardware decoder: %s",
        CFBooleanGetValue (hw) ? "yes" : "no");
    CFRelease (hw);
  }

  GST_INFO_OBJECT (self, "session created %dx%d -> %s", dims.width,
      dims.height, gst_video_format_to_string (self->out_format));
  return TRUE;
}

/* ------------------------------------------------------------------------ */
/* GstVideoDecoder vfuncs                                                   */
/* ------------------------------------------------------------------------ */

static gboolean
gst_ml_dec_set_format (GstVideoDecoder *dec, GstVideoCodecState *state)
{
  GstMLDec *self = GST_ML_DEC (dec);
  CMVideoFormatDescriptionRef desc;
  GstVideoFormat fmt;

  desc = create_format_description (self, state->caps);
  if (!desc)
    return FALSE;

  {
    GstStructure *st = gst_caps_get_structure (state->caps, 0);
    const GValue *cd = gst_structure_get_value (st, "codec_data");
    gint depth = ml_reorder_depth (gst_structure_has_name (st, "video/x-h265"),
        cd && GST_VALUE_HOLDS_BUFFER (cd) ? gst_value_get_buffer (cd) : NULL);
    self->reorder_depth = depth >= 0 ? (guint) depth : FALLBACK_REORDER_DEPTH;
    GST_INFO_OBJECT (self, "reorder depth %u%s", self->reorder_depth,
        depth >= 0 ? "" : " (fallback)");
    /* Tell the pipeline how long frames are held back, or the mux and
     * sync'ed sinks take them for late. */
    {
      gint fps_n = 0, fps_d = 1;
      GstClockTime dur = 40 * GST_MSECOND;      /* rate unknown: 25 fps */
      if (gst_structure_get_fraction (st, "framerate", &fps_n, &fps_d) &&
          fps_n > 0 && fps_d > 0)
        dur = CLAMP (gst_util_uint64_scale_int (GST_SECOND, fps_d, fps_n),
            10 * GST_MSECOND, 200 * GST_MSECOND);
      gst_video_decoder_set_latency (dec, self->reorder_depth * dur,
          self->reorder_depth * dur);
    }
  }
  fmt = choose_output_format (self);

  /* Reuse the session if it can take the new parameters. */
  if (self->session && fmt == self->out_format &&
      VTDecompressionSessionCanAcceptFormatDescription (self->session, desc)) {
    GST_DEBUG_OBJECT (self, "reusing session for new format");
    CFRelease (self->format_desc);
    self->format_desc = desc;
  } else {
    if (self->session) {
      wait_for_delayed_frames (self);
      drain_output_queue (self, TRUE);
    }
    destroy_session (self);
    self->format_desc = desc;
    self->out_format = fmt;
    self->session_lost = FALSE;
    if (!create_session (self))
      return FALSE;
  }

  if (self->input_state)
    gst_video_codec_state_unref (self->input_state);
  self->input_state = gst_video_codec_state_ref (state);
  return TRUE;
}

static GstFlowReturn
gst_ml_dec_handle_frame (GstVideoDecoder *dec, GstVideoCodecFrame *frame)
{
  GstMLDec *self = GST_ML_DEC (dec);
  CMBlockBufferRef block = NULL;
  CMSampleBufferRef sample = NULL;
  GstMapInfo map;
  size_t size;
  OSStatus status;
  VTDecodeInfoFlags info_flags = 0;
  gboolean retried = FALSE;

again:
  if (self->session_lost) {
    /* What is decoded goes out now, not after the gap. */
    GstFlowReturn ret = drain_output_queue (self, TRUE);

    /* a new session has to start at a keyframe */
    if (ret != GST_FLOW_OK || !GST_VIDEO_CODEC_FRAME_IS_SYNC_POINT (frame)) {
      gst_video_decoder_request_sync_point (dec, frame, 0);
      discard_frame (self, frame);
      return ret;
    }
    if (!recreate_session (self)) {
      gst_video_decoder_drop_frame (dec, frame);
      return GST_FLOW_ERROR;
    }
    self->session_lost = FALSE;
  }

  if (!self->session) {
    gst_video_decoder_drop_frame (dec, frame);
    return GST_FLOW_NOT_NEGOTIATED;
  }

  if (!gst_buffer_map (frame->input_buffer, &map, GST_MAP_READ)) {
    gst_video_decoder_drop_frame (dec, frame);
    return GST_FLOW_ERROR;
  }
  size = map.size;

  /* Copy compressed data: VideoToolbox may hold the sample beyond this call
   * (temporal processing). Compressed frames are small. */
  status = CMBlockBufferCreateWithMemoryBlock (kCFAllocatorDefault, NULL, size,
      kCFAllocatorDefault, NULL, 0, size, kCMBlockBufferAssureMemoryNowFlag,
      &block);
  if (status == noErr)
    status = CMBlockBufferReplaceDataBytes (map.data, block, 0, size);
  gst_buffer_unmap (frame->input_buffer, &map);

  if (status == noErr)
    status = CMSampleBufferCreateReady (kCFAllocatorDefault, block,
        self->format_desc, 1, 0, NULL, 1, &size, &sample);

  /* Synchronous decode: the output callback runs before this returns. */
  self->last_dts = frame->dts;
  if (status == noErr)
    status = VTDecompressionSessionDecodeFrame (self->session, sample, 0,
        GUINT_TO_POINTER (frame->system_frame_number), &info_flags);

  if (sample)
    CFRelease (sample);
  if (block)
    CFRelease (block);
  sample = NULL;
  block = NULL;

  if (is_session_error (status)) {
    self->session_lost = TRUE;
    if (!retried) {
      retried = TRUE;
      goto again;
    }
    discard_frame (self, frame);
    return GST_FLOW_OK;
  }
  if (status != noErr) {
    GstFlowReturn ret = GST_FLOW_OK;
    GST_VIDEO_DECODER_ERROR (dec, 1, STREAM, DECODE, (NULL),
        ("failed to submit frame %u: %d", frame->system_frame_number,
            (gint) status), ret);
    discard_frame (self, frame);
    return ret;
  }

  /* We get the frame back by number when VideoToolbox outputs it. */
  gst_video_codec_frame_unref (frame);
  return drain_output_queue (self, FALSE);
}

static GstFlowReturn
gst_ml_dec_drain (GstVideoDecoder *dec)
{
  GstMLDec *self = GST_ML_DEC (dec);

  wait_for_delayed_frames (self);
  return drain_output_queue (self, TRUE);
}

static GstFlowReturn
gst_ml_dec_finish (GstVideoDecoder *dec)
{
  return gst_ml_dec_drain (dec);
}

static gboolean
gst_ml_dec_flush (GstVideoDecoder *dec)
{
  GstMLDec *self = GST_ML_DEC (dec);

  /* Frames already queued are discarded; the base class drops its list. */
  wait_for_delayed_frames (self);
  clear_output_queue (self);
  return TRUE;
}

static gboolean
gst_ml_dec_stop (GstVideoDecoder *dec)
{
  GstMLDec *self = GST_ML_DEC (dec);

  destroy_session (self);
  if (self->input_state) {
    gst_video_codec_state_unref (self->input_state);
    self->input_state = NULL;
  }
  return TRUE;
}

/* We produce our own memory; hand the base class an empty pool so it does
 * not preallocate system-memory frames. */
static gboolean
gst_ml_dec_decide_allocation (GstVideoDecoder *dec, GstQuery *query)
{
  GstCaps *caps = NULL;
  GstBufferPool *pool = gst_buffer_pool_new ();
  GstStructure *config = gst_buffer_pool_get_config (pool);

  (void) dec;
  gst_query_parse_allocation (query, &caps, NULL);
  gst_buffer_pool_config_set_params (config, caps, 0, 0, 0);
  gst_buffer_pool_set_config (pool, config);

  if (gst_query_get_n_allocation_pools (query) > 0)
    gst_query_set_nth_allocation_pool (query, 0, pool, 0, 0, 0);
  else
    gst_query_add_allocation_pool (query, pool, 0, 0, 0);
  gst_object_unref (pool);
  return TRUE;
}

/* ------------------------------------------------------------------------ */
/* GObject                                                                  */
/* ------------------------------------------------------------------------ */

static void
gst_ml_dec_set_property (GObject *object, guint prop_id, const GValue *value,
    GParamSpec *pspec)
{
  GstMLDec *self = GST_ML_DEC (object);

  switch (prop_id) {
    case PROP_REQUIRE_HARDWARE:
      self->require_hardware = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_dec_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLDec *self = GST_ML_DEC (object);

  switch (prop_id) {
    case PROP_REQUIRE_HARDWARE:
      g_value_set_boolean (value, self->require_hardware);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_dec_finalize (GObject *object)
{
  GstMLDec *self = GST_ML_DEC (object);

  destroy_session (self);
  g_mutex_clear (&self->out_lock);
  G_OBJECT_CLASS (gst_ml_dec_parent_class)->finalize (object);
}

static void
gst_ml_dec_class_init (GstMLDecClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstVideoDecoderClass *dec_class = GST_VIDEO_DECODER_CLASS (klass);

  GST_DEBUG_CATEGORY_INIT (gst_ml_dec_debug, "mldec", 0,
      "MLStream VideoToolbox decoder");

  gobject_class->set_property = gst_ml_dec_set_property;
  gobject_class->get_property = gst_ml_dec_get_property;
  gobject_class->finalize = gst_ml_dec_finalize;

  g_object_class_install_property (gobject_class, PROP_REQUIRE_HARDWARE,
      g_param_spec_boolean ("require-hardware", "Require hardware",
          "Fail instead of falling back to the software decoder",
          DEFAULT_REQUIRE_HARDWARE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream VideoToolbox decoder", "Codec/Decoder/Video/Hardware",
      "Decodes H.264/HEVC to zero-copy CVPixelBuffer memory", "MLStream");

  dec_class->set_format = GST_DEBUG_FUNCPTR (gst_ml_dec_set_format);
  dec_class->handle_frame = GST_DEBUG_FUNCPTR (gst_ml_dec_handle_frame);
  dec_class->drain = GST_DEBUG_FUNCPTR (gst_ml_dec_drain);
  dec_class->finish = GST_DEBUG_FUNCPTR (gst_ml_dec_finish);
  dec_class->flush = GST_DEBUG_FUNCPTR (gst_ml_dec_flush);
  dec_class->stop = GST_DEBUG_FUNCPTR (gst_ml_dec_stop);
  dec_class->decide_allocation =
      GST_DEBUG_FUNCPTR (gst_ml_dec_decide_allocation);
}

static void
gst_ml_dec_init (GstMLDec *self)
{
  g_mutex_init (&self->out_lock);
  g_queue_init (&self->out_queue);
  g_queue_init (&self->reorder_queue);
  self->last_dts = GST_CLOCK_TIME_NONE;
  self->out_format = GST_VIDEO_FORMAT_NV12;
  self->require_hardware = DEFAULT_REQUIRE_HARDWARE;

  gst_video_decoder_set_packetized (GST_VIDEO_DECODER (self), TRUE);
  gst_video_decoder_set_needs_format (GST_VIDEO_DECODER (self), TRUE);
}
