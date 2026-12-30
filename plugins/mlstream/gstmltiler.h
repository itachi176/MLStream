#ifndef __GST_ML_TILER_H__
#define __GST_ML_TILER_H__

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <mlstream/mlpixelbuffermemory.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_TILER (gst_ml_tiler_get_type ())
G_DECLARE_FINAL_TYPE (GstMLTiler, gst_ml_tiler, GST, ML_TILER,
    GstBaseTransform)

struct _GstMLTiler {
  GstBaseTransform parent;

  /* properties (object lock) */
  guint rows;                   /* 0 = auto */
  guint columns;                /* 0 = auto */
  guint width;
  guint height;
  gint show_source;             /* -1 = all, N = only source N */

  /* streaming state */
  MLPixelBufferPool *pool;
  gpointer renderer;            /* MLTilerRenderer *, +1 via CFBridgingRetain */
  guint n_sources;              /* sticky: grid does not shrink on EOS */
  GHashTable *sources;          /* source_id -> MLTilerSource (last frame) */
};

G_END_DECLS

#endif /* __GST_ML_TILER_H__ */
