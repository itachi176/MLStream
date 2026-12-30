/*
 * MLStream inference ABI: what model backends produce and output parsers
 * consume. Stable C API so custom parsers can live in their own .dylib
 * (like DeepStream's custom-lib-path / parse-bbox-func-name).
 *
 *   backend (Core ML, Vision, ...) --MLTensor[]--> parser --MLDetection[]-->
 *   mlinfer maps model coordinates back to the frame and writes
 *   MLObjectMeta.
 *
 * Parsers work purely in MODEL INPUT coordinates (e.g. 0..640); letterbox /
 * ROI mapping is done by the caller using MLNetworkInfo.
 */
#ifndef __ML_INFER_H__
#define __ML_INFER_H__

#include <glib.h>
#include <mlstream/mlbatchmeta.h>

G_BEGIN_DECLS

#define ML_TENSOR_MAX_DIMS 8

typedef enum {
  ML_TENSOR_FLOAT32,
  ML_TENSOR_FLOAT16,
  ML_TENSOR_FLOAT64,
  ML_TENSOR_INT32,
} MLTensorType;

/* A read-only view of one model output. Strides are in ELEMENTS. */
typedef struct {
  const gchar *name;
  MLTensorType dtype;
  guint ndims;
  gint64 shape[ML_TENSOR_MAX_DIMS];
  gint64 strides[ML_TENSOR_MAX_DIMS];
  const void *data;
} MLTensor;

/* Element at a flat element offset, converted to float. */
gfloat ml_tensor_get (const MLTensor *t, gint64 offset);
/* Find an output by name; NULL if absent. */
const MLTensor *ml_tensors_find (const MLTensor *tensors, guint n,
    const gchar *name);

/* How a frame region was fed to the model. */
typedef struct {
  guint width;                  /* model input size */
  guint height;
  MLRect roi;                   /* source region (frame pixels) */
  gfloat scale_x;               /* model px per source px */
  gfloat scale_y;
  gfloat pad_x;                 /* letterbox offset in model px */
  gfloat pad_y;
} MLNetworkInfo;

/* Fill scale/pad for feeding `roi` into a width x height input. */
void ml_network_info_init (MLNetworkInfo *net, guint width, guint height,
    const MLRect *roi, gboolean letterbox);
/* Model-input rect -> frame rect (clamped to the ROI). */
MLRect ml_network_info_to_frame (const MLNetworkInfo *net, const MLRect *r);

/* ---- Detector parsers --------------------------------------------------- */

typedef struct {
  MLRect rect;                  /* model input coordinates */
  gint class_id;
  gfloat confidence;
} MLDetection;

typedef struct {
  gfloat threshold;             /* min confidence */
  gfloat nms_iou;               /* <= 0 disables NMS */
  gboolean class_agnostic_nms;
  guint num_classes;            /* 0 = infer from the tensor */
  guint max_detections;         /* 0 = unlimited */
  /* The whole model config file, for parser-specific keys (by convention
   * in [parser]); may be NULL (tests, direct calls). Read-only. */
  GKeyFile *config;
} MLDetectorParams;

typedef struct _MLDetectionList MLDetectionList;

MLDetectionList *ml_detection_list_new (void);
void ml_detection_list_free (MLDetectionList *list);
void ml_detection_list_clear (MLDetectionList *list);
void ml_detection_list_add (MLDetectionList *list, const MLDetection *d);
guint ml_detection_list_len (const MLDetectionList *list);
const MLDetection *ml_detection_list_get (const MLDetectionList *list,
    guint index);

/* Greedy NMS in place (highest confidence first), then truncate. */
void ml_detection_list_nms (MLDetectionList *list, gfloat iou,
    gboolean class_agnostic, guint max_detections);

gfloat ml_rect_iou (const MLRect *a, const MLRect *b);

/* Parser signature. Built-in and custom (.dylib) parsers are identical. */
typedef gboolean (*MLParseDetectorFunc) (const MLTensor *outputs,
    guint n_outputs, const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out);

/* Registry. Built-ins ("yolo") are registered on first use. */
void ml_infer_register_detector_parser (const gchar *name,
    MLParseDetectorFunc func);
MLParseDetectorFunc ml_infer_get_detector_parser (const gchar *name);

/* ---- Built-in parsers --------------------------------------------------- */

/* Ultralytics YOLOv8/v11 raw head: one output [1, 4 + C, N] (or
 * [1, N, 4 + C]); boxes are cx, cy, w, h in input pixels, then C class
 * scores (already sigmoid). Applies threshold + NMS from params. */
gboolean ml_parse_yolo (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out);

/* RT-DETR (Ultralytics): one output [1, N, 6] (end-to-end: cx, cy, w, h,
 * score, class) or [1, N, 4 + C] (raw: cx, cy, w, h, C class scores);
 * boxes normalised to the model input. One query per object: no NMS
 * unless params->nms_iou > 0. */
gboolean ml_parse_rtdetr (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out);

/* DBNet text detection (PaddleOCR PP-OCR det): one output, a text
 * probability map [1, 1, H, W]; regions above bin-threshold, scored by the
 * mean probability in the (slanted) rectangle around them (>=
 * params->threshold), unclipped: class 0 boxes, axis-aligned.
 * [parser] keys via params->config: bin-threshold=0.3 unclip-ratio=1.5
 * min-size=3 max-candidates=1000. */
gboolean ml_parse_db (const MLTensor *outputs, guint n_outputs,
    const MLNetworkInfo *net, const MLDetectorParams *params,
    MLDetectionList *out);

G_END_DECLS

#endif /* __ML_INFER_H__ */
