/*
 * mlinfer: model inference on batches (MLStream's nvinfer).
 *
 *   mlstreammux ! mlinfer config-file=configs/yolov8n.ini ! mltracker
 *     ! mlinfer config-file=configs/vehicle_type.ini ! mltiler ! mlosd ! ...
 *
 * Model-agnostic. The element only orchestrates; the model-specific parts
 * are objects created by name from the config file (factories, see
 * mlinferbackend.h and mlinfertask.h):
 *
 *   inputs (whole frame | object crops) --preprocess--> model input images
 *     --MLInferBackend ([model] backend=coreml)--> MLTensor[]
 *     --MLInferTask ([inference] network-type=detector|classifier|...)-->
 *     metadata (objects, classifications, ...)
 *
 * process-mode=primary: one input per frame. process-mode=secondary: one
 * input per object chosen by operate-on-gie-id / operate-on-class-ids /
 * input-object-min-width|height; crops go to the backend in batches of up to
 * CROP_BATCH. For classifiers and text recognition (ctc), results of tracked
 * objects are reused for secondary-reinfer-interval frames (and on batches
 * skipped by interval), so they cost per new object, not per object per
 * frame.
 *
 * Preprocess: the input region is letterboxed (or stretched) into a pooled
 * image of the model's input size, either on the GPU (scaler=metal,
 * default: exact MLNetworkInfo mapping, grey padding like Ultralytics) or
 * with VTPixelTransferSession (scaler=vt, black padding, primary only).
 * In place: pixels are not modified.
 *
 * Concurrency: the frames of a batch are processed in parallel with GCD
 * (dispatch_apply), each worker doing scale -> predict -> task for one
 * frame. While one frame is on the Neural Engine, others are being scaled
 * or parsed on the CPU.
 */
#include "gstmlinfer.h"

#include <dispatch/dispatch.h>

#include <mlstream/mlbatchmeta.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_infer_debug);
#define GST_CAT_DEFAULT gst_ml_infer_debug

/* secondary: crops per backend call */
#define CROP_BATCH 8
/* cache entries not seen for this many batches are dropped */
#define CACHE_MAX_IDLE 1024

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

/* ---- result cache (secondary classifiers, text recognition) ------------- */

/* Tasks whose whole result is MLClassifications on the object. */
static gboolean
task_is_cacheable (MLInferTask *task)
{
  return g_type_is_a (G_OBJECT_TYPE (task), ML_TYPE_CLASSIFIER_TASK) ||
      g_type_is_a (G_OBJECT_TYPE (task), ML_TYPE_CTC_TASK);
}

typedef struct {
  guint source_id;
  guint64 object_id;
} CacheKey;

typedef struct {
  gint64 frame_num;             /* frame the results were computed on */
  guint64 seen_batch;           /* last batch the object was seen in */
  GArray *cls;                  /* MLClassification of this component */
} CacheEntry;

static guint
cache_key_hash (gconstpointer p)
{
  const CacheKey *k = p;
  return (guint) (k->object_id * 2654435761u) ^ k->source_id;
}

static gboolean
cache_key_equal (gconstpointer a, gconstpointer b)
{
  const CacheKey *x = a, *y = b;
  return x->source_id == y->source_id && x->object_id == y->object_id;
}

static void
cache_entry_free (gpointer p)
{
  CacheEntry *e = p;
  g_array_unref (e->cls);
  g_free (e);
}

/* Results still valid for this object: copied onto it. */
static gboolean
cache_apply (GstMLInfer *self, MLFrameMeta *f, MLObjectMeta *o)
{
  CacheKey key = { f->source_id, o->object_id };
  CacheEntry *e;
  gboolean hit = FALSE;

  g_mutex_lock (&self->cache_lock);
  e = g_hash_table_lookup (self->cache, &key);
  if (e) {
    e->seen_batch = self->batch_counter;
    if (f->frame_num >= e->frame_num &&
        f->frame_num - e->frame_num < (gint64) self->config.reinfer_interval) {
      ml_object_meta_clear_classifications (o, self->config.unique_id);
      for (guint i = 0; i < e->cls->len; i++)
        ml_object_meta_add_classification (o,
            &g_array_index (e->cls, MLClassification, i));
      hit = TRUE;
    }
  }
  g_mutex_unlock (&self->cache_lock);
  return hit;
}

static void
cache_store (GstMLInfer *self, MLFrameMeta *f, MLObjectMeta *o)
{
  CacheKey key = { f->source_id, o->object_id };
  CacheEntry *e;

  g_mutex_lock (&self->cache_lock);
  e = g_hash_table_lookup (self->cache, &key);
  if (!e) {
    e = g_new0 (CacheEntry, 1);
    e->cls = g_array_new (FALSE, FALSE, sizeof (MLClassification));
    g_hash_table_insert (self->cache, g_memdup2 (&key, sizeof (key)), e);
  }
  e->frame_num = f->frame_num;
  e->seen_batch = self->batch_counter;
  g_array_set_size (e->cls, 0);
  for (guint i = 0; i < ml_object_meta_get_num_classifications (o); i++) {
    const MLClassification *c = ml_object_meta_get_classification (o, i);
    if (c->unique_component_id == self->config.unique_id)
      g_array_append_val (e->cls, *c);
  }
  g_mutex_unlock (&self->cache_lock);
}

static gboolean
cache_entry_idle (gpointer key, gpointer value, gpointer data)
{
  (void) key;
  return ((CacheEntry *) value)->seen_batch + CACHE_MAX_IDLE <
      *(guint64 *) data;
}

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

static void
release_resources (GstMLInfer *self)
{
  g_clear_object (&self->backend);
  g_clear_object (&self->task);
  g_clear_pointer (&self->labels, g_strfreev);
  g_clear_pointer (&self->input_pool, ml_pixel_buffer_pool_unref);
  g_clear_pointer (&self->preprocessor, ml_preprocessor_free);
  for (guint k = 0; k < ML_MAX_BATCH_SIZE; k++) {
    if (self->transfer[k]) {
      VTPixelTransferSessionInvalidate (self->transfer[k]);
      CFRelease (self->transfer[k]);
      self->transfer[k] = NULL;
    }
  }
  if (self->cache)
    g_hash_table_remove_all (self->cache);
  ml_infer_config_clear (&self->config);
}

static gboolean
gst_ml_infer_start (GstBaseTransform *trans)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  GError *err = NULL;
  GstVideoFormat in_fmt;
  MLInferInputInfo info;
  gint64 t0 = g_get_monotonic_time ();

  if (!self->config_file) {
    GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
        ("config-file property not set"));
    return FALSE;
  }
  if (!ml_infer_config_load (&self->config, self->config_file, &err))
    goto error;

  if (self->config.process_mode == ML_PROCESS_SECONDARY &&
      !self->config.metal_scaler) {
    g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "process-mode=secondary needs scaler=metal (object crops)");
    goto error;
  }

  /* factories: the config names the classes */
  self->task = ml_infer_task_new (self->config.network_type, &err);
  if (!self->task || !ml_infer_task_configure (self->task, self->config.kf,
          self->config.path, &err))
    goto error;
  self->backend = ml_infer_backend_new (self->config.backend, &err);
  if (!self->backend || !ml_infer_backend_load (self->backend,
          self->config.model_location, self->config.kf, &err))
    goto error;

  if (self->config.labels_file) {
    self->labels = load_labels_file (self->config.labels_file, &err);
    if (!self->labels)
      goto error;
  } else if (ml_infer_backend_get_labels (self->backend)) {
    self->labels = g_strdupv ((gchar **) ml_infer_backend_get_labels
        (self->backend));
  }

  /* results cache: classifiers and text recognition on tracked objects */
  self->use_cache = self->config.process_mode == ML_PROCESS_SECONDARY &&
      self->config.reinfer_interval > 0 && task_is_cacheable (self->task);
  if (self->config.reinfer_interval > 0 && !self->use_cache)
    GST_WARNING_OBJECT (self, "secondary-reinfer-interval only applies to "
        "secondary classifier and ctc models: ignored");

  /* Model input images: the model's size and pixel format. Core ML takes
   * BGRA for RGB image inputs and converts itself. */
  ml_infer_backend_get_input_info (self->backend, &info);
  self->in_width = info.width;
  self->in_height = info.height;
  in_fmt = ml_video_format_from_cv (info.pixel_format);
  if (in_fmt == GST_VIDEO_FORMAT_UNKNOWN)
    in_fmt = GST_VIDEO_FORMAT_BGRA;
  self->input_pool = ml_pixel_buffer_pool_new (info.width, info.height,
      in_fmt, ML_MAX_BATCH_SIZE);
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
  }
  self->batch_counter = 0;
  self->warned_no_meta = FALSE;
  self->warned_task = 0;

  GST_INFO_OBJECT (self, "ready in %.2f s: %s (%s, %s, %s), %u labels",
      (g_get_monotonic_time () - t0) / 1e6, self->config.model_location,
      self->config.backend, self->config.network_type,
      self->config.process_mode == ML_PROCESS_PRIMARY ? "primary" :
      "secondary", self->labels ? g_strv_length (self->labels) : 0);
  return TRUE;

error:
  GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS, (NULL), ("%s: %s",
          self->config_file, err ? err->message : "unknown error"));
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
  MLObjectMeta *objects[CROP_BATCH];    /* NULL: whole frame */
  MLNetworkInfo net[CROP_BATCH];
} OutputCtx;

/* Backend callback: outputs of input `index` -> task. Runs on a GCD
 * worker; each frame is touched by exactly one worker and the object pool
 * is thread-safe. */
static void
on_output (guint index, const MLTensor *tensors, guint n_tensors,
    gpointer user_data)
{
  OutputCtx *ctx = user_data;
  GstMLInfer *self = ctx->self;
  MLObjectMeta *o = ctx->objects[index];
  MLInferTaskInput in = { ctx->frame, o, &ctx->net[index],
    self->config.unique_id, (const gchar * const *) self->labels
  };
  GError *err = NULL;

  if (o)                        /* re-inferred: replace, do not append */
    ml_object_meta_clear_classifications (o, self->config.unique_id);
  if (!ml_infer_task_process (self->task, tensors, n_tensors, &in, &err)) {
    if (g_atomic_int_compare_and_exchange (&self->warned_task, 0, 1))
      GST_ELEMENT_WARNING (self, STREAM, DECODE, (NULL), ("%s: %s",
              self->config.network_type, err ? err->message : "failed"));
    g_clear_error (&err);
    return;
  }
  if (o && self->use_cache && o->object_id != ML_UNTRACKED_OBJECT_ID)
    cache_store (self, ctx->frame, o);
}

typedef struct {
  GstMLInfer *self;
  GstBuffer *buf;
  MLFrameMeta *frames[ML_MAX_BATCH_SIZE];
  gboolean cache_only;          /* batch skipped by interval */
  gchar *error;                 /* first failure (set once, atomically) */
} BatchJob;

static void
job_fail (BatchJob *job, gchar *msg)
{
  if (!g_atomic_pointer_compare_and_exchange (&job->error, NULL, msg))
    g_free (msg);
}

/* Scale up to CROP_BATCH regions of src into model inputs and run them. */
static gboolean
run_inputs (GstMLInfer *self, guint k, CVPixelBufferRef src, OutputCtx *ctx,
    const MLRect *rois, guint n, gchar **error)
{
  GstMemory *mem[CROP_BATCH] = { NULL };
  CVPixelBufferRef inputs[CROP_BATCH];
  GError *err = NULL;
  gboolean ok = FALSE;

  for (guint j = 0; j < n; j++) {
    mem[j] = ml_pixel_buffer_pool_acquire (self->input_pool);
    if (!mem[j]) {
      *error = g_strdup ("cannot get a model input image");
      goto out;
    }
    inputs[j] = ml_pixel_buffer_memory_get_pixel_buffer (mem[j]);
    ml_network_info_init (&ctx->net[j], self->in_width, self->in_height,
        &rois[j], self->config.letterbox);

    if (self->preprocessor) {
      if (!ml_preprocessor_run (self->preprocessor, src, inputs[j],
              &ctx->net[j], self->config.pad_value, &err)) {
        *error = g_strdup (err->message);
        g_clear_error (&err);
        goto out;
      }
    } else {
      if (VTPixelTransferSessionTransferImage (self->transfer[k], src,
              inputs[j]) != noErr) {
        *error = g_strdup ("preprocessing (VTPixelTransfer) failed");
        goto out;
      }
    }
  }

  if (!ml_infer_backend_predict (self->backend, inputs, n, on_output, ctx,
          &err)) {
    *error = g_strdup (err->message);
    g_clear_error (&err);
    goto out;
  }
  ok = TRUE;
out:
  for (guint j = 0; j < n; j++)
    if (mem[j])
      gst_memory_unref (mem[j]);
  return ok;
}

/* One frame: choose the inputs, then scale -> predict -> task. Slot k owns
 * transfer[k]. */
static void
process_frame (void *data, size_t k)
{
  BatchJob *job = data;
  GstMLInfer *self = job->self;
  MLFrameMeta *f = job->frames[k];
  CVPixelBufferRef src = ml_buffer_peek_pixel_buffer (job->buf, f->batch_id);
  gfloat fw = CVPixelBufferGetWidth (src), fh = CVPixelBufferGetHeight (src);
  OutputCtx ctx = { self, f, {NULL}, {{0}} };
  MLRect rois[CROP_BATCH];
  gchar *error = NULL;
  guint n_obj, m = 0;

  if (self->config.process_mode == ML_PROCESS_PRIMARY) {
    rois[0] = (MLRect) { 0, 0, fw, fh };
    if (!run_inputs (self, k, src, &ctx, rois, 1, &error))
      job_fail (job, error);
    else
      f->infer_done = TRUE;
    return;
  }

  /* secondary: the objects present now (a secondary detector adds
   * children while we go) */
  n_obj = ml_frame_meta_get_num_objects (f);
  for (guint i = 0; i < n_obj; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    gfloat x0, y0, x1, y1;

    if (!ml_infer_config_wants_object (&self->config, o))
      continue;
    if (self->use_cache && o->object_id != ML_UNTRACKED_OBJECT_ID &&
        cache_apply (self, f, o))
      continue;
    if (job->cache_only)
      continue;

    x0 = CLAMP (o->rect.left, 0.0f, fw);
    y0 = CLAMP (o->rect.top, 0.0f, fh);
    x1 = CLAMP (o->rect.left + o->rect.width, 0.0f, fw);
    y1 = CLAMP (o->rect.top + o->rect.height, 0.0f, fh);
    if (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
      continue;
    rois[m] = (MLRect) { x0, y0, x1 - x0, y1 - y0 };
    ctx.objects[m++] = o;
    if (m == CROP_BATCH) {
      if (!run_inputs (self, k, src, &ctx, rois, m, &error)) {
        job_fail (job, error);
        return;
      }
      m = 0;
    }
  }
  if (m && !run_inputs (self, k, src, &ctx, rois, m, &error))
    job_fail (job, error);
}

static GstFlowReturn
gst_ml_infer_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  guint interval = self->interval_override >= 0 ?
      (guint) self->interval_override : self->config.interval;
  BatchJob job = { self, buf, {NULL}, FALSE, NULL };
  guint64 counter;
  guint n = 0;

  if (!batch) {
    if (!self->warned_no_meta) {
      GST_ELEMENT_WARNING (self, STREAM, FORMAT, (NULL),
          ("no MLBatchMeta: put mlstreammux before mlinfer"));
      self->warned_no_meta = TRUE;
    }
    return GST_FLOW_OK;
  }

  /* interval N: infer one batch, skip the next N (cached classifier
   * results are still attached on skipped batches). */
  counter = self->batch_counter++;
  if (interval && (counter % (interval + 1)) != 0) {
    if (!self->use_cache)
      return GST_FLOW_OK;
    job.cache_only = TRUE;
  }

  if (self->use_cache && counter % 256 == 0) {
    g_mutex_lock (&self->cache_lock);
    g_hash_table_foreach_remove (self->cache, cache_entry_idle, &counter);
    g_mutex_unlock (&self->cache_lock);
  }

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
  g_hash_table_destroy (self->cache);
  g_mutex_clear (&self->cache_lock);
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
      "Runs a model on batched frames or on their objects: detector, "
      "classifier or registered task (like nvinfer)", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_infer_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_infer_stop);
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_infer_transform_ip);
}

static void
gst_ml_infer_init (GstMLInfer *self)
{
  self->interval_override = -1;
  g_mutex_init (&self->cache_lock);
  self->cache = g_hash_table_new_full (cache_key_hash, cache_key_equal,
      g_free, cache_entry_free);
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
