#ifndef __GST_ML_UPLOAD_H__
#define __GST_ML_UPLOAD_H__

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_ML_UPLOAD (gst_ml_upload_get_type ())
G_DECLARE_FINAL_TYPE (GstMLUpload, gst_ml_upload, GST, ML_UPLOAD,
    GstBaseTransform)

G_END_DECLS

#endif /* __GST_ML_UPLOAD_H__ */
