/*
 * Inference tasks: what a model's output means. Abstract GObject class; a
 * task turns the output tensors of one input (a frame, or an object crop
 * for secondary inference) into metadata. mlinfer creates one by name
 * ([inference] network-type=... in the model config file) through a
 * registry, like backends (mlinferbackend.h).
 *
 *   MLInferTask (abstract)
 *    ├ detector     boxes -> MLObjectMeta (children of the object when
 *    │              secondary); output decoding by a named parser
 *    │              ([parser] name=yolo, or a registered custom one)
 *    ├ classifier   class scores -> MLClassification on the object
 *    │              (secondary) or the frame (primary)
 *    └ ctc          text recognition: the string as an MLClassification
 *
 * New kinds of model (segmentation, pose, ...) are new subclasses; an
 * application or a custom-lib-path library can register its own, or
 * subclass the built-in ones (G_DEFINE_TYPE (..., ML_TYPE_CLASSIFIER_TASK))
 * and override process().
 */
#ifndef __ML_INFER_TASK_H__
#define __ML_INFER_TASK_H__

#include <glib-object.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

#define ML_TYPE_INFER_TASK (ml_infer_task_get_type ())
G_DECLARE_DERIVABLE_TYPE (MLInferTask, ml_infer_task, ML, INFER_TASK,
    GObject)

/* One model input. */
typedef struct {
  MLFrameMeta *frame;
  /* Secondary inference: the object the input was cropped from; NULL when
   * the input is the whole frame. */
  MLObjectMeta *object;
  /* Model input <-> frame coordinates (roi = the crop). */
  const MLNetworkInfo *net;
  gint unique_id;               /* [inference] unique-id */
  const gchar *const *labels;   /* labels-file or model labels, or NULL */
} MLInferTaskInput;

struct _MLInferTaskClass {
  GObjectClass parent_class;

  /* Read the task's own groups of the model config file (paths are
   * relative to config_path). Optional. */
  gboolean (*configure) (MLInferTask *self, GKeyFile *config,
      const gchar *config_path, GError **error);
  /* Outputs of one input -> metadata. Called from several threads at
   * once, for different frames. */
  gboolean (*process) (MLInferTask *self, const MLTensor *outputs,
      guint n_outputs, const MLInferTaskInput *input, GError **error);

  /*< private >*/
  gpointer _reserved[8];
};

gboolean ml_infer_task_configure (MLInferTask *self, GKeyFile *config,
    const gchar *config_path, GError **error);
gboolean ml_infer_task_process (MLInferTask *self, const MLTensor *outputs,
    guint n_outputs, const MLInferTaskInput *input, GError **error);

/* Factory. `type` must derive from ML_TYPE_INFER_TASK. Built-ins
 * ("detector", "classifier") are registered on first use. */
void ml_infer_task_register (const gchar *name, GType type);
MLInferTask *ml_infer_task_new (const gchar *name, GError **error);
gchar **ml_infer_task_list (void);

/* ---- Built-in tasks ----------------------------------------------------- */

/* [parser] name=yolo
 * [detector] threshold nms-iou class-agnostic-nms max-detections
 *            num-classes filter-classes filter-class-names (as in the
 *            labels; both given: both must agree) */
#define ML_TYPE_DETECTOR_TASK (ml_detector_task_get_type ())
GType ml_detector_task_get_type (void);

/* [classifier]
 *   threshold=0.5        min probability kept
 *   top-k=1              results per input (multi-label: top-k > 1)
 *   activation=none      none | softmax | sigmoid, applied to the scores
 *   output-name=         tensor to read (default: the first one with
 *                        more than one element) */
#define ML_TYPE_CLASSIFIER_TASK (ml_classifier_task_get_type ())
GType ml_classifier_task_get_type (void);

/* "ctc": text recognition (CTC head, e.g. PaddleOCR rec), greedy decoding
 * with the labels file as dictionary; the text is an MLClassification label.
 * [ctc] threshold=0.5 blank-index=0 use-space-char=true output-name= */
#define ML_TYPE_CTC_TASK (ml_ctc_task_get_type ())
GType ml_ctc_task_get_type (void);

G_END_DECLS

#endif /* __ML_INFER_TASK_H__ */
