/*
 * Task "classifier": class scores -> MLClassification on the object
 * (secondary) or on the frame (primary).
 *
 * [classifier] threshold=0.5  top-k=1  activation=none|softmax|sigmoid
 *              output-name=
 */
#include "../mlinfertask-private.h"

#include <math.h>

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
  GError *err = NULL;
  gchar *act;

  (void) path;
  self->threshold = cfg_double (kf, "classifier", "threshold", 0.5, &err);
  self->top_k = (guint) MAX (1, cfg_int (kf, "classifier", "top-k", 1, &err));
  g_free (self->output_name);
  self->output_name = cfg_string (kf, "classifier", "output-name", NULL);
  act = cfg_string (kf, "classifier", "activation", "none");
  if (g_str_equal (act, "none"))
    self->activation = ACT_NONE;
  else if (g_str_equal (act, "softmax"))
    self->activation = ACT_SOFTMAX;
  else if (g_str_equal (act, "sigmoid"))
    self->activation = ACT_SIGMOID;
  else
    cfg_bad_value ("classifier", "activation", act,
        "none, softmax or sigmoid", &err);
  g_free (act);
  if (err) {
    g_propagate_error (error, err);
    return FALSE;
  }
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
single_dim (const MLTensor *t)
{
  guint n = 0;
  for (guint d = 0; d < t->ndims; d++)
    n += t->shape[d] > 1;
  return n <= 1;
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
      if (tensor_numel (&outputs[i]) > 1 && single_dim (&outputs[i]))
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
  if (c > 1 && !single_dim (t)) {
    g_set_error (error, GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE,
        "classifier: output has several dimensions larger than 1 (is this a "
        "feature map?): choose the class scores with output-name");
    return FALSE;
  }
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
