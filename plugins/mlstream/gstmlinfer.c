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
 * frame. text-rows=2|auto reads an object with two lines of text, like the
 * plate of a motorbike, as two inputs.
 *
 * In a flow (docs/FLOW_CONTRACT.md) the element is one node: it looks at the
 * frames and objects that have a mark of in-marks, marks what goes on (what
 * came in and what it found) with out-port, and with value-name leaves its
 * result as a named value too. overrides replaces keys of the config file,
 * roi and crop-pad say where to look.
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
#include "mltextrows.h"

#include <dispatch/dispatch.h>
#include <string.h>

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
  PROP_OVERRIDES,
  PROP_IN_MARKS,
  PROP_OUT_PORT,
  PROP_MARK_THRESHOLD,
  PROP_VALUE_NAME,
  PROP_ROI,
  PROP_CROP_PAD,
};

#define DEFAULT_CROP_PAD 0.0
/* text-rows=auto: wider objects have one line */
#define TWO_ROWS_MAX_RATIO 3.0f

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

/* Trackers of two branches both count from 1: the model that found the object
 * is part of the key. */
typedef struct {
  guint source_id;
  gint component_id;
  guint64 object_id;
} CacheKey;

typedef struct {
  gint64 frame_num;             /* frame the results were computed on */
  guint64 seen_batch;           /* last batch the object was seen in */
  GArray *cls;                  /* MLClassification of this component */
} CacheEntry;

static CacheKey
cache_key (const MLFrameMeta *f, const MLObjectMeta *o)
{
  return (CacheKey) { .source_id = f->source_id,
    .component_id = o->unique_component_id, .object_id = o->object_id
  };
}

static guint
cache_key_hash (gconstpointer p)
{
  const CacheKey *k = p;
  return (guint) (k->object_id * 2654435761u) ^ k->source_id ^
      ((guint) k->component_id << 16);
}

static gboolean
cache_key_equal (gconstpointer a, gconstpointer b)
{
  const CacheKey *x = a, *y = b;
  return x->source_id == y->source_id && x->object_id == y->object_id &&
      x->component_id == y->component_id;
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
  CacheKey key = cache_key (f, o);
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
  CacheKey key = cache_key (f, o);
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

static gboolean
cache_entry_of_source (gpointer key, gpointer value, gpointer data)
{
  (void) value;
  return ((CacheKey *) key)->source_id == GPOINTER_TO_UINT (data);
}

/* A source whose frame numbers go back has started again, and so have the ids
 * of its objects. */
static void
check_restart (GstMLInfer *self, const MLFrameMeta *f)
{
  gpointer key = GUINT_TO_POINTER (f->source_id), last;

  if (g_hash_table_lookup_extended (self->last_frame, key, NULL, &last) &&
      f->frame_num < (gint64) GPOINTER_TO_SIZE (last))
    g_hash_table_foreach_remove (self->cache, cache_entry_of_source, key);
  g_hash_table_insert (self->last_frame, key,
      GSIZE_TO_POINTER ((gsize) MAX (f->frame_num, 0)));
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
  if (self->last_frame)
    g_hash_table_remove_all (self->last_frame);
  ml_infer_config_clear (&self->config);
}

/* The names in [detector] filter-class-names must be the model's. */
static gboolean
check_class_names (GstMLInfer *self, GError **error)
{
  gchar **names = g_key_file_get_string_list (self->config.kf, "detector",
      "filter-class-names", NULL, NULL);
  gboolean ok = TRUE;

  for (gchar **s = names; ok && s && *s; s++) {
    g_strstrip (*s);
    ok = self->labels && g_strv_contains ((const gchar * const *)
        self->labels, *s);
    if (!ok)
      g_set_error (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
          "[detector] filter-class-names: this model has no class '%s'", *s);
  }
  g_strfreev (names);
  return ok;
}

/* json NULL or empty: no region, *places NULL. */
static gboolean
read_roi (const gchar *json, MLFlowPlaces **places, GError **error)
{
  JsonNode *root;
  GError *err = NULL;

  *places = NULL;
  if (!json || !*json)
    return TRUE;
  root = json_from_string (json, &err);
  if (!err)
    *places = ml_flow_places_new (root, 2, 2, &err);
  if (root)
    json_node_unref (root);
  if (err)
    g_propagate_prefixed_error (error, err, "roi: ");
  return *places != NULL;
}

static gboolean
gst_ml_infer_start (GstBaseTransform *trans)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  GError *err = NULL;
  GstVideoFormat in_fmt;
  MLInferInputInfo info;
  MLFlowPlaces *places = NULL;
  gchar *roi;
  gint64 t0 = g_get_monotonic_time ();

  if (!self->config_file) {
    GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
        ("config-file property not set"));
    return FALSE;
  }
  if (!ml_infer_config_load (&self->config, self->config_file,
          self->overrides, &err))
    goto error;

  if (self->config.process_mode == ML_PROCESS_SECONDARY &&
      !self->config.metal_scaler) {
    g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "process-mode=secondary needs scaler=metal (object crops)");
    goto error;
  }
  if (self->config.text_rows != ML_TEXT_ROWS_1 &&
      (self->config.process_mode != ML_PROCESS_SECONDARY ||
          !g_str_equal (self->config.network_type, "ctc"))) {
    g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "text-rows needs network-type=ctc and process-mode=secondary");
    goto error;
  }
  if (self->value_name && self->out_port < 0) {
    g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "value-name needs out-port");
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
  if (!check_class_names (self, &err))
    goto error;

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

  GST_OBJECT_LOCK (self);
  roi = g_strdup (self->roi);
  self->running = read_roi (roi, &places, &err);
  if (self->running && places && !self->config.metal_scaler)
    self->running = FALSE;
  if (self->running)
    self->roi_places = places;
  GST_OBJECT_UNLOCK (self);
  g_free (roi);
  if (!self->running) {
    g_clear_pointer (&places, ml_flow_places_unref);
    if (!err)
      g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
          "roi needs scaler=metal");
    goto error;
  }

  GST_INFO_OBJECT (self, "ready in %.2f s: %s (%s, %s, %s), %u labels",
      (g_get_monotonic_time () - t0) / 1e6, self->config.model_location,
      self->config.backend, self->config.network_type,
      self->config.process_mode == ML_PROCESS_PRIMARY ? "primary" :
      "secondary", self->labels ? g_strv_length (self->labels) : 0);
  return TRUE;

error:
  GST_ELEMENT_ERROR_WITH_DETAILS (self, RESOURCE, SETTINGS, (NULL),
      ("%s: %s", self->config_file, err ? err->message : "unknown error"),
      ("ml-code", G_TYPE_STRING, err && g_error_matches (err,
              GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED) ? "model-load" :
          "model-kind", NULL));
  g_clear_error (&err);
  release_resources (self);
  return FALSE;
}

static gboolean
gst_ml_infer_stop (GstBaseTransform *trans)
{
  GstMLInfer *self = GST_ML_INFER (trans);

  GST_OBJECT_LOCK (self);
  self->running = FALSE;
  g_clear_pointer (&self->roi_places, ml_flow_places_unref);
  GST_OBJECT_UNLOCK (self);
  release_resources (self);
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
  MLRect rois[ML_MAX_BATCH_SIZE];       /* primary: where to look */
  gfloat crop_pad;              /* secondary: part of the width and height */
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

/* The inputs of one frame, run CROP_BATCH at a time. */
typedef struct {
  OutputCtx ctx;
  guint k;                      /* slot of the frame */
  CVPixelBufferRef src;
  MLRect rois[CROP_BATCH];
  guint n;
} InputQueue;

static gboolean
queue_run (InputQueue *q, gchar **error)
{
  guint n = q->n;

  q->n = 0;
  return n == 0 || run_inputs (q->ctx.self, q->k, q->src, &q->ctx, q->rois,
      n, error);
}

static gboolean
queue_add (InputQueue *q, MLObjectMeta *o, const MLRect *roi, gchar **error)
{
  q->rois[q->n] = *roi;
  q->ctx.objects[q->n++] = o;
  return q->n < CROP_BATCH || queue_run (q, error);
}

/* An object whose text may have two lines. Each reading goes to an object of
 * its own that is in no frame. */
typedef struct {
  MLObjectMeta *object;
  MLObjectMeta *whole;          /* NULL: text-rows=2 */
  MLObjectMeta *top, *bottom;
} TwoRows;

static gboolean
queue_two_rows (InputQueue *q, MLObjectMeta *o, const MLRect *roi,
    GArray *readings, gchar **error)
{
  GstMLInfer *self = q->ctx.self;
  MLBatchMeta *batch = q->ctx.frame->batch;
  MLRect rows[2];
  TwoRows r = { o, NULL, NULL, NULL };

  ml_text_rows_find (q->src, roi, rows);
  if (self->config.text_rows == ML_TEXT_ROWS_AUTO)
    r.whole = ml_batch_meta_acquire_object (batch);
  r.top = ml_batch_meta_acquire_object (batch);
  r.bottom = ml_batch_meta_acquire_object (batch);
  g_array_append_val (readings, r);
  if (r.whole && !queue_add (q, r.whole, roi, error))
    return FALSE;
  return queue_add (q, r.top, &rows[0], error) &&
      queue_add (q, r.bottom, &rows[1], error);
}

/* The surer reading becomes the object's. Two lines are as sure as the less
 * sure one, and need a text on both. */
static void
join_rows (GstMLInfer *self, MLFrameMeta *f, const TwoRows *r)
{
  const MLClassification *one = NULL, *top, *bottom;
  MLClassification both;

  if (r->whole && ml_object_meta_get_num_classifications (r->whole))
    one = ml_object_meta_get_classification (r->whole, 0);
  ml_object_meta_clear_classifications (r->object, self->config.unique_id);
  if (ml_object_meta_get_num_classifications (r->top) &&
      ml_object_meta_get_num_classifications (r->bottom)) {
    top = ml_object_meta_get_classification (r->top, 0);
    bottom = ml_object_meta_get_classification (r->bottom, 0);
    both = *top;
    both.confidence = MIN (top->confidence, bottom->confidence);
    if (!one || both.confidence > one->confidence) {
      gchar *text = g_strconcat (top->label, " ", bottom->label, NULL);
      /* cut between two characters */
      gsize len = MIN (strlen (text), sizeof (both.label) - 1);
      while (len > 0 && ((guchar) text[len] & 0xC0) == 0x80)
        len--;
      text[len] = '\0';
      g_strlcpy (both.label, text, sizeof (both.label));
      g_free (text);
      one = &both;
    }
  }
  if (one)
    ml_object_meta_add_classification (r->object, one);
  if (self->use_cache && r->object->object_id != ML_UNTRACKED_OBJECT_ID)
    cache_store (self, f, r->object);
}

static gboolean
came_in (const GstMLInfer *self, const MLObjectMeta *o)
{
  return !self->in_marks || ml_object_meta_has_mark (o, self->in_marks);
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
  InputQueue q = { { self, f, {NULL}, {{0}} }, (guint) k, src, {{0}}, 0 };
  GArray *readings = NULL;      /* TwoRows */
  gchar *error = NULL;
  gboolean ok = TRUE;
  guint n_obj;

  if (self->config.process_mode == ML_PROCESS_PRIMARY) {
    if (!run_inputs (self, k, src, &q.ctx, &job->rois[k], 1, &error))
      job_fail (job, error);
    else
      f->infer_done = TRUE;
    return;
  }

  /* secondary: the objects present now (a secondary detector adds
   * children while we go) */
  n_obj = ml_frame_meta_get_num_objects (f);
  for (guint i = 0; ok && i < n_obj; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    gfloat x0, y0, x1, y1, px = o->rect.width * job->crop_pad,
        py = o->rect.height * job->crop_pad;
    /* sizes in a flow are in pixels of the source */
    MLRect size = self->out_port >= 0 ? ml_flow_rect_to_source (f,
        &o->rect) : o->rect, roi;

    if (!came_in (self, o) ||
        !ml_infer_config_wants_object (&self->config, o, &size))
      continue;
    if (self->use_cache && o->object_id != ML_UNTRACKED_OBJECT_ID &&
        cache_apply (self, f, o))
      continue;
    if (job->cache_only)
      continue;

    x0 = CLAMP (o->rect.left - px, 0.0f, fw);
    y0 = CLAMP (o->rect.top - py, 0.0f, fh);
    x1 = CLAMP (o->rect.left + o->rect.width + px, 0.0f, fw);
    y1 = CLAMP (o->rect.top + o->rect.height + py, 0.0f, fh);
    if (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
      continue;
    roi = (MLRect) { x0, y0, x1 - x0, y1 - y0 };
    if (roi.height >= 2.0f && (self->config.text_rows == ML_TEXT_ROWS_2 ||
            (self->config.text_rows == ML_TEXT_ROWS_AUTO &&
                roi.width < TWO_ROWS_MAX_RATIO * roi.height))) {
      if (!readings)
        readings = g_array_new (FALSE, FALSE, sizeof (TwoRows));
      ok = queue_two_rows (&q, o, &roi, readings, &error);
    } else {
      ok = queue_add (&q, o, &roi, &error);
    }
  }
  if (!ok || !queue_run (&q, &error))
    job_fail (job, error);

  for (guint i = 0; readings && i < readings->len; i++) {
    TwoRows *r = &g_array_index (readings, TwoRows, i);
    if (!error)
      join_rows (self, f, r);
    if (r->whole)
      ml_batch_meta_release_object (r->whole);
    ml_batch_meta_release_object (r->top);
    ml_batch_meta_release_object (r->bottom);
  }
  if (readings)
    g_array_unref (readings);
}

/* Where to look on each frame of the job. */
static void
place_inputs (GstMLInfer *self, BatchJob *job, guint n)
{
  MLFlowPlaces *places;

  GST_OBJECT_LOCK (self);
  places = self->roi_places ? ml_flow_places_ref (self->roi_places) : NULL;
  job->crop_pad = (gfloat) (self->crop_pad / 100.0);
  GST_OBJECT_UNLOCK (self);

  for (guint i = 0; i < n; i++) {
    MLFrameMeta *f = job->frames[i];
    CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (job->buf, f->batch_id);
    gfloat w = CVPixelBufferGetWidth (pb), h = CVPixelBufferGetHeight (pb);
    const MLFlowPoint *p;
    MLFlowPoint a, b;
    guint n_points;

    job->rois[i] = (MLRect) { 0, 0, w, h };
    p = places ? ml_flow_places_get (places, f->source_id, &n_points) : NULL;
    if (!p)
      continue;
    a = ml_flow_point_to_frame (f, p[0]);
    b = ml_flow_point_to_frame (f, p[1]);
    job->rois[i].left = CLAMP (MIN (a.x, b.x), 0.0f, w - 1.0f);
    job->rois[i].top = CLAMP (MIN (a.y, b.y), 0.0f, h - 1.0f);
    job->rois[i].width = CLAMP (ABS (a.x - b.x), 1.0f, w -
        job->rois[i].left);
    job->rois[i].height = CLAMP (ABS (a.y - b.y), 1.0f, h -
        job->rois[i].top);
  }
  ml_flow_places_unref (places);
}

/* The surest result of this model. */
static const MLClassification *
best_result (const GstMLInfer *self, const MLFrameMeta *f,
    const MLObjectMeta *o)
{
  const MLClassification *best = NULL;
  guint n = o ? ml_object_meta_get_num_classifications (o) :
      ml_frame_meta_get_num_classifications (f);

  for (guint i = 0; i < n; i++) {
    const MLClassification *c = o ? ml_object_meta_get_classification (o,
        i) : ml_frame_meta_get_classification (f, i);
    if (c->unique_component_id == self->config.unique_id &&
        (!best || c->confidence > best->confidence))
      best = c;
  }
  return best;
}

static void
set_value (GstMLInfer *self, GQuark name, MLFrameMeta *f, MLObjectMeta *o)
{
  const MLClassification *c = best_result (self, f, o);
  gchar number[16];
  const gchar *text;

  if (!c)
    return;
  g_snprintf (number, sizeof (number), "%d", c->class_id);
  text = c->label[0] ? c->label : number;
  if (o)
    ml_object_meta_set_text (o, name, self->out_port, text, c->confidence);
  else
    ml_frame_meta_set_text (f, name, self->out_port, text, c->confidence);
}

/* How much of the smaller box lies in the other one. */
static gfloat
shared_part (const MLRect *a, const MLRect *b)
{
  gfloat w = MIN (a->left + a->width, b->left + b->width) - MAX (a->left,
      b->left);
  gfloat h = MIN (a->top + a->height, b->top + b->height) - MAX (a->top,
      b->top);
  gfloat small = MIN (a->width * a->height, b->width * b->height);

  return w > 0 && h > 0 && small > 0 ? w * h / small : 0;
}

/* Does a stand nearer to the camera than b? Its box ends lower; if both end
 * at about the same height, it is the smaller one. */
static gboolean
is_nearer (const MLRect *a, const MLRect *b)
{
  gfloat lower = a->top + a->height - b->top - b->height;

  if (ABS (lower) > 0.05f * MIN (a->height, b->height))
    return lower > 0;
  return a->width * a->height < b->width * b->height;
}

/* The box of a bus reaches over the car before it, so the model finds the
 * plate of the car in both crops. It belongs to the one that stands nearer. */
static gboolean
is_of_other (GstMLInfer *self, const MLFrameMeta *f, guint n_before,
    const MLObjectMeta *o)
{
  if (!o->parent || o->unique_component_id != self->config.unique_id)
    return FALSE;
  for (guint i = n_before; i < ml_frame_meta_get_num_objects (f); i++) {
    const MLObjectMeta *other = ml_frame_meta_get_object (f, i);

    if (other->parent && other->parent != o->parent &&
        other->unique_component_id == o->unique_component_id &&
        other->class_id == o->class_id &&
        shared_part (&o->rect, &other->rect) >= 0.5f &&
        is_nearer (&other->parent->rect, &o->parent->rect))
      return TRUE;
  }
  return FALSE;
}

/* What came in and what the model found (the objects from n_before on) goes
 * out. */
static void
pass_on (GstMLInfer *self, MLFrameMeta *f, guint n_before)
{
  GQuark name = self->value_name ? g_quark_from_string (self->value_name) :
      0;

  ml_frame_meta_mark (f, self->out_port);
  if (name && self->config.process_mode == ML_PROCESS_PRIMARY)
    set_value (self, name, f, NULL);
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    if (i < n_before ? !came_in (self, o) : o->confidence <
        self->mark_threshold || is_of_other (self, f, n_before, o))
      continue;
    ml_object_meta_mark (o, self->out_port);
    if (name && self->config.process_mode == ML_PROCESS_SECONDARY)
      set_value (self, name, f, o);
  }
}

/* After a seek everything starts again, also the turn of the interval. */
static gboolean
gst_ml_infer_sink_event (GstBaseTransform *trans, GstEvent *event)
{
  GstMLInfer *self = GST_ML_INFER (trans);

  if (GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP) {
    g_mutex_lock (&self->cache_lock);
    if (self->cache)
      g_hash_table_remove_all (self->cache);
    if (self->last_frame)
      g_hash_table_remove_all (self->last_frame);
    g_mutex_unlock (&self->cache_lock);
    self->batch_counter = 0;
  }
  return GST_BASE_TRANSFORM_CLASS (gst_ml_infer_parent_class)->sink_event
      (trans, event);
}

static GstFlowReturn
gst_ml_infer_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLInfer *self = GST_ML_INFER (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  guint interval = self->interval_override >= 0 ?
      (guint) self->interval_override : self->config.interval;
  BatchJob job = { .self = self, .buf = buf };
  guint n_before[ML_MAX_BATCH_SIZE];
  MLFrameMeta *in[ML_MAX_BATCH_SIZE];
  gboolean skip;
  guint64 counter;
  guint n = 0, n_in = 0;

  if (!batch) {
    if (!self->warned_no_meta) {
      GST_ELEMENT_WARNING (self, STREAM, FORMAT, (NULL),
          ("no MLBatchMeta: put mlstreammux before mlinfer"));
      self->warned_no_meta = TRUE;
    }
    return GST_FLOW_OK;
  }

  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch) &&
      n_in < ML_MAX_BATCH_SIZE; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    if (self->use_cache)
      check_restart (self, f);
    if (self->in_marks && !ml_frame_meta_has_mark (f, self->in_marks))
      continue;
    n_before[n_in] = ml_frame_meta_get_num_objects (f);
    in[n_in++] = f;
    if (ml_buffer_peek_pixel_buffer (buf, f->batch_id))
      job.frames[n++] = f;
  }
  /* a branch without pictures: does not count for the interval */
  if (self->in_marks && n_in == 0)
    return GST_FLOW_OK;

  /* interval N: infer one batch, skip the next N (cached classifier
   * results are still attached on skipped batches). */
  counter = self->batch_counter++;
  skip = interval && (counter % (interval + 1)) != 0;
  job.cache_only = skip;

  if (self->use_cache && counter % 256 == 0) {
    g_mutex_lock (&self->cache_lock);
    g_hash_table_foreach_remove (self->cache, cache_entry_idle, &counter);
    g_mutex_unlock (&self->cache_lock);
  }

  if (n > 0 && (!skip || self->use_cache)) {
    place_inputs (self, &job, n);
    dispatch_apply_f (n, dispatch_get_global_queue
        (QOS_CLASS_USER_INITIATED, 0), &job, process_frame);
  }

  if (job.error) {
    GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL), ("%s", job.error));
    g_free (job.error);
    return GST_FLOW_ERROR;
  }
  /* mltracker must know whose objects are missing on this frame */
  if (!skip && self->config.unique_id >= 0 && self->config.unique_id < 64)
    for (guint i = 0; i < n; i++)
      ml_frame_meta_set_ran (job.frames[i], self->config.unique_id);
  if (self->out_port >= 0)
    for (guint i = 0; i < n_in; i++)
      pass_on (self, in[i], n_before[i]);
  return GST_FLOW_OK;
}

/* ------------------------------------------------------------------------ */

/* While running: used from the next batch on, or the old region stays. */
static void
set_roi (GstMLInfer *self, const gchar *json)
{
  MLFlowPlaces *places = NULL;
  GError *err = NULL;
  gboolean running;

  GST_OBJECT_LOCK (self);
  running = self->running;
  if (running && json && *json && !self->config.metal_scaler)
    g_set_error (&err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "roi needs scaler=metal");
  if (!running || (!err && read_roi (json, &places, &err))) {
    g_free (self->roi);
    self->roi = g_strdup (json);
    if (running) {
      ml_flow_places_unref (self->roi_places);
      self->roi_places = places;
    }
  }
  GST_OBJECT_UNLOCK (self);
  if (err) {
    GST_ELEMENT_WARNING (self, RESOURCE, SETTINGS, ("%s", err->message),
        ("roi not changed"));
    g_error_free (err);
  }
}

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
    case PROP_OVERRIDES:
      g_free (self->overrides);
      self->overrides = g_value_dup_string (value);
      break;
    case PROP_IN_MARKS:
      self->in_marks = g_value_get_uint64 (value);
      break;
    case PROP_OUT_PORT:
      self->out_port = g_value_get_int (value);
      break;
    case PROP_MARK_THRESHOLD:
      self->mark_threshold = g_value_get_float (value);
      break;
    case PROP_VALUE_NAME:
      g_free (self->value_name);
      self->value_name = g_value_dup_string (value);
      if (self->value_name && !*self->value_name)
        g_clear_pointer (&self->value_name, g_free);
      break;
    case PROP_ROI:
      set_roi (self, g_value_get_string (value));
      break;
    case PROP_CROP_PAD:
      GST_OBJECT_LOCK (self);
      self->crop_pad = g_value_get_double (value);
      GST_OBJECT_UNLOCK (self);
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
    case PROP_OVERRIDES:
      g_value_set_string (value, self->overrides);
      break;
    case PROP_IN_MARKS:
      g_value_set_uint64 (value, self->in_marks);
      break;
    case PROP_OUT_PORT:
      g_value_set_int (value, self->out_port);
      break;
    case PROP_MARK_THRESHOLD:
      g_value_set_float (value, self->mark_threshold);
      break;
    case PROP_VALUE_NAME:
      g_value_set_string (value, self->value_name);
      break;
    case PROP_ROI:
      GST_OBJECT_LOCK (self);
      g_value_set_string (value, self->roi);
      GST_OBJECT_UNLOCK (self);
      break;
    case PROP_CROP_PAD:
      GST_OBJECT_LOCK (self);
      g_value_set_double (value, self->crop_pad);
      GST_OBJECT_UNLOCK (self);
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
  g_hash_table_destroy (self->last_frame);
  g_mutex_clear (&self->cache_lock);
  g_free (self->config_file);
  g_free (self->overrides);
  g_free (self->value_name);
  g_free (self->roi);
  ml_flow_places_unref (self->roi_places);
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
  g_object_class_install_property (gobject_class, PROP_OVERRIDES,
      g_param_spec_string ("overrides", "Overrides",
          "Keys that replace those of the config file, a JSON object of "
          "groups: {\"detector\":{\"threshold\":0.4}}; null removes a key",
          NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_IN_MARKS,
      g_param_spec_uint64 ("in-marks", "In marks",
          "Look at frames and objects with one of these marks (bit N: output "
          "port N of an earlier node of a flow; 0: everything)", 0,
          G_MAXUINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_OUT_PORT,
      g_param_spec_int ("out-port", "Out port",
          "Mark what goes on with this output port, unique in the flow (-1: "
          "not in a flow). input-object-min-* are in pixels of the source "
          "then", -1, 63, -1, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_MARK_THRESHOLD,
      g_param_spec_float ("mark-threshold", "Mark threshold",
          "Detector: objects with a lower score stay on the frame without the "
          "mark of out-port. Only an mltracker right behind takes them, to "
          "continue its tracks (0: mark all)", 0.0f, 1.0f, 0.0f,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_VALUE_NAME,
      g_param_spec_string ("value-name", "Value name",
          "Classifier and ctc: leave the surest result as a value with this "
          "name too (needs out-port)", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (gobject_class, PROP_ROI,
      g_param_spec_string ("roi", "Region",
          "Primary: look at this part of the picture only, two corners for "
          "each source, 0..1 of the source's picture: "
          "{\"*\":[[0.2,0.5],[0.8,1]]}", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_PLAYING));
  g_object_class_install_property (gobject_class, PROP_CROP_PAD,
      g_param_spec_double ("crop-pad", "Crop pad",
          "Secondary: look this much around each object, in percent of its "
          "width and height on each side", 0.0, 100.0, DEFAULT_CROP_PAD,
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
  trans_class->sink_event = GST_DEBUG_FUNCPTR (gst_ml_infer_sink_event);
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_infer_transform_ip);
}

static void
gst_ml_infer_init (GstMLInfer *self)
{
  self->interval_override = -1;
  self->out_port = -1;
  self->crop_pad = DEFAULT_CROP_PAD;
  self->last_frame = g_hash_table_new (g_direct_hash, g_direct_equal);
  g_mutex_init (&self->cache_lock);
  self->cache = g_hash_table_new_full (cache_key_hash, cache_key_equal,
      g_free, cache_entry_free);
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
