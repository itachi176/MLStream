/*
 * Detector parser "db": DBNet text detection (PaddleOCR PP-OCR det), see
 * ml_parse_db() in mlstream/mlinfer.h. Registered by default.
 *
 * The model outputs a text probability map [1, 1, H, W] (sigmoid) at the
 * input resolution. As PaddleOCR's DBPostProcess:
 *   1. binarise at bin-threshold;
 *   2. 8-connected regions (flood fill);
 *   3. the rectangle around each region, along the text when it is slanted
 *      (an upright one would be mostly background);
 *   4. score = mean probability inside that rectangle ("fast" score), kept
 *      if >= threshold ([detector] threshold, PaddleOCR box_thresh);
 *   5. unclip: DBNet predicts shrunk regions; each side grows by
 *      d = area * unclip-ratio / perimeter (the pyclipper offset PaddleOCR
 *      applies, for a rectangle).
 * The result is axis-aligned: slanted text gets the upright box around it.
 *
 * [parser] keys (MLDetectorParams.config):
 *   bin-threshold=0.3  unclip-ratio=1.5  min-size=3  max-candidates=1000
 */
#include "../mlinfertask-private.h"

#include <math.h>
#include <string.h>

typedef struct {
  gdouble bin_threshold;
  gdouble unclip_ratio;
  gdouble min_size;
  gdouble max_candidates;
} DbConfig;

static void
read_config (GKeyFile *kf, DbConfig *c, GError **error)
{
  c->bin_threshold = cfg_double (kf, "parser", "bin-threshold", 0.3, error);
  c->unclip_ratio = cfg_double (kf, "parser", "unclip-ratio", 1.5, error);
  c->min_size = cfg_double (kf, "parser", "min-size", 3, error);
  c->max_candidates = cfg_double (kf, "parser", "max-candidates", 1000,
      error);
}

gboolean
ml_db_check_config (GKeyFile *kf, GError **error)
{
  DbConfig c;

  read_config (kf, &c, error);
  return *error == NULL;
}

/* One region: its pixels (indices into the map) and upright box. */
typedef struct {
  const gint32 *px;
  gint64 n;
  gint64 x0, y0, x1, y1;
} Region;

/* A rectangle around a region with one side along (c, s): its size and the
 * mean probability inside. */
typedef struct {
  gdouble c, s;
  gfloat w, h;
  gfloat score;
} RegionRect;

static RegionRect
rect_along (const Region *r, const gfloat *prob, gint64 stride, gdouble c,
    gdouble s)
{
  RegionRect q = { c, s, 0, 0, 0 };
  gdouble u0 = G_MAXDOUBLE, u1 = -G_MAXDOUBLE, v0 = u0, v1 = u1, sum = 0.0;
  const gdouble eps = 1e-6;
  gint64 inside = 0;

  for (gint64 i = 0; i < r->n; i++) {
    gdouble x = r->px[i] % stride, y = r->px[i] / stride;
    gdouble u = x * c + y * s, v = y * c - x * s;
    u0 = MIN (u0, u);
    u1 = MAX (u1, u);
    v0 = MIN (v0, v);
    v1 = MAX (v1, v);
  }
  for (gint64 y = r->y0; y <= r->y1; y++)
    for (gint64 x = r->x0; x <= r->x1; x++) {
      gdouble u = x * c + y * s, v = y * c - x * s;
      if (u < u0 - eps || u > u1 + eps || v < v0 - eps || v > v1 + eps)
        continue;
      sum += prob[y * stride + x];
      inside++;
    }
  q.w = (gfloat) (u1 - u0 + 1);
  q.h = (gfloat) (v1 - v0 + 1);
  q.score = (gfloat) (sum / inside);
  return q;
}

/* The tighter of the upright rectangle and the one along the region's
 * principal axis. */
static RegionRect
region_rect (const Region *r, const gfloat *prob, gint64 stride)
{
  RegionRect up = rect_along (r, prob, stride, 1.0, 0.0), along;
  gdouble mx = 0.0, my = 0.0, xx = 0.0, yy = 0.0, xy = 0.0, a;

  for (gint64 i = 0; i < r->n; i++) {
    mx += r->px[i] % stride;
    my += r->px[i] / stride;
  }
  mx /= r->n;
  my /= r->n;
  for (gint64 i = 0; i < r->n; i++) {
    gdouble dx = r->px[i] % stride - mx, dy = r->px[i] / stride - my;
    xx += dx * dx;
    yy += dy * dy;
    xy += dx * dy;
  }
  a = 0.5 * atan2 (2.0 * xy, xx - yy);
  along = rect_along (r, prob, stride, cos (a), sin (a));
  return along.w * along.h < up.w * up.h ? along : up;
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
  DbConfig cfg;
  GError *bad = NULL;           /* reported by ml_db_check_config() */
  gfloat *prob;
  guint8 *mask;                 /* 1: text pixel not visited yet */
  gint32 *queue;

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

  read_config (params->config, &cfg, &bad);
  g_clear_error (&bad);
  bin_thresh = cfg.bin_threshold;
  unclip = cfg.unclip_ratio;
  min_size = cfg.min_size;
  max_cand = (guint) cfg.max_candidates;
  /* map pixels -> model input pixels (same size for PP-OCR) */
  sx = net && net->width ? (gfloat) net->width / w : 1.0f;
  sy = net && net->height ? (gfloat) net->height / h : 1.0f;

  npix = h * w;
  prob = g_new (gfloat, npix);
  mask = g_new (guint8, npix);
  queue = g_new (gint32, npix);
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
    Region r = { queue, 0, seed % w, seed / w, seed % w, seed / w };
    RegionRect q;
    gfloat d;
    MLDetection det;

    if (!mask[seed])
      continue;
    /* flood fill the region (8-connected); its pixels stay in the queue */
    mask[seed] = 0;
    queue[r.n++] = (gint32) seed;
    for (gint64 head = 0; head < r.n; head++) {
      gint64 px = queue[head] % w, py = queue[head] / w;
      r.x0 = MIN (r.x0, px);
      r.x1 = MAX (r.x1, px);
      r.y0 = MIN (r.y0, py);
      r.y1 = MAX (r.y1, py);
      for (gint dy = -1; dy <= 1; dy++)
        for (gint dx = -1; dx <= 1; dx++) {
          gint64 nx = px + dx, ny = py + dy, k;
          if (nx < 0 || ny < 0 || nx >= w || ny >= h)
            continue;
          k = ny * w + nx;
          if (mask[k]) {
            mask[k] = 0;
            queue[r.n++] = (gint32) k;
          }
        }
    }
    found++;
    q = region_rect (&r, prob, w);
    if (MIN (q.w, q.h) < min_size || q.score < params->threshold)
      continue;

    d = q.w * q.h * unclip / (2.0f * (q.w + q.h));
    if (MIN (q.w, q.h) + 2.0f * d < min_size + 2.0f)
      continue;
    d *= fabs (q.c) + fabs (q.s);       /* along the axes of the image */
    {
      gfloat left = MAX (0.0f, r.x0 - d), top = MAX (0.0f, r.y0 - d);
      gfloat right = MIN ((gfloat) w, r.x1 + 1 + d);
      gfloat bottom = MIN ((gfloat) h, r.y1 + 1 + d);
      det.rect = (MLRect) { left * sx, top * sy, (right - left) * sx,
        (bottom - top) * sy };
    }
    det.class_id = 0;
    det.confidence = q.score;
    ml_detection_list_add (out, &det);
  }

  g_free (queue);
  g_free (mask);
  g_free (prob);
  /* sorted, capped; NMS only if asked for (regions do not overlap) */
  ml_detection_list_nms (out, params->nms_iou, params->class_agnostic_nms,
      params->max_detections);
  return TRUE;
}
