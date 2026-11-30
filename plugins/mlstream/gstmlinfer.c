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
 * Preprocess: VTPixelTransferSession scales the whole frame (letterbox or
 * stretch, per config) into a pooled image of the model's input size and
 * pixel format. Backend: Core ML (all frames of the batch in one
 * predictionsFromBatch call). In place: pixels are not modified.
 */
#include "gstmlinfer.h"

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
  g_clear_pointer (&self->detections, ml_detection_list_free);
  if (self->transfer) {
    VTPixelTransferSessionInvalidate (self->transfer);
    CFRelease (self->transfer);
    self->transfer = NULL;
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

  if (VTPixelTransferSessionCreate (kCFAllocatorDefault, &self->transfer) !=
      noErr) {
    g_set_error (&err, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED,
        "VTPixelTransferSessionCreate failed");
    goto error;
  }
  VTSessionSetProperty (self->transfer,
      kVTPixelTransferPropertyKey_ScalingMode,
      self->config.letterbox ? kVTScalingMode_Letterbox :
      kVTScalingMode_Normal);

  self->detections = ml_detection_list_new ();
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
  MLFrameMeta **frames;
  MLNetworkInfo *nets;
} OutputCtx;

/* Backend callback: tensors of input `index` -> objects on its frame. */
static void
on_output (guint index, const MLTensor *tensors, guint n_tensors,
    gpointer user_data)
{
  OutputCtx *ctx = user_data;
  GstMLInfer *self = ctx->self;
  MLFrameMeta *frame = ctx->frames[index];
  const MLNetworkInfo *net = &ctx->nets[index];

  ml_detection_list_clear (self->detections);
  if (!self->parser (tensors, n_tensors, net, &self->config.detector,
          self->detections)) {
    GST_WARNING_OBJECT (self, "parser '%s' rejected the model output",
        self->config.parser);
    return;
  }

  for (guint i = 0; i < ml_detection_list_len (self->detections); i++) {
    const MLDetection *d = ml_detection_list_get (self->detections, i);
    MLObjectMeta *o;
    MLRect r;

    if (!ml_infer_config_keeps_class (&self->config, d->class_id))
      continue;
    r = ml_network_info_to_frame (net, &d->rect);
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

static GstFlowReturn
gst_ml_infer_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  guint interval = self->interval_override >= 0 ?
      (guint) self->interval_override : self->config.interval;
  MLFrameMeta *frames[ML_MAX_BATCH_SIZE];
  MLNetworkInfo nets[ML_MAX_BATCH_SIZE];
  CVPixelBufferRef inputs[ML_MAX_BATCH_SIZE];
  GstMemory *input_mems[ML_MAX_BATCH_SIZE];
  guint n = 0;
  GstFlowReturn ret = GST_FLOW_OK;
  GError *err = NULL;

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

  /* Preprocess: whole frame -> model input image. */
  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch); i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    CVPixelBufferRef src = ml_buffer_peek_pixel_buffer (buf, f->batch_id);
    GstMemory *mem;
    MLRect roi;

    if (!src)
      continue;
    mem = ml_pixel_buffer_pool_acquire (self->input_pool);
    if (!mem) {
      ret = GST_FLOW_ERROR;
      goto done;
    }
    if (VTPixelTransferSessionTransferImage (self->transfer, src,
            ml_pixel_buffer_memory_get_pixel_buffer (mem)) != noErr) {
      gst_memory_unref (mem);
      GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL),
          ("preprocessing (VTPixelTransfer) failed"));
      ret = GST_FLOW_ERROR;
      goto done;
    }

    roi = (MLRect) {
    0, 0, CVPixelBufferGetWidth (src), CVPixelBufferGetHeight (src)};
    ml_network_info_init (&nets[n], ml_infer_backend_input_width
        (self->backend), ml_infer_backend_input_height (self->backend), &roi,
        self->config.letterbox);
    frames[n] = f;
    input_mems[n] = mem;
    inputs[n] = ml_pixel_buffer_memory_get_pixel_buffer (mem);
    n++;
  }

  if (n > 0) {
    OutputCtx ctx = { self, frames, nets };
    if (!ml_infer_backend_predict (self->backend, inputs, n, on_output, &ctx,
            &err)) {
      GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL), ("%s", err->message));
      g_clear_error (&err);
      ret = GST_FLOW_ERROR;
    }
  }

done:
  for (guint i = 0; i < n; i++)
    gst_memory_unref (input_mems[i]);
  return ret;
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
