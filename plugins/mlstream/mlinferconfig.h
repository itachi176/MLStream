/*
 * mlinfer configuration file (INI, read with GKeyFile).
 *
 *   [model]
 *   model-location=../models/yolov8n.mlpackage   ; relative to this file
 *   labels-file=../models/coco.txt               ; optional (else model metadata)
 *   compute-units=all                            ; all | ane | gpu | cpu
 *   [preprocess]
 *   scaling=letterbox                            ; letterbox | stretch
 *   scaler=metal                                 ; metal (GPU) | vt (HW scaler)
 *   pad-value=114                                ; letterbox grey (metal only)
 *   [inference]
 *   network-type=detector                        ; detector (more later)
 *   process-mode=primary                         ; primary (secondary later)
 *   interval=0                                   ; skip N batches between runs
 *   unique-id=1
 *   [parser]
 *   name=yolo                                    ; registered parser name
 *   [detector]
 *   threshold=0.25
 *   nms-iou=0.45
 *   class-agnostic-nms=false
 *   max-detections=300
 *   filter-classes=0;2                           ; optional: keep only these
 */
#ifndef __ML_INFER_CONFIG_H__
#define __ML_INFER_CONFIG_H__

#include <glib.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

typedef enum {
  ML_NETWORK_DETECTOR,
} MLNetworkType;

typedef enum {
  ML_PROCESS_PRIMARY,
} MLProcessMode;

typedef struct {
  gchar *path;                  /* the config file itself */
  gchar *model_location;        /* absolute */
  gchar *labels_file;           /* absolute or NULL */
  gchar *compute_units;
  gboolean letterbox;
  gboolean metal_scaler;        /* else VTPixelTransfer */
  guint8 pad_value;
  MLNetworkType network_type;
  MLProcessMode process_mode;
  guint interval;
  gint unique_id;
  gchar *parser;
  MLDetectorParams detector;
  gint *filter_classes;         /* NULL = keep all */
  gsize n_filter_classes;
} MLInferConfig;

gboolean ml_infer_config_load (MLInferConfig *cfg, const gchar *path,
    GError **error);
void ml_infer_config_clear (MLInferConfig *cfg);
gboolean ml_infer_config_keeps_class (const MLInferConfig *cfg, gint class_id);

G_END_DECLS

#endif /* __ML_INFER_CONFIG_H__ */
