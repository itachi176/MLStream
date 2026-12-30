#ifndef __GST_ML_INFER_H__
#define __GST_ML_INFER_H__

#include <VideoToolbox/VideoToolbox.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlinfer.h>
#include <mlstream/mlinferbackend.h>
#include <mlstream/mlinfertask.h>
#include <mlstream/mlpixelbuffermemory.h>

#include "mlinferconfig.h"
#include "mlpreprocess.h"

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
  MLInferBackend *backend;      /* runs the model ([model] backend) */
  MLInferTask *task;            /* reads its output ([inference] network-type) */
  gchar **labels;               /* from labels-file or the model */
  guint in_width, in_height;    /* model input */
  MLPixelBufferPool *input_pool;        /* model-input sized images */
  MLPreprocessor *preprocessor;         /* Metal (scaler=metal) */
  /* Frames of a batch are processed concurrently (GCD); each slot k has
   * its own scaler session. */
  VTPixelTransferSessionRef transfer[ML_MAX_BATCH_SIZE];
  guint64 batch_counter;
  gboolean warned_no_meta;
  gint warned_task;             /* task errors are logged once */

  /* secondary classifiers: results per tracked object, reused for
   * secondary-reinfer-interval frames */
  gboolean use_cache;
  GMutex cache_lock;
  GHashTable *cache;            /* CacheKey* -> CacheEntry* */
};

G_END_DECLS

#endif /* __GST_ML_INFER_H__ */
