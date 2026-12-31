#ifndef __GST_ML_TRACKER_H__
#define __GST_ML_TRACKER_H__

#include <gst/base/gstbasetransform.h>

#include "mltrackercore.h"

G_BEGIN_DECLS

#define GST_TYPE_ML_TRACKER (gst_ml_tracker_get_type ())
G_DECLARE_FINAL_TYPE (GstMLTracker, gst_ml_tracker, GST, ML_TRACKER,
    GstBaseTransform)

struct _GstMLTracker {
  GstBaseTransform parent;

  /* properties (object lock), applied when the element starts */
  MLTrackerParams params;
  guint64 in_marks;             /* 0: every object */
  gint out_port;                /* -1: no marks */

  /* streaming thread */
  MLTrackerCore *core;
  GHashTable *last_frame;       /* source_id -> last frame_num + 1 */
  GArray *dets;                 /* MLTrackerDet scratch */
  GPtrArray *objs;              /* MLObjectMeta* matching dets */
  GArray *out;                  /* MLTrackerOut scratch */
  guint64 reporting;            /* models that say when they looked */
};

G_END_DECLS

#endif /* __GST_ML_TRACKER_H__ */
