#include "mlstream/mlinfer.h"

#include <Accelerate/Accelerate.h>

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

/* ------------------------------------------------------------------------ */
/* YOLOv8 / v11 raw head                                                    */
/* ------------------------------------------------------------------------ */

gboolean
ml_parse_yolo (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out)
{
  const MLTensor *t;
  gint64 d1, d2, s_attr, s_anchor, n_attr, n_anchor;
  guint nc;

  (void) net;
  if (n_outputs < 1)
    return FALSE;
  t = &outputs[0];
  if (t->ndims != 3 || t->shape[0] != 1)
    return FALSE;

  /* [1, 4+C, N] is the export default; accept [1, N, 4+C] too. With a
   * known class count the attribute axis is the one of size 4+C; otherwise
   * it is the shorter axis (84 vs 8400 for COCO). */
  d1 = t->shape[1];
  d2 = t->shape[2];
  gboolean attr_first;
  if (params->num_classes && d1 == 4 + (gint64) params->num_classes)
    attr_first = TRUE;
  else if (params->num_classes && d2 == 4 + (gint64) params->num_classes)
    attr_first = FALSE;
  else
    attr_first = d1 <= d2;
  if (attr_first) {
    n_attr = d1;
    n_anchor = d2;
    s_attr = t->strides[1];
    s_anchor = t->strides[2];
  } else {
    n_attr = d2;
    n_anchor = d1;
    s_attr = t->strides[2];
    s_anchor = t->strides[1];
  }
  if (n_attr < 5)
    return FALSE;

  nc = (guint) (n_attr - 4);
  if (params->num_classes && params->num_classes < nc)
    nc = params->num_classes;

  /* Fast path (float32, anchors contiguous within each attribute row, the
   * Core ML export layout): max class score of every anchor with vDSP over
   * whole rows, then the per-class scan only for the few anchors above the
   * threshold. ~10x faster than the scalar loop for 80 x 8400. */
  if (t->dtype == ML_TENSOR_FLOAT32 && s_anchor == 1 && nc > 1) {
    const float *base = t->data;
    float *maxv = g_new (float, n_anchor);

    memcpy (maxv, base + 4 * s_attr, n_anchor * sizeof (float));
    for (guint c = 1; c < nc; c++)
      vDSP_vmax (maxv, 1, base + (4 + c) * s_attr, 1, maxv, 1,
          (vDSP_Length) n_anchor);

    for (gint64 a = 0; a < n_anchor; a++) {
      if (maxv[a] < params->threshold)
        continue;
      gint best_c = 0;
      for (guint c = 0; c < nc; c++)
        if (base[(4 + c) * s_attr + a] == maxv[a]) {
          best_c = (gint) c;
          break;
        }
      gfloat cx = base[0 * s_attr + a], cy = base[1 * s_attr + a];
      gfloat w = base[2 * s_attr + a], h = base[3 * s_attr + a];
      MLDetection d = {
        .rect = {cx - w / 2.0f, cy - h / 2.0f, w, h},
        .class_id = best_c,
        .confidence = maxv[a],
      };
      ml_detection_list_add (out, &d);
    }
    g_free (maxv);
    ml_detection_list_nms (out, params->nms_iou, params->class_agnostic_nms,
        params->max_detections);
    return TRUE;
  }

  for (gint64 a = 0; a < n_anchor; a++) {
    gint64 base = a * s_anchor;
    gfloat best = 0.0f;
    gint best_c = -1;

    for (guint c = 0; c < nc; c++) {
      gfloat v = ml_tensor_get (t, base + (4 + c) * s_attr);
      if (v > best) {
        best = v;
        best_c = (gint) c;
      }
    }
    if (best_c < 0 || best < params->threshold)
      continue;

    gfloat cx = ml_tensor_get (t, base + 0 * s_attr);
    gfloat cy = ml_tensor_get (t, base + 1 * s_attr);
    gfloat w = ml_tensor_get (t, base + 2 * s_attr);
    gfloat h = ml_tensor_get (t, base + 3 * s_attr);
    MLDetection d = {
      .rect = {cx - w / 2.0f, cy - h / 2.0f, w, h},
      .class_id = best_c,
      .confidence = best,
    };
    ml_detection_list_add (out, &d);
  }

  ml_detection_list_nms (out, params->nms_iou, params->class_agnostic_nms,
      params->max_detections);
  return TRUE;
}
