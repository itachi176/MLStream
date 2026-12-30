/*
 * libmlstreaminfer core: tensors, MLNetworkInfo, detection lists and NMS,
 * the detector parser registry. Parsers are in parsers/ (one file per
 * output format), tasks in tasks/ (one file per kind of model).
 */
#include "mlstream/mlinfer.h"

#include <string.h>

/* ------------------------------------------------------------------------ */
/* Tensors                                                                  */
/* ------------------------------------------------------------------------ */

gfloat
ml_tensor_get (const MLTensor *t, gint64 offset)
{
  switch (t->dtype) {
    case ML_TENSOR_FLOAT32:
      return ((const float *) t->data)[offset];
    case ML_TENSOR_FLOAT16:
      return (gfloat) ((const __fp16 *) t->data)[offset];
    case ML_TENSOR_FLOAT64:
      return (gfloat) ((const double *) t->data)[offset];
    case ML_TENSOR_INT32:
      return (gfloat) ((const gint32 *) t->data)[offset];
  }
  return 0.0f;
}

const MLTensor *
ml_tensors_find (const MLTensor *tensors, guint n, const gchar *name)
{
  for (guint i = 0; i < n; i++)
    if (tensors[i].name && g_strcmp0 (tensors[i].name, name) == 0)
      return &tensors[i];
  return NULL;
}

/* ------------------------------------------------------------------------ */
/* Coordinates                                                              */
/* ------------------------------------------------------------------------ */

void
ml_network_info_init (MLNetworkInfo *net, guint width, guint height,
    const MLRect *roi, gboolean letterbox)
{
  memset (net, 0, sizeof (*net));
  net->width = width;
  net->height = height;
  net->roi = *roi;

  gfloat sx = roi->width > 0 ? width / roi->width : 1.0f;
  gfloat sy = roi->height > 0 ? height / roi->height : 1.0f;

  if (letterbox) {
    gfloat s = MIN (sx, sy);
    net->scale_x = net->scale_y = s;
    net->pad_x = (width - roi->width * s) / 2.0f;
    net->pad_y = (height - roi->height * s) / 2.0f;
  } else {
    net->scale_x = sx;
    net->scale_y = sy;
  }
}

MLRect
ml_network_info_to_frame (const MLNetworkInfo *net, const MLRect *r)
{
  gfloat x0 = (r->left - net->pad_x) / net->scale_x;
  gfloat y0 = (r->top - net->pad_y) / net->scale_y;
  gfloat x1 = (r->left + r->width - net->pad_x) / net->scale_x;
  gfloat y1 = (r->top + r->height - net->pad_y) / net->scale_y;

  x0 = CLAMP (x0, 0.0f, net->roi.width);
  y0 = CLAMP (y0, 0.0f, net->roi.height);
  x1 = CLAMP (x1, 0.0f, net->roi.width);
  y1 = CLAMP (y1, 0.0f, net->roi.height);

  return (MLRect) {
  net->roi.left + x0, net->roi.top + y0, x1 - x0, y1 - y0};
}

gfloat
ml_rect_iou (const MLRect *a, const MLRect *b)
{
  gfloat x0 = MAX (a->left, b->left);
  gfloat y0 = MAX (a->top, b->top);
  gfloat x1 = MIN (a->left + a->width, b->left + b->width);
  gfloat y1 = MIN (a->top + a->height, b->top + b->height);
  gfloat inter = MAX (0.0f, x1 - x0) * MAX (0.0f, y1 - y0);
  gfloat uni = a->width * a->height + b->width * b->height - inter;
  return uni > 0.0f ? inter / uni : 0.0f;
}

/* ------------------------------------------------------------------------ */
/* Detection list                                                           */
/* ------------------------------------------------------------------------ */

struct _MLDetectionList {
  GArray *items;                /* MLDetection */
};

MLDetectionList *
ml_detection_list_new (void)
{
  MLDetectionList *l = g_new0 (MLDetectionList, 1);
  l->items = g_array_sized_new (FALSE, FALSE, sizeof (MLDetection), 64);
  return l;
}

void
ml_detection_list_free (MLDetectionList *list)
{
  if (!list)
    return;
  g_array_free (list->items, TRUE);
  g_free (list);
}

void
ml_detection_list_clear (MLDetectionList *list)
{
  g_array_set_size (list->items, 0);
}

void
ml_detection_list_add (MLDetectionList *list, const MLDetection *d)
{
  g_array_append_val (list->items, *d);
}

guint
ml_detection_list_len (const MLDetectionList *list)
{
  return list->items->len;
}

const MLDetection *
ml_detection_list_get (const MLDetectionList *list, guint index)
{
  g_return_val_if_fail (index < list->items->len, NULL);
  return &g_array_index (list->items, MLDetection, index);
}

static gint
by_confidence_desc (gconstpointer a, gconstpointer b)
{
  gfloat ca = ((const MLDetection *) a)->confidence;
  gfloat cb = ((const MLDetection *) b)->confidence;
  return ca > cb ? -1 : (ca < cb ? 1 : 0);
}

void
ml_detection_list_nms (MLDetectionList *list, gfloat iou,
    gboolean class_agnostic, guint max_detections)
{
  GArray *in = list->items;
  guint n = in->len;
  gboolean *dead;
  GArray *keep;

  g_array_sort (in, by_confidence_desc);
  if (iou <= 0.0f) {
    if (max_detections && in->len > max_detections)
      g_array_set_size (in, max_detections);
    return;
  }

  dead = g_new0 (gboolean, n);
  keep = g_array_sized_new (FALSE, FALSE, sizeof (MLDetection), n);
  for (guint i = 0; i < n; i++) {
    const MLDetection *a = &g_array_index (in, MLDetection, i);
    if (dead[i])
      continue;
    g_array_append_val (keep, *a);
    if (max_detections && keep->len >= max_detections)
      break;
    for (guint j = i + 1; j < n; j++) {
      const MLDetection *b = &g_array_index (in, MLDetection, j);
      if (dead[j] || (!class_agnostic && a->class_id != b->class_id))
        continue;
      if (ml_rect_iou (&a->rect, &b->rect) > iou)
        dead[j] = TRUE;
    }
  }
  g_free (dead);
  g_array_free (in, TRUE);
  list->items = keep;
}

/* ------------------------------------------------------------------------ */
/* Parser registry                                                          */
/* ------------------------------------------------------------------------ */

static GMutex registry_lock;
static GHashTable *registry;    /* name -> MLParseDetectorFunc */

static void
ensure_registry_locked (void)
{
  if (registry)
    return;
  registry = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_insert (registry, g_strdup ("yolo"), (gpointer) ml_parse_yolo);
  g_hash_table_insert (registry, g_strdup ("rtdetr"),
      (gpointer) ml_parse_rtdetr);
  g_hash_table_insert (registry, g_strdup ("db"), (gpointer) ml_parse_db);
}

void
ml_infer_register_detector_parser (const gchar *name, MLParseDetectorFunc func)
{
  g_return_if_fail (name != NULL && func != NULL);
  g_mutex_lock (&registry_lock);
  ensure_registry_locked ();
  g_hash_table_insert (registry, g_strdup (name), (gpointer) func);
  g_mutex_unlock (&registry_lock);
}

MLParseDetectorFunc
ml_infer_get_detector_parser (const gchar *name)
{
  MLParseDetectorFunc f;

  g_return_val_if_fail (name != NULL, NULL);
  g_mutex_lock (&registry_lock);
  ensure_registry_locked ();
  f = (MLParseDetectorFunc) g_hash_table_lookup (registry, name);
  g_mutex_unlock (&registry_lock);
  return f;
}
