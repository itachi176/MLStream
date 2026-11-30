/*
 * Inference backends behind a small C interface, so mlinfer (C) does not
 * depend on any particular runtime. First backend: Core ML.
 */
#ifndef __ML_INFER_BACKEND_H__
#define __ML_INFER_BACKEND_H__

#include <CoreVideo/CoreVideo.h>
#include <glib.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

typedef struct _MLInferBackend MLInferBackend;

/* Called once per input, in order, while the output tensors are valid. */
typedef void (*MLInferOutputFunc) (guint index, const MLTensor *tensors,
    guint n_tensors, gpointer user_data);

/* Core ML (.mlpackage / .mlmodel are compiled on load; .mlmodelc loaded
 * as is). compute_units: all | ane | gpu | cpu. */
MLInferBackend *ml_coreml_backend_new (const gchar *model_path,
    const gchar *compute_units, GError **error);
void ml_infer_backend_free (MLInferBackend *b);

/* Image input the model expects. */
guint ml_infer_backend_input_width (MLInferBackend *b);
guint ml_infer_backend_input_height (MLInferBackend *b);
OSType ml_infer_backend_input_format (MLInferBackend *b);

/* Class labels from the model metadata (NULL-terminated, owned by the
 * backend), or NULL. */
const gchar *const *ml_infer_backend_labels (MLInferBackend *b);

/* Run the model on n images (each already width x height). */
gboolean ml_infer_backend_predict (MLInferBackend *b,
    const CVPixelBufferRef *inputs, guint n, MLInferOutputFunc func,
    gpointer user_data, GError **error);

G_END_DECLS

#endif /* __ML_INFER_BACKEND_H__ */
