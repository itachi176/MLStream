/*
 * Task "detector": boxes -> MLObjectMeta (children of the object when the
 * input is a crop). Output decoding by a named parser ([parser] name=...).
 *
 * [parser]   name=yolo
 * [detector] threshold nms-iou class-agnostic-nms max-detections
 *            num-classes filter-classes
 */
#include "../mlinfertask-private.h"

typedef struct {
  MLInferTask parent;
  gchar *parser_name;
  MLParseDetectorFunc parser;
  MLDetectorParams params;
  gint *filter_classes;
  gsize n_filter_classes;
  gchar **filter_names;         /* NULL: any */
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
  GError *err = NULL;

  g_free (self->parser_name);
  self->parser_name = cfg_string (kf, "parser", "name", "yolo");
  self->parser = ml_infer_get_detector_parser (self->parser_name);
  if (!self->parser) {
    CFG_ERR ("%s: unknown parser '%s'", path, self->parser_name);
    return FALSE;
  }
  if (self->parser == ml_parse_db)
    ml_db_check_config (kf, &err);
  self->params.threshold =
      cfg_double (kf, "detector", "threshold", 0.25, &err);
  self->params.nms_iou = cfg_double (kf, "detector", "nms-iou", 0.45, &err);
  self->params.class_agnostic_nms =
      cfg_bool (kf, "detector", "class-agnostic-nms", FALSE, &err);
  self->params.max_detections =
      (guint) MAX (0, cfg_int (kf, "detector", "max-detections", 300, &err));
  self->params.num_classes =
      (guint) MAX (0, cfg_int (kf, "detector", "num-classes", 0, &err));
  if (self->params.config)
    g_key_file_unref (self->params.config);
  self->params.config = g_key_file_ref (kf);
  g_free (self->filter_classes);
  self->filter_classes = cfg_int_list (kf, "detector", "filter-classes",
      &self->n_filter_classes, &err);
  g_strfreev (self->filter_names);
  self->filter_names = g_key_file_get_string_list (kf, "detector",
      "filter-class-names", NULL, NULL);
  for (gchar **s = self->filter_names; s && *s; s++)
    g_strstrip (*s);
  if (err) {
    g_propagate_error (error, err);
    return FALSE;
  }
  return TRUE;
}

static gboolean
keeps_class (MLDetectorTask *self, gint class_id, const gchar *name)
{
  if (self->filter_names && (!name ||
          !g_strv_contains ((const gchar * const *) self->filter_names, name)))
    return FALSE;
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

      if (!keeps_class (self, d->class_id, label_at (in->labels,
                  d->class_id)))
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
  g_strfreev (self->filter_names);
  if (self->params.config)
    g_key_file_unref (self->params.config);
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
