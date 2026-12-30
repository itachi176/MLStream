/*
 * Detector parser "db": DBNet text detection (PaddleOCR PP-OCR det), see
 * ml_parse_db() in mlstream/mlinfer.h. Registered by default.
 *
 * The model outputs a text probability map [1, 1, H, W] (sigmoid) at the
 * input resolution. As PaddleOCR's DBPostProcess, axis-aligned:
 *   1. binarise at bin-threshold;
 *   2. 8-connected regions (flood fill);
 *   3. score = mean probability inside the region's box ("fast" score),
 *      kept if >= threshold ([detector] threshold, PaddleOCR box_thresh);
 *   4. unclip: DBNet predicts shrunk regions; each side grows by
 *      d = area * unclip-ratio / perimeter (the pyclipper offset PaddleOCR
 *      applies, for a rectangle).
 * Rotated text gets its axis-aligned box.
 *
 * [parser] keys (MLDetectorParams.config):
 *   bin-threshold=0.3  unclip-ratio=1.5  min-size=3  max-candidates=1000
 */
#include "mlstream/mlinfer.h"

#include <string.h>

static gdouble
key_double (GKeyFile *kf, const gchar *key, gdouble def)
{
  GError *e = NULL;
  gdouble v;

  if (!kf)
    return def;
  v = g_key_file_get_double (kf, "parser", key, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

gboolean
ml_parse_db (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out)
{
  const MLTensor *t;
  gint64 h, w, sh, sw, npix;
  gfloat bin_thresh, unclip, min_size, sx, sy;
  guint max_cand, found = 0;
  gfloat *prob;
  guint8 *mask;                 /* 1: text pixel not visited yet */
  gint32 *stack;

  if (n_outputs < 1)
    return FALSE;
  t = &outputs[0];
  if (t->ndims < 2)
    return FALSE;
  h = t->shape[t->ndims - 2];
  w = t->shape[t->ndims - 1];
  sh = t->strides[t->ndims - 2];
  sw = t->strides[t->ndims - 1];
  if (h < 1 || w < 1)
    return FALSE;

  bin_thresh = key_double (params->config, "bin-threshold", 0.3);
  unclip = key_double (params->config, "unclip-ratio", 1.5);
  min_size = key_double (params->config, "min-size", 3);
  max_cand = (guint) key_double (params->config, "max-candidates", 1000);
  /* map pixels -> model input pixels (same size for PP-OCR) */
  sx = net && net->width ? (gfloat) net->width / w : 1.0f;
  sy = net && net->height ? (gfloat) net->height / h : 1.0f;

  npix = h * w;
  prob = g_new (gfloat, npix);
  mask = g_new (guint8, npix);
  stack = g_new (gint32, npix);
  if (t->dtype == ML_TENSOR_FLOAT32 && sw == 1) {
    const gfloat *base = t->data;
    for (gint64 y = 0; y < h; y++)
      memcpy (prob + y * w, base + y * sh, w * sizeof (gfloat));
  } else {
    for (gint64 y = 0; y < h; y++)
      for (gint64 x = 0; x < w; x++)
        prob[y * w + x] = ml_tensor_get (t, y * sh + x * sw);
  }
  for (gint64 i = 0; i < npix; i++)
    mask[i] = prob[i] > bin_thresh;

  for (gint64 seed = 0; seed < npix && found < max_cand; seed++) {
    gint64 x0, y0, x1, y1, top = 0;
    gdouble sum = 0.0;
    gfloat bw, bh, d, score;
    MLDetection det;

    if (!mask[seed])
      continue;
    /* flood fill the region (8-connected), tracking its box */
    x0 = x1 = seed % w;
    y0 = y1 = seed / w;
    mask[seed] = 0;
    stack[top++] = (gint32) seed;
    while (top) {
      gint64 p = stack[--top], px = p % w, py = p / w;
      x0 = MIN (x0, px);
      x1 = MAX (x1, px);
      y0 = MIN (y0, py);
      y1 = MAX (y1, py);
      for (gint dy = -1; dy <= 1; dy++)
        for (gint dx = -1; dx <= 1; dx++) {
          gint64 nx = px + dx, ny = py + dy, q;
          if (nx < 0 || ny < 0 || nx >= w || ny >= h)
            continue;
          q = ny * w + nx;
          if (mask[q]) {
            mask[q] = 0;
            stack[top++] = (gint32) q;
          }
        }
    }
    found++;
    bw = (gfloat) (x1 - x0 + 1);
    bh = (gfloat) (y1 - y0 + 1);
    if (MIN (bw, bh) < min_size)
      continue;

    for (gint64 y = y0; y <= y1; y++)
      for (gint64 x = x0; x <= x1; x++)
        sum += prob[y * w + x];
    score = (gfloat) (sum / (bw * bh));
    if (score < params->threshold)
      continue;

    d = bw * bh * unclip / (2.0f * (bw + bh));
    if (MIN (bw, bh) + 2.0f * d < min_size + 2.0f)
      continue;
    {
      gfloat l = MAX (0.0f, x0 - d), tp = MAX (0.0f, y0 - d);
      gfloat r = MIN ((gfloat) w, x1 + 1 + d), b = MIN ((gfloat) h,
          y1 + 1 + d);
      det.rect = (MLRect) { l * sx, tp * sy, (r - l) * sx, (b - tp) * sy };
    }
    det.class_id = 0;
    det.confidence = score;
    ml_detection_list_add (out, &det);
  }

  g_free (stack);
  g_free (mask);
  g_free (prob);
  /* sorted, capped; NMS only if asked for (regions do not overlap) */
  ml_detection_list_nms (out, params->nms_iou, params->class_agnostic_nms,
      params->max_detections);
  return TRUE;
}
