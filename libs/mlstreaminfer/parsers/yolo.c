/*
 * Detector parser "yolo": Ultralytics YOLOv8 / v11 raw head, see
 * ml_parse_yolo() in mlstream/mlinfer.h. Registered by default.
 *
 * A new output format is a new file like this one: a MLParseDetectorFunc,
 * registered with ml_infer_register_detector_parser().
 */
#include "mlstream/mlinfer.h"

#include <Accelerate/Accelerate.h>
#include <math.h>
#include <string.h>

gboolean
ml_parse_yolo (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out)
{
  const MLTensor *t;
  gint64 d1, d2, s_attr, s_anchor, n_attr, n_anchor;
  guint nc;

  if (n_outputs < 1)
    return FALSE;
  t = &outputs[0];
  if (t->ndims != 3 || t->shape[0] != 1)
    return FALSE;
  /* Boxes on their own, [1, N, 4]: a DETR model, which would be read as
   * nonsense. */
  for (guint i = 0; n_outputs > 1 && i < n_outputs; i++)
    if (outputs[i].ndims == 3 && outputs[i].shape[2] == 4)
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
  /* There is an anchor for every 32x32 pixels and finer. Fewer: the queries
   * of a DETR model, whose boxes would be read as nonsense. */
  if (n_anchor < (gint64) (net->width / 32) * (net->height / 32))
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
