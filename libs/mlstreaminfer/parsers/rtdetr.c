/*
 * Detector parser "rtdetr": RT-DETR (Ultralytics export), see
 * ml_parse_rtdetr() in mlstream/mlinfer.h. Registered by default.
 *
 * DETR-style models predict a fixed set of queries (300), one per object:
 * no anchors, no duplicate boxes, so no NMS (nms-iou=0 in the config;
 * applied if set). Boxes are cx, cy, w, h normalised to the model input.
 *
 * Two layouts, one output [1, N, K]:
 *   K = 6       end-to-end export (Ultralytics >= 8.4): cx cy w h score
 *               class, one class per query
 *   K = 4 + C   raw head: cx cy w h, then C class scores (sigmoid)
 * K = 6 is read as end-to-end unless num-classes=2 says otherwise.
 */
#include "mlstream/mlinfer.h"

gboolean
ml_parse_rtdetr (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out)
{
  const MLTensor *t;
  gint64 n, k, s_q, s_a;
  gboolean end2end;
  guint nc;

  if (n_outputs < 1)
    return FALSE;
  t = &outputs[0];
  if (t->ndims != 3 || t->shape[0] != 1 || t->shape[2] < 5)
    return FALSE;
  /* boxes on their own: another export */
  for (guint i = 1; i < n_outputs; i++)
    if (outputs[i].ndims == 3 && outputs[i].shape[2] == 4)
      return FALSE;
  n = t->shape[1];
  k = t->shape[2];
  /* a YOLO model: its anchors, with strides 8, 16 and 32 */
  if (k > n && k == (gint64) net->width * net->height * 21 / 1024)
    return FALSE;
  s_q = t->strides[1];
  s_a = t->strides[2];
  end2end = k == 6 && params->num_classes != 2;
  nc = end2end ? 0 : (guint) (k - 4);
  if (!end2end && params->num_classes && params->num_classes < nc)
    nc = params->num_classes;

  for (gint64 q = 0; q < n; q++) {
    gint64 o = q * s_q;
    MLDetection d;
    gfloat cx, cy, w, h, best = -1.0f;
    gint cls = -1;

    if (end2end) {
      best = ml_tensor_get (t, o + 4 * s_a);
      cls = (gint) (ml_tensor_get (t, o + 5 * s_a) + 0.5f);
    } else {
      for (guint c = 0; c < nc; c++) {
        gfloat v = ml_tensor_get (t, o + (4 + c) * s_a);
        if (v > best) {
          best = v;
          cls = (gint) c;
        }
      }
    }
    if (best < params->threshold || cls < 0)
      continue;
    if (params->num_classes && (guint) cls >= params->num_classes)
      continue;

    cx = ml_tensor_get (t, o) * net->width;
    cy = ml_tensor_get (t, o + s_a) * net->height;
    w = ml_tensor_get (t, o + 2 * s_a) * net->width;
    h = ml_tensor_get (t, o + 3 * s_a) * net->height;
    if (w <= 0.0f || h <= 0.0f)
      continue;
    d.rect = (MLRect) { cx - w / 2.0f, cy - h / 2.0f, w, h };
    d.class_id = cls;
    d.confidence = best;
    ml_detection_list_add (out, &d);
  }

  /* highest first, then the cap (and NMS only if asked for) */
  ml_detection_list_nms (out, params->nms_iou, params->class_agnostic_nms,
      params->max_detections);
  return TRUE;
}
