/*
 * Inference backends: what runs the model. Abstract GObject class; mlinfer
 * creates one by name ([model] backend=... in the model config file, default
 * "coreml") through a small registry, so a new runtime is a subclass plus
 * one ml_infer_backend_register() call, from the plugin or from a
 * custom-lib-path library.
 *
 *   MLInferBackend (abstract)
 *    └ coreml      Core ML: .mlpackage / .mlmodel / .mlmodelc (plugin)
 *
 * A backend takes images already scaled to its input size (mlinfer does the
 * crop / letterbox / resize) and returns each output as an MLTensor view.
 */
#ifndef __ML_INFER_BACKEND_H__
#define __ML_INFER_BACKEND_H__

#include <CoreVideo/CoreVideo.h>
#include <glib-object.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

#define ML_TYPE_INFER_BACKEND (ml_infer_backend_get_type ())
G_DECLARE_DERIVABLE_TYPE (MLInferBackend, ml_infer_backend, ML,
    INFER_BACKEND, GObject)

typedef struct {
  guint width;                  /* image input size */
  guint height;
  OSType pixel_format;          /* CoreVideo format it wants (0: BGRA) */
} MLInferInputInfo;

/* Called once per input, in order, while the output tensors are valid.
 * Classifier outputs that are not tensors (Core ML class -> probability
 * dictionaries) are given as a float32 [C] tensor in label order. */
typedef void (*MLInferOutputFunc) (guint index, const MLTensor *tensors,
    guint n_tensors, gpointer user_data);

struct _MLInferBackendClass {
  GObjectClass parent_class;

  /* Load the model. `config` is the whole model config file: a backend
   * reads its own keys from [model] (e.g. compute-units). */
  gboolean (*load) (MLInferBackend *self, const gchar *model_path,
      GKeyFile *config, GError **error);
  void (*get_input_info) (MLInferBackend *self, MLInferInputInfo *info);
  /* Class labels known to the model (NULL-terminated), optional. */
  const gchar *const *(*get_labels) (MLInferBackend *self);
  /* Run the model on n images of the input size. Must be callable from
   * several threads at once. */
  gboolean (*predict) (MLInferBackend *self, const CVPixelBufferRef *inputs,
      guint n, MLInferOutputFunc func, gpointer user_data, GError **error);

  /*< private >*/
  gpointer _reserved[8];
};

gboolean ml_infer_backend_load (MLInferBackend *self, const gchar *model_path,
    GKeyFile *config, GError **error);
void ml_infer_backend_get_input_info (MLInferBackend *self,
    MLInferInputInfo *info);
const gchar *const *ml_infer_backend_get_labels (MLInferBackend *self);
gboolean ml_infer_backend_predict (MLInferBackend *self,
    const CVPixelBufferRef *inputs, guint n, MLInferOutputFunc func,
    gpointer user_data, GError **error);

/* Factory. `type` must derive from ML_TYPE_INFER_BACKEND. Registering a
 * name again replaces it. */
void ml_infer_backend_register (const gchar *name, GType type);
MLInferBackend *ml_infer_backend_new (const gchar *name, GError **error);
/* Registered names, sorted (free with g_strfreev). */
gchar **ml_infer_backend_list (void);

G_END_DECLS

#endif /* __ML_INFER_BACKEND_H__ */
