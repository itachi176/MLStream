#ifndef __GST_ML_DOWNLOAD_H__
#define __GST_ML_DOWNLOAD_H__

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_DOWNLOAD (gst_ml_download_get_type ())
G_DECLARE_FINAL_TYPE (GstMLDownload, gst_ml_download, GST, ML_DOWNLOAD,
    GstBaseTransform)

G_END_DECLS

#endif /* __GST_ML_DOWNLOAD_H__ */
