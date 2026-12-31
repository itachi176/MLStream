#ifndef __GST_ML_NODE_H__
#define __GST_ML_NODE_H__

#include <gst/base/gstbasetransform.h>
#include <mlstream/mlflownode.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_NODE (gst_ml_node_get_type ())
G_DECLARE_FINAL_TYPE (GstMLNode, gst_ml_node, GST, ML_NODE, GstBaseTransform)

struct _GstMLNode {
  GstBaseTransform parent;

  /* properties (object lock) */
  gchar *type;
  gchar *settings;
  guint64 in_marks;
  guint64 upstream;
  guint out_port;

  MLFlowNode *node;             /* while started (object lock) */

  /* streaming thread */
  GHashTable *last_frame;       /* source_id -> last frame_num */
  GPtrArray *rows;              /* MLObjectMeta* scratch */
};

G_END_DECLS

#endif /* __GST_ML_NODE_H__ */
