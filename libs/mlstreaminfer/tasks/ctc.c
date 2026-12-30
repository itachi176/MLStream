/*
 * Task "ctc": text recognition with a CTC head (PaddleOCR PP-OCR rec,
 * CRNN, SVTR...): per-step class probabilities -> a string, as an
 * MLClassification on the object (secondary: the text box it was cropped
 * from) or on the frame (primary). The text is the classification label
 * (UTF-8, cut at a character boundary to fit ML_MAX_LABEL_SIZE), its
 * confidence the mean probability of the kept characters.
 *
 * Greedy decoding: argmax per step, repeats merged, blanks dropped.
 * Class k maps to line k - 1 of the labels file (the dictionary) when the
 * blank is class 0; one class past the dictionary is the space
 * (use-space-char, PaddleOCR's convention).
 *
 * [ctc]
 *   threshold=0.5        min confidence kept (0: keep everything)
 *   blank-index=0        0 (PaddleOCR) or -1 (last class)
 *   use-space-char=true
 *   output-name=         tensor to read (default: the first, [1, T, C] or
 *                        [T, C])
 */
#include "../mlinfertask-private.h"

#include <Accelerate/Accelerate.h>
#include <string.h>

typedef struct {
  MLInferTask parent;
  gfloat threshold;
  gint blank;                   /* -1: last class */
  gboolean space;
  gchar *output_name;
} MLCtcTask;

typedef struct {
  MLInferTaskClass parent_class;
} MLCtcTaskClass;

G_DEFINE_TYPE (MLCtcTask, ml_ctc_task, ML_TYPE_INFER_TASK);

static gboolean
ctc_configure (MLInferTask *task, GKeyFile *kf, const gchar *path,
    GError **error)
{
  MLCtcTask *self = (MLCtcTask *) task;
  GError *err = NULL;

  (void) path;
  self->threshold = cfg_double (kf, "ctc", "threshold", 0.5, &err);
  self->blank = cfg_int (kf, "ctc", "blank-index", 0, &err);
  self->space = cfg_bool (kf, "ctc", "use-space-char", TRUE, &err);
  g_free (self->output_name);
  self->output_name = cfg_string (kf, "ctc", "output-name", NULL);
  if (err) {
    g_propagate_error (error, err);
    return FALSE;
  }
  return TRUE;
}

/* argmax of n values at stride s */
static gint64
argmax (const MLTensor *t, gint64 off, gint64 n, gint64 s, gfloat *best)
{
  gint64 bi = 0;
  gfloat bv = -G_MAXFLOAT;

  if (t->dtype == ML_TENSOR_FLOAT32 && s == 1) {
    float v;
    vDSP_Length i;
    vDSP_maxvi ((const float *) t->data + off, 1, &v, &i, (vDSP_Length) n);
    *best = v;
    return (gint64) i;
  }
  for (gint64 k = 0; k < n; k++) {
    gfloat v = ml_tensor_get (t, off + k * s);
    if (v > bv) {
      bv = v;
      bi = k;
    }
  }
  *best = bv;
  return bi;
}

static gboolean
ctc_process (MLInferTask *task, const MLTensor *outputs, guint n,
    const MLInferTaskInput *in, GError **error)
{
  MLCtcTask *self = (MLCtcTask *) task;
  const MLTensor *t = self->output_name ?
      ml_tensors_find (outputs, n, self->output_name) : (n ? &outputs[0] :
      NULL);
  MLClassification r = { 0 };
  GString *text;
  gint64 steps, classes, s_t, s_c, prev = -1, blank;
  guint n_labels = 0, kept = 0;
  gdouble conf = 0.0;

  if (!t || t->ndims < 2) {
    g_set_error (error, GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE,
        "ctc: expected a [1, T, C] output");
    return FALSE;
  }
  steps = t->shape[t->ndims - 2];
  classes = t->shape[t->ndims - 1];
  s_t = t->strides[t->ndims - 2];
  s_c = t->strides[t->ndims - 1];
  blank = self->blank < 0 ? classes - 1 : self->blank;
  if (in->labels)
    n_labels = g_strv_length ((gchar **) in->labels);

  text = g_string_new (NULL);
  for (gint64 i = 0; i < steps; i++) {
    gfloat p;
    gint64 k = argmax (t, i * s_t, classes, s_c, &p);
    if (k != prev && k != blank) {
      /* class -> dictionary line (blank first: shifted by one) */
      gint64 li = blank == 0 ? k - 1 : k;
      if (li >= 0 && li < n_labels)
        g_string_append (text, in->labels[li][0] ? in->labels[li] : " ");
      else if (li == n_labels && self->space)
        g_string_append_c (text, ' ');
      else
        g_string_append_printf (text, "[%" G_GINT64_FORMAT "]", k);
      conf += p;
      kept++;
    }
    prev = k;
  }

  if (kept) {
    conf /= kept;
    if (conf >= self->threshold) {
      /* fit the label, cutting at a UTF-8 character boundary (never
       * before a continuation byte 10xxxxxx) */
      gsize len = MIN (text->len, sizeof (r.label) - 1);
      while (len > 0 && len < text->len &&
          ((guchar) text->str[len] & 0xC0) == 0x80)
        len--;
      memcpy (r.label, text->str, len);
      r.label[len] = '\0';
      r.unique_component_id = in->unique_id;
      r.class_id = 0;
      r.confidence = (gfloat) conf;
      if (in->object)
        ml_object_meta_add_classification (in->object, &r);
      else
        ml_frame_meta_add_classification (in->frame, &r);
    }
  }
  g_string_free (text, TRUE);
  return TRUE;
}

static void
ctc_finalize (GObject *obj)
{
  g_free (((MLCtcTask *) obj)->output_name);
  G_OBJECT_CLASS (ml_ctc_task_parent_class)->finalize (obj);
}

static void
ml_ctc_task_class_init (MLCtcTaskClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = ctc_finalize;
  klass->parent_class.configure = ctc_configure;
  klass->parent_class.process = ctc_process;
}

static void
ml_ctc_task_init (MLCtcTask *self)
{
  self->threshold = 0.5f;
  self->space = TRUE;
}
