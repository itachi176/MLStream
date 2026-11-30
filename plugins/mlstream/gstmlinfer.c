/*
 * mlinfer — model inference on batches (MLStream's nvinfer).
 *
 *   mlstreammux ! mlinfer config-file=configs/yolov8n.ini ! mltiler ! ...
 *
 * Model-agnostic: everything model-specific lives in the config file and in
 * a named output parser (built-in or registered by the application):
 *
 *   frame --preprocess--> model input --backend--> MLTensor[]
 *         --parser--> MLDetection[] (model coords)
 *         --MLNetworkInfo--> frame coords --> MLObjectMeta
 *
 * Preprocess: the whole frame is letterboxed (or stretched) into a pooled
 * image of the model's input size, either on the GPU (scaler=metal,
 * default: exact MLNetworkInfo mapping, grey padding like Ultralytics,
 * leaves the hardware scaler to mlstreammux) or with VTPixelTransferSession
 * (scaler=vt, black padding). In place: pixels are not modified.
 *
 * Concurrency: the frames of a batch are processed in parallel with GCD
 * (dispatch_apply), each worker doing scale -> predict -> parse for one
 * frame with its own scaler session and detection list. While one frame is
 * on the Neural Engine, others are being scaled or parsed on the CPU, so
 * the ANE is not idle between frames (it serialises requests itself).
 */
#include "gstmlinfer.h"

#include <dispatch/dispatch.h>

#include <mlstream/mlbatchmeta.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_infer_debug);
#define GST_CAT_DEFAULT gst_ml_infer_debug

enum {
  PROP_0,
  PROP_CONFIG_FILE,
  PROP_INTERVAL,
};

#define CAPS GST_VIDEO_CAPS_MAKE_WITH_FEATURES \
    (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "{ NV12, BGRA }")

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS));

G_DEFINE_TYPE (GstMLInfer, gst_ml_infer, GST_TYPE_BASE_TRANSFORM);

/* ------------------------------------------------------------------------ */

static gchar **
load_labels_file (const gchar *path, GError **error)
{
  gchar *text = NULL;
  gchar **lines;

  if (!g_file_get_contents (path, &text, NULL, error))
    return NULL;
  lines = g_strsplit (g_strchomp (text), "\n", -1);
  g_free (text);
  for (gchar **l = lines; *l; l++)
    g_strstrip (*l);
  return lines;
}

static const gchar *
label_for (GstMLInfer *self, gint class_id)
{
  if (self->labels && class_id >= 0 &&
      (guint) class_id < g_strv_length (self->labels))
    return self->labels[class_id];
  return NULL;
}

static void
release_resources (GstMLInfer *self)
{
  g_clear_pointer (&self->backend, ml_infer_backend_free);
  g_clear_pointer (&self->labels, g_strfreev);
  g_clear_pointer (&self->input_pool, ml_pixel_buffer_pool_unref);
  g_clear_pointer (&self->preprocessor, ml_preprocessor_free);
  for (guint k = 0; k < ML_MAX_BATCH_SIZE; k++) {
    g_clear_pointer (&self->detections[k], ml_detection_list_free);
    if (self->transfer[k]) {
      VTPixelTransferSessionInvalidate (self->transfer[k]);
      CFRelease (self->transfer[k]);
      self->transfer[k] = NULL;
    }
  }
  ml_infer_config_clear (&self->config);
}

static gboolean
gst_ml_infer_start (GstBaseTransform *trans)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  GError *err = NULL;
  GstVideoFormat in_fmt;
  gint64 t0 = g_get_monotonic_time ();

  if (!self->config_file) {
    GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
        ("config-file property not set"));
    return FALSE;
  }
  if (!ml_infer_config_load (&self->config, self->config_file, &err))
    goto error;

  self->backend = ml_coreml_backend_new (self->config.model_location,
      self->config.compute_units, &err);
  if (!self->backend)
    goto error;

  self->parser = ml_infer_get_detector_parser (self->config.parser);

  if (self->config.labels_file) {
    self->labels = load_labels_file (self->config.labels_file, &err);
    if (!self->labels)
      goto error;
  } else if (ml_infer_backend_labels (self->backend)) {
    self->labels = g_strdupv ((gchar **) ml_infer_backend_labels
        (self->backend));
  }

  /* Model input images: the model's size and pixel format. Core ML takes
   * BGRA for RGB image inputs and converts itself. */
  in_fmt = ml_video_format_from_cv (ml_infer_backend_input_format
      (self->backend));
  if (in_fmt == GST_VIDEO_FORMAT_UNKNOWN)
    in_fmt = GST_VIDEO_FORMAT_BGRA;
  self->input_pool = ml_pixel_buffer_pool_new (ml_infer_backend_input_width
      (self->backend), ml_infer_backend_input_height (self->backend), in_fmt,
      ML_MAX_BATCH_SIZE);
  if (!self->input_pool) {
    g_set_error (&err, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED,
        "cannot allocate %s input images", gst_video_format_to_string (in_fmt));
    goto error;
  }

  if (self->config.metal_scaler) {
    self->preprocessor = ml_preprocessor_new (&err);
    if (!self->preprocessor)
      goto error;
  }

  for (guint k = 0; k < ML_MAX_BATCH_SIZE; k++) {
    if (VTPixelTransferSessionCreate (kCFAllocatorDefault,
            &self->transfer[k]) != noErr) {
      g_set_error (&err, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED,
          "VTPixelTransferSessionCreate failed");
      goto error;
    }
    VTSessionSetProperty (self->transfer[k],
        kVTPixelTransferPropertyKey_ScalingMode,
        self->config.letterbox ? kVTScalingMode_Letterbox :
        kVTScalingMode_Normal);
    self->detections[k] = ml_detection_list_new ();
  }
  self->batch_counter = 0;
  self->warned_no_meta = FALSE;

  GST_INFO_OBJECT (self, "ready in %.2f s: %s, parser=%s, %u labels",
      (g_get_monotonic_time () - t0) / 1e6, self->config.model_location,
      self->config.parser, self->labels ? g_strv_length (self->labels) : 0);
  return TRUE;

error:
  GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS, (NULL), ("%s",
          err ? err->message : "unknown error"));
  g_clear_error (&err);
  release_resources (self);
  return FALSE;
}

static gboolean
gst_ml_infer_stop (GstBaseTransform *trans)
{
  release_resources (GST_ML_INFER (trans));
  return TRUE;
}

/* ------------------------------------------------------------------------ */

typedef struct {
  GstMLInfer *self;
  MLFrameMeta *frame;
  MLNetworkInfo net;
  MLDetectionList *detections;
} OutputCtx;

/* Backend callback: tensors of one frame -> objects on that frame.
 * Runs on a GCD worker; each frame is touched by exactly one worker and
 * the object pool is thread-safe. */
static void
on_output (guint index, const MLTensor *tensors, guint n_tensors,
    gpointer user_data)
{
  OutputCtx *ctx = user_data;
  GstMLInfer *self = ctx->self;
  MLFrameMeta *frame = ctx->frame;

  (void) index;
  ml_detection_list_clear (ctx->detections);
  if (!self->parser (tensors, n_tensors, &ctx->net, &self->config.detector,
          ctx->detections)) {
    GST_WARNING_OBJECT (self, "parser '%s' rejected the model output",
        self->config.parser);
    return;
  }

  for (guint i = 0; i < ml_detection_list_len (ctx->detections); i++) {
    const MLDetection *d = ml_detection_list_get (ctx->detections, i);
    MLObjectMeta *o;
    MLRect r;

    if (!ml_infer_config_keeps_class (&self->config, d->class_id))
      continue;
    r = ml_network_info_to_frame (&ctx->net, &d->rect);
    if (r.width <= 0.0f || r.height <= 0.0f)
      continue;

    o = ml_batch_meta_acquire_object (frame->batch);
    o->unique_component_id = self->config.unique_id;
    o->class_id = d->class_id;
    o->confidence = d->confidence;
    o->rect = r;
    o->detector_rect = r;
    ml_object_meta_set_label (o, label_for (self, d->class_id));
    ml_frame_meta_add_object (frame, o);
  }
  frame->infer_done = TRUE;
}

typedef struct {
  GstMLInfer *self;
  GstBuffer *buf;
  MLFrameMeta *frames[ML_MAX_BATCH_SIZE];
  gchar *error;                 /* first failure (set once, atomically) */
} BatchJob;

static void
job_fail (BatchJob *job, gchar *msg)
{
  if (!g_atomic_pointer_compare_and_exchange (&job->error, NULL, msg))
    g_free (msg);
}

/* One frame: scale -> predict -> parse. Slot k owns transfer[k] and
 * detections[k]. */
static void
process_frame (void *data, size_t k)
{
  BatchJob *job = data;
  GstMLInfer *self = job->self;
  MLFrameMeta *f = job->frames[k];
  CVPixelBufferRef src = ml_buffer_peek_pixel_buffer (job->buf, f->batch_id);
  CVPixelBufferRef input;
  GstMemory *mem;
  OutputCtx ctx = { self, f, {0}, self->detections[k] };
  MLRect roi;
  GError *err = NULL;

  mem = ml_pixel_buffer_pool_acquire (self->input_pool);
  if (!mem) {
    job_fail (job, g_strdup ("cannot get a model input image"));
    return;
  }
  input = ml_pixel_buffer_memory_get_pixel_buffer (mem);

  roi = (MLRect) {
  0, 0, CVPixelBufferGetWidth (src), CVPixelBufferGetHeight (src)};
  ml_network_info_init (&ctx.net, ml_infer_backend_input_width
      (self->backend), ml_infer_backend_input_height (self->backend), &roi,
      self->config.letterbox);

  if (self->preprocessor) {
    if (!ml_preprocessor_run (self->preprocessor, src, input, &ctx.net,
            self->config.pad_value, &err)) {
      job_fail (job, g_strdup (err->message));
      g_clear_error (&err);
      gst_memory_unref (mem);
      return;
    }
  } else if (VTPixelTransferSessionTransferImage (self->transfer[k], src,
          input) != noErr) {
    job_fail (job, g_strdup ("preprocessing (VTPixelTransfer) failed"));
    gst_memory_unref (mem);
    return;
  }

  if (!ml_infer_backend_predict (self->backend, &input, 1, on_output, &ctx,
          &err)) {
    job_fail (job, g_strdup (err->message));
    g_clear_error (&err);
  }
  gst_memory_unref (mem);
}

static GstFlowReturn
gst_ml_infer_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  guint interval = self->interval_override >= 0 ?
      (guint) self->interval_override : self->config.interval;
  BatchJob job = { self, buf, {NULL}, NULL };
  guint n = 0;

  if (!batch) {
    if (!self->warned_no_meta) {
      GST_ELEMENT_WARNING (self, STREAM, FORMAT, (NULL),
          ("no MLBatchMeta: put mlstreammux before mlinfer"));
      self->warned_no_meta = TRUE;
    }
    return GST_FLOW_OK;
  }

  /* interval N: infer one batch, skip the next N. */
  if (interval && (self->batch_counter++ % (interval + 1)) != 0)
    return GST_FLOW_OK;

  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch) &&
      n < ML_MAX_BATCH_SIZE; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    if (ml_buffer_peek_pixel_buffer (buf, f->batch_id))
      job.frames[n++] = f;
  }
  if (n == 0)
    return GST_FLOW_OK;

  dispatch_apply_f (n, dispatch_get_global_queue (QOS_CLASS_USER_INITIATED,
          0), &job, process_frame);

  if (job.error) {
    GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL), ("%s", job.error));
    g_free (job.error);
    return GST_FLOW_ERROR;
  }
  return GST_FLOW_OK;
}

/* ------------------------------------------------------------------------ */

static void
gst_ml_infer_set_property (GObject *object, guint prop_id, const GValue *value,
    GParamSpec *pspec)
{
  GstMLInfer *self = GST_ML_INFER (object);

  switch (prop_id) {
    case PROP_CONFIG_FILE:
      g_free (self->config_file);
      self->config_file = g_value_dup_string (value);
      break;
    case PROP_INTERVAL:
      self->interval_override = g_value_get_int (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_infer_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLInfer *self = GST_ML_INFER (object);

  switch (prop_id) {
    case PROP_CONFIG_FILE:
      g_value_set_string (value, self->config_file);
      break;
    case PROP_INTERVAL:
      g_value_set_int (value, self->interval_override);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
}

static void
gst_ml_infer_finalize (GObject *object)
{
  GstMLInfer *self = GST_ML_INFER (object);

  release_resources (self);
  g_free (self->config_file);
  G_OBJECT_CLASS (gst_ml_infer_parent_class)->finalize (object);
}

static void
gst_ml_infer_class_init (GstMLInferClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);

  GST_DEBUG_CATEGORY_INIT (gst_ml_infer_debug, "mlinfer", 0,
      "MLStream inference");

  gobject_class->set_property = gst_ml_infer_set_property;
  gobject_class->get_property = gst_ml_infer_get_property;
  gobject_class->finalize = gst_ml_infer_finalize;

  g_object_class_install_property (gobject_class, PROP_CONFIG_FILE,
      g_param_spec_string ("config-file", "Config file",
          "Path to the model configuration (INI)", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_INTERVAL,
      g_param_spec_int ("interval", "Interval",
          "Batches to skip between inferences (-1 = from config file)", -1,
          G_MAXINT, -1,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_PLAYING));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream inference", "Filter/Analyzer/Video",
      "Runs a Core ML model on batched frames (like nvinfer)", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_infer_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_infer_stop);
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_infer_transform_ip);
}

static void
gst_ml_infer_init (GstMLInfer *self)
{
  self->interval_override = -1;
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
