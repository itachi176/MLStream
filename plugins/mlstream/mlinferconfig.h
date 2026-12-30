/*
 * mlinfer configuration file (INI, read with GKeyFile). The keys below are
 * mlinfer's own; the backend and the task read theirs from the same file
 * (kept in `kf`): see mlinferbackend.h and mlinfertask.h.
 *
 * The notes on the right are not part of the file: a comment needs a line of
 * its own. A malformed value is an error (mlconfig-private.h).
 *
 *   [model]
 *   backend=coreml                               ; registered backend
 *   model-location=../models/yolov8n.mlpackage   ; relative to this file
 *   labels-file=../models/coco.txt               ; optional (else model labels)
 *   compute-units=all                            ; coreml: all | ane | gpu | cpu
 *   [preprocess]
 *   scaling=letterbox                            ; letterbox | stretch
 *   scaler=metal                                 ; metal (GPU) | vt (HW scaler)
 *   pad-value=114                                ; letterbox grey (metal only)
 *   [inference]
 *   network-type=detector                        ; registered task: detector |
 *                                                ; classifier | custom
 *   process-mode=primary                         ; primary (whole frame) |
 *                                                ; secondary (object crops)
 *   interval=0                                   ; skip N batches between runs
 *   unique-id=1
 *   ; secondary only (DeepStream key names):
 *   operate-on-gie-id=1                          ; objects of this unique-id
 *   operate-on-class-ids=2;5;7                   ; only these classes
 *   input-object-min-width=32                    ; skip smaller objects
 *   input-object-min-height=32
 *   secondary-reinfer-interval=15                ; tracked objects: reuse
 *                                                ; results for N frames
 *                                                ; (classifier, ctc;
 *                                                ; 0 = always)
 *   [parser] / [detector] / [classifier]         ; read by the task
 */
#ifndef __ML_INFER_CONFIG_H__
#define __ML_INFER_CONFIG_H__

#include <glib.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

typedef enum {
  ML_PROCESS_PRIMARY,
  ML_PROCESS_SECONDARY,
} MLProcessMode;

typedef struct {
  gchar *path;                  /* the config file itself */
  GKeyFile *kf;                 /* whole file, for the backend and task */
  gchar *backend;
  gchar *model_location;        /* absolute */
  gchar *labels_file;           /* absolute or NULL */
  gboolean letterbox;
  gboolean metal_scaler;        /* else VTPixelTransfer */
  guint8 pad_value;
  gchar *network_type;          /* task name */
  MLProcessMode process_mode;
  guint interval;
  gint unique_id;
  /* secondary */
  gint operate_on_gie_id;       /* -1: any */
  gint *operate_on_class_ids;   /* NULL: any */
  gsize n_operate_on_class_ids;
  guint min_width, min_height;
  guint reinfer_interval;
} MLInferConfig;

gboolean ml_infer_config_load (MLInferConfig *cfg, const gchar *path,
    GError **error);
void ml_infer_config_clear (MLInferConfig *cfg);
/* Secondary: is this object an input? */
gboolean ml_infer_config_wants_object (const MLInferConfig *cfg,
    const MLObjectMeta *o);

G_END_DECLS

#endif /* __ML_INFER_CONFIG_H__ */
