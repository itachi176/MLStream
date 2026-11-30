#ifndef __GST_ML_INFER_H__
#define __GST_ML_INFER_H__

#include <VideoToolbox/VideoToolbox.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <mlstream/mlinfer.h>
#include <mlstream/mlpixelbuffermemory.h>

#include "mlinferbackend.h"
#include "mlinferconfig.h"

G_BEGIN_DECLS

#define GST_TYPE_ML_INFER (gst_ml_infer_get_type ())
G_DECLARE_FINAL_TYPE (GstMLInfer, gst_ml_infer, GST, ML_INFER,
    GstBaseTransform)

struct _GstMLInfer {
  GstBaseTransform parent;

  /* properties */
  gchar *config_file;
  gint interval_override;       /* -1 = use config */

  /* state (READY..PLAYING) */
  MLInferConfig config;
  MLInferBackend *backend;
  MLParseDetectorFunc parser;
  gchar **labels;               /* from labels-file or model metadata */
  MLPixelBufferPool *input_pool;        /* model-input sized images */
  VTPixelTransferSessionRef transfer;
  MLDetectionList *detections;
  guint64 batch_counter;
  gboolean warned_no_meta;
};

G_END_DECLS

#endif /* __GST_ML_INFER_H__ */
