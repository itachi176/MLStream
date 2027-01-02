/*
 * Unit tests for libmlstreaminfer: tensors, YOLO parser, NMS, coordinate
 * mapping, parser registry. No model needed.
 */
#include <mlstream/mlinfer.h>

#define NC 3                    /* classes in the synthetic head */
#define NA 10                   /* anchors (> 4+NC, like real heads) */

/* Synthetic YOLOv8 head [1, 4+NC, NA] (attr-major, like the export). */
static float head[(4 + NC) * NA];

static void
set_anchor (guint a, float cx, float cy, float w, float h, guint cls,
    float score)
{
  head[0 * NA + a] = cx;
  head[1 * NA + a] = cy;
  head[2 * NA + a] = w;
  head[3 * NA + a] = h;
  for (guint c = 0; c < NC; c++)
    head[(4 + c) * NA + a] = c == cls ? score : 0.01f;
}

static MLTensor
head_tensor (void)
{
  MLTensor t = {
    .name = "out", .dtype = ML_TENSOR_FLOAT32, .ndims = 3,
    .shape = {1, 4 + NC, NA}, .strides = {(4 + NC) * NA, NA, 1},
    .data = head,
  };
  return t;
}

static void
fill_scene (void)
{
  memset (head, 0, sizeof (head));
  set_anchor (0, 100, 100, 40, 40, 0, 0.90f);   /* person A */
  set_anchor (1, 102, 101, 40, 40, 0, 0.80f);   /* duplicate of A -> NMS */
  set_anchor (2, 102, 101, 40, 40, 1, 0.70f);   /* same box, other class */
  set_anchor (3, 300, 300, 60, 20, 2, 0.60f);   /* car */
  set_anchor (4, 500, 500, 10, 10, 2, 0.10f);   /* below threshold */
  set_anchor (5, 400, 100, 30, 30, 1, 0.30f);
  /* anchors 6..9: empty (all scores 0) */
}

static MLDetectorParams
default_params (void)
{
  MLDetectorParams p = { .threshold = 0.25f, .nms_iou = 0.45f };
  return p;
}

static void
test_yolo_parse_nms (void)
{
  MLTensor t;
  MLDetectorParams p = default_params ();
  MLDetectionList *l = ml_detection_list_new ();
  MLNetworkInfo net = { 0 };

  fill_scene ();
  t = head_tensor ();
  g_assert_true (ml_parse_yolo (&t, 1, &net, &p, l));

  /* 6 used anchors - 1 below threshold - 1 suppressed duplicate = 4,
   * sorted by confidence. */
  g_assert_cmpuint (ml_detection_list_len (l), ==, 4);
  const MLDetection *d0 = ml_detection_list_get (l, 0);
  g_assert_cmpint (d0->class_id, ==, 0);
  g_assert_cmpfloat_with_epsilon (d0->confidence, 0.90f, 1e-6);
  g_assert_cmpfloat_with_epsilon (d0->rect.left, 80.0f, 1e-4);  /* cx - w/2 */
  g_assert_cmpfloat_with_epsilon (d0->rect.top, 80.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (d0->rect.width, 40.0f, 1e-4);
  g_assert_cmpint (ml_detection_list_get (l, 1)->class_id, ==, 1);
  g_assert_cmpint (ml_detection_list_get (l, 2)->class_id, ==, 2);

  /* class-agnostic NMS also removes the class-1 box on top of person A */
  ml_detection_list_clear (l);
  p.class_agnostic_nms = TRUE;
  g_assert_true (ml_parse_yolo (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 3);

  /* max-detections */
  ml_detection_list_clear (l);
  p.class_agnostic_nms = FALSE;
  p.max_detections = 2;
  g_assert_true (ml_parse_yolo (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 2);

  ml_detection_list_free (l);
}

/* Same scene as [1, NA, 4+NC] (anchor-major) and as float16. */
static void
test_yolo_layouts (void)
{
  float tr[NA * (4 + NC)];
  __fp16 h16[(4 + NC) * NA];
  MLDetectorParams p = default_params ();
  MLNetworkInfo net = { 0 };
  MLDetectionList *l = ml_detection_list_new ();

  fill_scene ();
  for (guint a = 0; a < NA; a++)
    for (guint k = 0; k < 4 + NC; k++)
      tr[a * (4 + NC) + k] = head[k * NA + a];
  MLTensor t = {
    .dtype = ML_TENSOR_FLOAT32, .ndims = 3, .shape = {1, NA, 4 + NC},
    .strides = {NA * (4 + NC), 4 + NC, 1}, .data = tr,
  };
  g_assert_true (ml_parse_yolo (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 4);

  for (guint i = 0; i < G_N_ELEMENTS (h16); i++)
    h16[i] = (__fp16) head[i];
  MLTensor t16 = head_tensor ();
  t16.dtype = ML_TENSOR_FLOAT16;
  t16.data = h16;
  ml_detection_list_clear (l);
  g_assert_true (ml_parse_yolo (&t16, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 4);
  g_assert_cmpfloat_with_epsilon (ml_detection_list_get (l, 0)->rect.left,
      80.0f, 0.1f);

  /* tiny anchor-major head (N < 4+C): only num-classes can disambiguate */
  float tiny[2 * (4 + NC)];
  for (guint a = 0; a < 2; a++)
    for (guint k = 0; k < 4 + NC; k++)
      tiny[a * (4 + NC) + k] = head[k * NA + a];
  MLTensor tt = {
    .dtype = ML_TENSOR_FLOAT32, .ndims = 3, .shape = {1, 2, 4 + NC},
    .strides = {2 * (4 + NC), 4 + NC, 1}, .data = tiny,
  };
  p.num_classes = NC;
  ml_detection_list_clear (l);
  g_assert_true (ml_parse_yolo (&tt, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 1);  /* A + its dup */
  g_assert_cmpfloat_with_epsilon (ml_detection_list_get (l, 0)->confidence,
      0.90f, 1e-6);
  p.num_classes = 0;

  /* wrong rank is rejected, not crashed on */
  t.ndims = 2;
  g_assert_false (ml_parse_yolo (&t, 1, &net, &p, l));
  ml_detection_list_free (l);
}

static void
test_network_mapping (void)
{
  MLNetworkInfo net;
  MLRect roi = { 0, 0, 1280, 720 };
  MLRect r;

  /* letterbox 1280x720 into 640x640: scale 0.5, pad_y = (640-360)/2 = 140 */
  ml_network_info_init (&net, 640, 640, &roi, TRUE);
  g_assert_cmpfloat_with_epsilon (net.scale_x, 0.5f, 1e-6);
  g_assert_cmpfloat_with_epsilon (net.scale_y, 0.5f, 1e-6);
  g_assert_cmpfloat_with_epsilon (net.pad_x, 0.0f, 1e-6);
  g_assert_cmpfloat_with_epsilon (net.pad_y, 140.0f, 1e-6);

  r = ml_network_info_to_frame (&net, &(MLRect) {100, 190, 50, 20});
  g_assert_cmpfloat_with_epsilon (r.left, 200.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.top, 100.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.width, 100.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.height, 40.0f, 1e-4);

  /* box partly in the padding is clamped to the frame */
  r = ml_network_info_to_frame (&net, &(MLRect) {0, 100, 50, 100});
  g_assert_cmpfloat_with_epsilon (r.top, 0.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.height, 120.0f, 1e-4);

  /* stretch: independent scales, no padding */
  ml_network_info_init (&net, 640, 640, &roi, FALSE);
  r = ml_network_info_to_frame (&net, &(MLRect) {320, 320, 64, 64});
  g_assert_cmpfloat_with_epsilon (r.left, 640.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (r.top, 360.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (r.width, 128.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (r.height, 72.0f, 1e-3);

  /* ROI offset (secondary inference on a crop) */
  MLRect crop = { 100, 50, 200, 100 };
  ml_network_info_init (&net, 100, 100, &crop, FALSE);
  r = ml_network_info_to_frame (&net, &(MLRect) {0, 0, 100, 100});
  g_assert_cmpfloat_with_epsilon (r.left, 100.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.top, 50.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.width, 200.0f, 1e-4);
  g_assert_cmpfloat_with_epsilon (r.height, 100.0f, 1e-4);
}

static gboolean
fake_parser (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out)
{
  MLDetection d = { {1, 2, 3, 4}, 7, 0.5f };
  ml_detection_list_add (out, &d);
  return TRUE;
}

static void
test_registry (void)
{
  g_assert_true (ml_infer_get_detector_parser ("yolo") == ml_parse_yolo);
  g_assert_null (ml_infer_get_detector_parser ("nope"));

  ml_infer_register_detector_parser ("fake", fake_parser);
  MLParseDetectorFunc f = ml_infer_get_detector_parser ("fake");
  g_assert_true (f == fake_parser);

  MLDetectionList *l = ml_detection_list_new ();
  g_assert_true (f (NULL, 0, NULL, NULL, l));
  g_assert_cmpint (ml_detection_list_get (l, 0)->class_id, ==, 7);
  ml_detection_list_free (l);
}

/* RT-DETR: end-to-end [1, N, 6] and raw [1, N, 4 + C], normalised boxes,
 * no NMS by default (overlapping queries both kept), sorted, capped. */
static void
test_rtdetr (void)
{
  MLNetworkInfo net = { 0 };
  MLDetectorParams p = { 0.5f, 0.0f, FALSE, 0, 0, NULL };
  MLDetectionList *l = ml_detection_list_new ();
  const MLDetection *d;
  /* cx cy w h score class */
  const gfloat e2e[4][6] = {
    {0.5f, 0.5f, 0.25f, 0.5f, 0.6f, 2},
    {0.5f, 0.5f, 0.25f, 0.5f, 0.9f, 0},       /* same box, other class */
    {0.1f, 0.1f, 0.1f, 0.1f, 0.3f, 5},        /* under threshold */
    {0.2f, 0.8f, 0.0f, 0.1f, 0.95f, 1},       /* empty box */
  };
  MLTensor t = { "out", ML_TENSOR_FLOAT32, 3, {1, 4, 6}, {24, 6, 1}, e2e };
  /* raw: cx cy w h, 3 class scores */
  const gfloat raw[2][7] = {
    {0.25f, 0.5f, 0.5f, 1.0f, 0.1f, 0.2f, 0.8f},
    {0.75f, 0.5f, 0.1f, 0.1f, 0.3f, 0.4f, 0.2f},
  };
  MLTensor r = { "out", ML_TENSOR_FLOAT32, 3, {1, 2, 7}, {14, 7, 1}, raw };

  net.width = 640;
  net.height = 480;
  g_assert_true (ml_infer_get_detector_parser ("rtdetr") == ml_parse_rtdetr);

  g_assert_true (ml_parse_rtdetr (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 2);
  d = ml_detection_list_get (l, 0);                     /* highest first */
  g_assert_cmpint (d->class_id, ==, 0);
  g_assert_cmpfloat_with_epsilon (d->rect.left, 240.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.top, 120.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.width, 160.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.height, 240.0f, 1e-3);
  g_assert_cmpint (ml_detection_list_get (l, 1)->class_id, ==, 2);

  /* NMS on request (class-agnostic): the duplicate goes */
  ml_detection_list_clear (l);
  p.nms_iou = 0.5f;
  p.class_agnostic_nms = TRUE;
  g_assert_true (ml_parse_rtdetr (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 1);

  /* raw layout: best class per query */
  ml_detection_list_clear (l);
  p.nms_iou = 0.0f;
  g_assert_true (ml_parse_rtdetr (&r, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 1);
  d = ml_detection_list_get (l, 0);
  g_assert_cmpint (d->class_id, ==, 2);
  g_assert_cmpfloat_with_epsilon (d->confidence, 0.8f, 1e-6);
  g_assert_cmpfloat_with_epsilon (d->rect.left, 0.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.width, 320.0f, 1e-3);

  /* a YOLO model's output is no list of queries */
  {
    static gfloat zeros[84 * 8400];
    MLTensor y = { .data = zeros, .dtype = ML_TENSOR_FLOAT32, .ndims = 3,
      .shape = {1, 84, 8400}, .strides = {84 * 8400, 8400, 1}
    };
    const MLNetworkInfo n640 = { .width = 640, .height = 640 };

    g_assert_false (ml_parse_rtdetr (&y, 1, &n640, &p, l));
    g_assert_true (ml_parse_yolo (&y, 1, &n640, &p, l));
    /* and the other way round */
    y.shape[1] = 300;
    y.shape[2] = 84;
    y.strides[1] = 84;
    g_assert_false (ml_parse_yolo (&y, 1, &n640, &p, l));
    g_assert_true (ml_parse_rtdetr (&y, 1, &n640, &p, l));
  }

  /* not a [1, N, K >= 5] tensor */
  r.shape[2] = 4;
  g_assert_false (ml_parse_rtdetr (&r, 1, &net, &p, l));
  ml_detection_list_free (l);
}

/* DBNet map: two text regions (one under the box threshold), a speck;
 * boxes unclipped by area * ratio / perimeter on each side. */
static void
test_db (void)
{
  enum { H = 40, W = 60 };
  static gfloat map[H * W];
  MLNetworkInfo net = { 0 };
  MLDetectorParams p = { 0.6f, 0.0f, FALSE, 0, 0, NULL };
  MLTensor t = { "map", ML_TENSOR_FLOAT32, 4, {1, 1, H, W},
    {H * W, H * W, W, 1}, map
  };
  MLDetectionList *l = ml_detection_list_new ();
  GKeyFile *kf = g_key_file_new ();
  const MLDetection *d;
  gfloat dd;

  for (gint y = 0; y < H; y++)
    for (gint x = 0; x < W; x++) {
      gfloat v = 0.05f;
      if (y >= 5 && y < 11 && x >= 10 && x < 40)    /* 30 x 6, strong */
        v = 0.9f;
      if (y >= 25 && y < 31 && x >= 10 && x < 30)   /* 20 x 6, weak */
        v = 0.45f;
      if (y == 35 && x == 50)                       /* speck */
        v = 0.99f;
      map[y * W + x] = v;
    }
  net.width = W * 2;            /* model input twice the map */
  net.height = H * 2;
  g_assert_true (ml_infer_get_detector_parser ("db") == ml_parse_db);
  g_assert_true (ml_parse_db (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 1);
  d = ml_detection_list_get (l, 0);
  dd = 30.0f * 6.0f * 1.5f / (2.0f * (30.0f + 6.0f));       /* 3.75 */
  g_assert_cmpint (d->class_id, ==, 0);
  g_assert_cmpfloat_with_epsilon (d->confidence, 0.9f, 1e-5);
  g_assert_cmpfloat_with_epsilon (d->rect.left, (10 - dd) * 2, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.top, (5 - dd) * 2, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.width, (30 + 2 * dd) * 2, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.height, (6 + 2 * dd) * 2, 1e-3);

  /* [parser] keys: lower box threshold keeps the weak line; no unclip */
  ml_detection_list_clear (l);
  g_key_file_load_from_data (kf, "[parser]\nunclip-ratio=0\n", -1, 0, NULL);
  p.threshold = 0.4f;
  p.config = kf;
  g_assert_true (ml_parse_db (&t, 1, &net, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 2);
  d = ml_detection_list_get (l, 1);                     /* the weak one */
  g_assert_cmpfloat_with_epsilon (d->rect.width, 40.0f, 1e-3);
  g_assert_cmpfloat_with_epsilon (d->rect.height, 12.0f, 1e-3);

  g_key_file_unref (kf);
  ml_detection_list_free (l);
}

/* A slanted line fills little of an upright box: it is scored and unclipped
 * with the rectangle along it. */
static void
test_db_slanted (void)
{
  enum { N = 64 };
  static gfloat map[N * N];
  MLDetectorParams p = { 0.6f, 0.0f, FALSE, 0, 0, NULL };
  MLTensor t = { "map", ML_TENSOR_FLOAT32, 4, {1, 1, N, N},
    {N * N, N * N, N, 1}, map
  };
  MLDetectionList *l = ml_detection_list_new ();
  const MLDetection *d;

  for (gint y = 0; y < N; y++)
    for (gint x = 0; x < N; x++)        /* 45 degrees, 5 px high */
      map[y * N + x] = x >= 10 && x < 50 && ABS (y - x) <= 2 ? 0.9f : 0.02f;
  g_assert_true (ml_parse_db (&t, 1, NULL, &p, l));
  g_assert_cmpuint (ml_detection_list_len (l), ==, 1);
  d = ml_detection_list_get (l, 0);
  g_assert_cmpfloat (d->confidence, >, 0.8f);
  /* about 57 x 4 along the line: d = 2.8, seen from the axes * sqrt (2);
   * the upright 40 x 44 box would grow by 15.7 */
  g_assert_cmpfloat_with_epsilon (d->rect.left, 10.0f - 4.0f, 0.6f);
  g_assert_cmpfloat_with_epsilon (d->rect.width, 40.0f + 8.0f, 1.2f);
  ml_detection_list_free (l);
}

static void
test_iou (void)
{
  MLRect a = { 0, 0, 10, 10 }, b = { 5, 0, 10, 10 }, c = { 20, 20, 5, 5 };
  g_assert_cmpfloat_with_epsilon (ml_rect_iou (&a, &a), 1.0f, 1e-6);
  g_assert_cmpfloat_with_epsilon (ml_rect_iou (&a, &b), 50.0f / 150.0f, 1e-6);
  g_assert_cmpfloat_with_epsilon (ml_rect_iou (&a, &c), 0.0f, 1e-6);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/infer/yolo-parse-nms", test_yolo_parse_nms);
  g_test_add_func ("/infer/yolo-layouts", test_yolo_layouts);
  g_test_add_func ("/infer/network-mapping", test_network_mapping);
  g_test_add_func ("/infer/registry", test_registry);
  g_test_add_func ("/infer/iou", test_iou);
  g_test_add_func ("/infer/rtdetr", test_rtdetr);
  g_test_add_func ("/infer/db", test_db);
  g_test_add_func ("/infer/db-slanted", test_db_slanted);
  return g_test_run ();
}
