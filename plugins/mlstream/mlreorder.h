#ifndef __ML_REORDER_H__
#define __ML_REORDER_H__

#include <gst/gst.h>

G_BEGIN_DECLS

/* Frames to hold back for presentation order, from avcC (hevc=FALSE) or
 * hvcC codec_data; -1 if it cannot be determined. */
gint ml_reorder_depth (gboolean hevc, GstBuffer *codec_data);

G_END_DECLS

#endif /* __ML_REORDER_H__ */
