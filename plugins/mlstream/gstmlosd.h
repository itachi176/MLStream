#ifndef __GST_ML_OSD_H__
#define __GST_ML_OSD_H__

#include <CoreText/CoreText.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_OSD (gst_ml_osd_get_type ())
G_DECLARE_FINAL_TYPE (GstMLOsd, gst_ml_osd, GST, ML_OSD, GstBaseTransform)

struct _GstMLOsd {
  GstBaseTransform parent;

  /* properties (object lock) */
  gboolean display_bbox;
  gboolean display_text;
  gdouble border_width;
  gdouble text_size;
  gboolean display_fps;
  gboolean display_values;
  guint64 in_marks;             /* 0: everything */
  guint64 upstream;             /* 0: every value */
  gchar *shapes_json;
  GPtrArray *shapes;            /* MLOsdShape*; NULL: none. Never changed,
                                 * replaced as a whole */
  gboolean running;

  /* drawing resources (streaming thread) */
  CGColorSpaceRef colorspace;
  CTFontRef font;
  gdouble font_size;            /* size `font` was created with */
  GHashTable *fps_stats;        /* source_id -> MLOsdFps */
};

G_END_DECLS

#endif /* __GST_ML_OSD_H__ */
