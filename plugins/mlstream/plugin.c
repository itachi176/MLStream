#define PACKAGE "mlstream"
#include <gst/gst.h>
#include <mlstream/mlpixelbuffermemory.h>

#include "gstmldec.h"
#include "gstmldownload.h"
#include "gstmlinfer.h"
#include "gstmlnode.h"
#include "gstmlosd.h"
#include "gstmlstreammux.h"
#include "gstmltiler.h"
#include "gstmltracker.h"
#include "gstmlurisrcbin.h"
#include "gstmlupload.h"
#include "backends/coreml.h"

static gboolean
plugin_init (GstPlugin *plugin)
{
  gboolean ok = TRUE;

  ml_pixel_buffer_memory_init ();
  ml_coreml_backend_register ();

  ok &= gst_element_register (plugin, "mldec", GST_RANK_NONE,
      GST_TYPE_ML_DEC);
  ok &= gst_element_register (plugin, "mldownload", GST_RANK_NONE,
      GST_TYPE_ML_DOWNLOAD);
  ok &= gst_element_register (plugin, "mlupload", GST_RANK_NONE,
      GST_TYPE_ML_UPLOAD);
  ok &= gst_element_register (plugin, "mlstreammux", GST_RANK_NONE,
      GST_TYPE_ML_STREAMMUX);
  ok &= gst_element_register (plugin, "mltiler", GST_RANK_NONE,
      GST_TYPE_ML_TILER);
  ok &= gst_element_register (plugin, "mlinfer", GST_RANK_NONE,
      GST_TYPE_ML_INFER);
  ok &= gst_element_register (plugin, "mlosd", GST_RANK_NONE,
      GST_TYPE_ML_OSD);
  ok &= gst_element_register (plugin, "mltracker", GST_RANK_NONE,
      GST_TYPE_ML_TRACKER);
  ok &= gst_element_register (plugin, "mlnode", GST_RANK_NONE,
      GST_TYPE_ML_NODE);
  ok &= gst_element_register (plugin, "mlurisrcbin", GST_RANK_NONE,
      GST_TYPE_ML_URI_SRC_BIN);
  return ok;
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, mlstream,
    "MLStream: DeepStream-style analytics for macOS", plugin_init,
    MLSTREAM_VERSION, "LGPL", "MLStream", "MLStream")
