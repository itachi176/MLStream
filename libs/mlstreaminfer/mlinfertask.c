/*
 * MLInferTask: abstract base class, name -> GType registry, and the
 * built-in tasks (detector, classifier). See mlinfertask.h.
 */
#include "mlstream/mlinfertask.h"

#include <gst/gst.h>
#include <math.h>
#include <string.h>

G_DEFINE_ABSTRACT_TYPE (MLInferTask, ml_infer_task, G_TYPE_OBJECT);

static void
ml_infer_task_class_init (MLInferTaskClass *klass)
{
  (void) klass;
}

static void
ml_infer_task_init (MLInferTask *self)
{
  (void) self;
}

gboolean
ml_infer_task_configure (MLInferTask *self, GKeyFile *config,
    const gchar *config_path, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_TASK (self), FALSE);
  if (!ML_INFER_TASK_GET_CLASS (self)->configure)
    return TRUE;
  return ML_INFER_TASK_GET_CLASS (self)->configure (self, config, config_path,
      error);
}

gboolean
ml_infer_task_process (MLInferTask *self, const MLTensor *outputs,
    guint n_outputs, const MLInferTaskInput *input, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_TASK (self), FALSE);
  g_return_val_if_fail (ML_INFER_TASK_GET_CLASS (self)->process, FALSE);
  return ML_INFER_TASK_GET_CLASS (self)->process (self, outputs, n_outputs,
      input, error);
}

/* ---- config helpers ----------------------------------------------------- */

#define CFG_ERR(...) g_set_error (error, G_KEY_FILE_ERROR, \
    G_KEY_FILE_ERROR_INVALID_VALUE, __VA_ARGS__)

static gdouble
cfg_double (GKeyFile *kf, const gchar *g, const gchar *k, gdouble def)
{
  GError *e = NULL;
  gdouble v = g_key_file_get_double (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static gint
cfg_int (GKeyFile *kf, const gchar *g, const gchar *k, gint def)
{
  GError *e = NULL;
  gint v = g_key_file_get_integer (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static gboolean
cfg_bool (GKeyFile *kf, const gchar *g, const gchar *k, gboolean def)
{
  GError *e = NULL;
  gboolean v = g_key_file_get_boolean (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static gchar *
cfg_string (GKeyFile *kf, const gchar *g, const gchar *k, const gchar *def)
{
  gchar *v = g_key_file_get_string (kf, g, k, NULL);
  if (v) {
    g_strstrip (v);
    if (*v)
      return v;
    g_free (v);
  }
  return g_strdup (def);
}

static const gchar *
label_at (const gchar *const *labels, gint class_id)
{
  if (!labels || class_id < 0)
    return NULL;
  for (gint i = 0; labels[i]; i++)
    if (i == class_id)
      return labels[i];
  return NULL;
}

/* ======================================================================== */
/* detector                                                                 */
/* ======================================================================== */

typedef struct {
  MLInferTask parent;
  gchar *parser_name;
  MLParseDetectorFunc parser;
  MLDetectorParams params;
  gint *filter_classes;
  gsize n_filter_classes;
  /* scratch detection lists, one per concurrent process() */
  GMutex lock;
  GPtrArray *free_lists;
} MLDetectorTask;

typedef struct {
  MLInferTaskClass parent_class;
} MLDetectorTaskClass;

G_DEFINE_TYPE (MLDetectorTask, ml_detector_task, ML_TYPE_INFER_TASK);

static gboolean
detector_configure (MLInferTask *task, GKeyFile *kf, const gchar *path,
    GError **error)
{
  MLDetectorTask *self = (MLDetectorTask *) task;

  g_free (self->parser_name);
  self->parser_name = cfg_string (kf, "parser", "name", "yolo");
  self->parser = ml_infer_get_detector_parser (self->parser_name);
  if (!self->parser) {
    CFG_ERR ("%s: unknown parser '%s'", path, self->parser_name);
    return FALSE;
  }
  self->params.threshold = cfg_double (kf, "detector", "threshold", 0.25);
  self->params.nms_iou = cfg_double (kf, "detector", "nms-iou", 0.45);
  self->params.class_agnostic_nms =
      cfg_bool (kf, "detector", "class-agnostic-nms", FALSE);
  self->params.max_detections =
      (guint) MAX (0, cfg_int (kf, "detector", "max-detections", 300));
  self->params.num_classes =
      (guint) MAX (0, cfg_int (kf, "detector", "num-classes", 0));
  g_free (self->filter_classes);
  self->filter_classes = g_key_file_get_integer_list (kf, "detector",
      "filter-classes", &self->n_filter_classes, NULL);
  return TRUE;
}

static gboolean
keeps_class (MLDetectorTask *self, gint class_id)
{
  if (!self->filter_classes)
    return TRUE;
  for (gsize i = 0; i < self->n_filter_classes; i++)
    if (self->filter_classes[i] == class_id)
      return TRUE;
  return FALSE;
}

static gboolean
detector_process (MLInferTask *task, const MLTensor *outputs, guint n,
    const MLInferTaskInput *in, GError **error)
{
  MLDetectorTask *self = (MLDetectorTask *) task;
  MLDetectionList *list = NULL;
  gboolean ok;

  g_mutex_lock (&self->lock);
  if (self->free_lists->len)
    list = g_ptr_array_steal_index_fast (self->free_lists,
        self->free_lists->len - 1);
  g_mutex_unlock (&self->lock);
  if (!list)
    list = ml_detection_list_new ();
  ml_detection_list_clear (list);

  ok = self->parser (outputs, n, in->net, &self->params, list);
  if (!ok) {
    g_set_error (error, GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE,
        "parser '%s' rejected the model output", self->parser_name);
  } else {
    for (guint i = 0; i < ml_detection_list_len (list); i++) {
      const MLDetection *d = ml_detection_list_get (list, i);
      MLObjectMeta *o;
      MLRect r;

      if (!keeps_class (self, d->class_id))
        continue;
      r = ml_network_info_to_frame (in->net, &d->rect);
      if (r.width <= 0.0f || r.height <= 0.0f)
        continue;
      o = ml_batch_meta_acquire_object (in->frame->batch);
      o->unique_component_id = in->unique_id;
      o->class_id = d->class_id;
      o->confidence = d->confidence;
      o->rect = r;
      o->detector_rect = r;
      o->parent = in->object;   /* secondary detector: child object */
      ml_object_meta_set_label (o, label_at (in->labels, d->class_id));
      ml_frame_meta_add_object (in->frame, o);
    }
  }

  g_mutex_lock (&self->lock);
  g_ptr_array_add (self->free_lists, list);
  g_mutex_unlock (&self->lock);
  return ok;
}

static void
detector_finalize (GObject *obj)
{
  MLDetectorTask *self = (MLDetectorTask *) obj;

  g_free (self->parser_name);
  g_free (self->filter_classes);
  g_ptr_array_unref (self->free_lists);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (ml_detector_task_parent_class)->finalize (obj);
}

static void
ml_detector_task_class_init (MLDetectorTaskClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = detector_finalize;
  klass->parent_class.configure = detector_configure;
  klass->parent_class.process = detector_process;
}

static void
ml_detector_task_init (MLDetectorTask *self)
{
  g_mutex_init (&self->lock);
  self->free_lists = g_ptr_array_new_with_free_func ((GDestroyNotify)
      ml_detection_list_free);
  self->params.threshold = 0.25f;
  self->params.nms_iou = 0.45f;
  self->params.max_detections = 300;
  self->parser_name = g_strdup ("yolo");
  self->parser = ml_infer_get_detector_parser ("yolo");
}

/* ======================================================================== */
/* classifier                                                               */
/* ======================================================================== */

typedef enum {
  ACT_NONE,
  ACT_SOFTMAX,
  ACT_SIGMOID,
} Activation;

typedef struct {
  MLInferTask parent;
  gfloat threshold;
  guint top_k;
  Activation activation;
  gchar *output_name;
} MLClassifierTask;

typedef struct {
  MLInferTaskClass parent_class;
} MLClassifierTaskClass;

G_DEFINE_TYPE (MLClassifierTask, ml_classifier_task, ML_TYPE_INFER_TASK);

static gboolean
classifier_configure (MLInferTask *task, GKeyFile *kf, const gchar *path,
    GError **error)
{
  MLClassifierTask *self = (MLClassifierTask *) task;
  gchar *act;

  self->threshold = cfg_double (kf, "classifier", "threshold", 0.5);
  self->top_k = (guint) MAX (1, cfg_int (kf, "classifier", "top-k", 1));
  g_free (self->output_name);
  self->output_name = cfg_string (kf, "classifier", "output-name", NULL);
  act = cfg_string (kf, "classifier", "activation", "none");
  if (g_str_equal (act, "none"))
    self->activation = ACT_NONE;
  else if (g_str_equal (act, "softmax"))
    self->activation = ACT_SOFTMAX;
  else if (g_str_equal (act, "sigmoid"))
    self->activation = ACT_SIGMOID;
  else {
    CFG_ERR ("%s: [classifier] activation must be none|softmax|sigmoid",
        path);
    g_free (act);
    return FALSE;
  }
  g_free (act);
  return TRUE;
}

static gint64
tensor_numel (const MLTensor *t)
{
  gint64 n = 1;
  for (guint d = 0; d < t->ndims; d++)
    n *= t->shape[d];
  return t->ndims ? n : 0;
}

/* Offset of flat element i in a tensor whose only non-1 dimension holds
 * the classes ([C], [1, C], [1, C, 1, 1], ...). */
static gint64
class_stride (const MLTensor *t)
{
  for (guint d = 0; d < t->ndims; d++)
    if (t->shape[d] > 1)
      return t->strides[d];
  return 1;
}

static gboolean
classifier_process (MLInferTask *task, const MLTensor *outputs, guint n,
    const MLInferTaskInput *in, GError **error)
{
  MLClassifierTask *self = (MLClassifierTask *) task;
  const MLTensor *t = NULL;
  gint64 c, stride;
  gfloat *p;
  gboolean heap;

  if (self->output_name) {
    t = ml_tensors_find (outputs, n, self->output_name);
  } else {
    for (guint i = 0; i < n && !t; i++)
      if (tensor_numel (&outputs[i]) > 1)
        t = &outputs[i];
  }
  if (!t) {
    g_set_error (error, GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE,
        "classifier: no %s output", self->output_name ? self->output_name :
        "class score");
    return FALSE;
  }
  c = tensor_numel (t);
  stride = class_stride (t);
  heap = c > 4096;
  p = heap ? g_new (gfloat, c) : g_newa (gfloat, c);
  for (gint64 i = 0; i < c; i++)
    p[i] = ml_tensor_get (t, i * stride);

  if (self->activation == ACT_SOFTMAX) {
    gfloat mx = p[0], sum = 0.0f;
    for (gint64 i = 1; i < c; i++)
      mx = MAX (mx, p[i]);
    for (gint64 i = 0; i < c; i++)
      sum += (p[i] = expf (p[i] - mx));
    for (gint64 i = 0; i < c; i++)
      p[i] /= sum;
  } else if (self->activation == ACT_SIGMOID) {
    for (gint64 i = 0; i < c; i++)
      p[i] = 1.0f / (1.0f + expf (-p[i]));
  }

  /* top-k by repeated max (k is small) */
  for (guint k = 0; k < self->top_k && k < c; k++) {
    gint64 best = -1;
    MLClassification r = { 0 };
    for (gint64 i = 0; i < c; i++)
      if (p[i] >= self->threshold && (best < 0 || p[i] > p[best]))
        best = i;
    if (best < 0)
      break;
    r.unique_component_id = in->unique_id;
    r.class_id = (gint) best;
    r.confidence = p[best];
    g_strlcpy (r.label, label_at (in->labels, r.class_id) ?
        label_at (in->labels, r.class_id) : "", sizeof (r.label));
    if (in->object)
      ml_object_meta_add_classification (in->object, &r);
    else
      ml_frame_meta_add_classification (in->frame, &r);
    p[best] = -G_MAXFLOAT;
  }
  if (heap)
    g_free (p);
  return TRUE;
}

static void
classifier_finalize (GObject *obj)
{
  g_free (((MLClassifierTask *) obj)->output_name);
  G_OBJECT_CLASS (ml_classifier_task_parent_class)->finalize (obj);
}

static void
ml_classifier_task_class_init (MLClassifierTaskClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = classifier_finalize;
  klass->parent_class.configure = classifier_configure;
  klass->parent_class.process = classifier_process;
}

static void
ml_classifier_task_init (MLClassifierTask *self)
{
  self->threshold = 0.5f;
  self->top_k = 1;
}

/* ======================================================================== */
/* registry                                                                 */
/* ======================================================================== */

static GMutex reg_lock;
static GHashTable *registry;    /* name -> GType */

static void
ensure_registry (void)
{
  /* reg_lock held */
  if (registry)
    return;
  registry = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_insert (registry, g_strdup ("detector"),
      GSIZE_TO_POINTER (ML_TYPE_DETECTOR_TASK));
  g_hash_table_insert (registry, g_strdup ("classifier"),
      GSIZE_TO_POINTER (ML_TYPE_CLASSIFIER_TASK));
}

void
ml_infer_task_register (const gchar *name, GType type)
{
  g_return_if_fail (name != NULL);
  g_return_if_fail (g_type_is_a (type, ML_TYPE_INFER_TASK));
  g_mutex_lock (&reg_lock);
  ensure_registry ();
  g_hash_table_insert (registry, g_strdup (name), GSIZE_TO_POINTER (type));
  g_mutex_unlock (&reg_lock);
}

static gint
cmp_str (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const gchar **) a, *(const gchar **) b);
}

gchar **
ml_infer_task_list (void)
{
  GPtrArray *out = g_ptr_array_new ();
  GHashTableIter it;
  gpointer k;

  g_mutex_lock (&reg_lock);
  ensure_registry ();
  g_hash_table_iter_init (&it, registry);
  while (g_hash_table_iter_next (&it, &k, NULL))
    g_ptr_array_add (out, g_strdup (k));
  g_mutex_unlock (&reg_lock);
  g_ptr_array_sort (out, cmp_str);
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}

MLInferTask *
ml_infer_task_new (const gchar *name, GError **error)
{
  GType type;

  g_mutex_lock (&reg_lock);
  ensure_registry ();
  type = GPOINTER_TO_SIZE (g_hash_table_lookup (registry, name));
  g_mutex_unlock (&reg_lock);
  if (!type || G_TYPE_IS_ABSTRACT (type)) {
    gchar **names = ml_infer_task_list ();
    gchar *known = g_strjoinv (", ", names);
    g_set_error (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "unknown network-type '%s' (known: %s)", name, known);
    g_free (known);
    g_strfreev (names);
    return NULL;
  }
  return g_object_new (type, NULL);
}
