mlstream_inc = include_directories('include')

install_headers(
  'include/mlstream/mlbatchmeta.h',
  'include/mlstream/mlpixelbuffermemory.h',
  'include/mlstream/mlinfer.h',
  'include/mlstream/mlinferbackend.h',
  'include/mlstream/mlinfertask.h',
  'include/mlstream/mlflow.h',
  'include/mlstream/mlflownode.h',
  'include/mlstream/mlpictureport.h',
  'include/mlstream/mlutil.h',
  subdir : 'mlstream')

# --- libmlstreammeta: batch/frame/object metadata -------------------------
mlstreammeta_lib = shared_library('mlstreammeta',
  'mlstreammeta/mlbatchmeta.c',
  'mlstreammeta/mlutil.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep,
                  dependency('appleframeworks', modules : ['CoreFoundation'])],
  version : meson.project_version(),
  install : true)

mlstreammeta_dep = declare_dependency(
  link_with : mlstreammeta_lib,
  include_directories : mlstream_inc,
  dependencies : [gst_dep])

pkg.generate(mlstreammeta_lib,
  name : 'mlstreammeta',
  description : 'MLStream batch metadata',
  requires : ['gstreamer-1.0'])

# --- libmlstreammemory: CVPixelBuffer-backed GstMemory --------------------
mlstreammemory_lib = shared_library('mlstreammemory',
  'mlstreammemory/mlpixelbuffermemory.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep, gst_video_dep, apple_dep],
  version : meson.project_version(),
  install : true)

mlstreammemory_dep = declare_dependency(
  link_with : mlstreammemory_lib,
  include_directories : mlstream_inc,
  dependencies : [gst_dep, gst_video_dep, apple_dep])

pkg.generate(mlstreammemory_lib,
  name : 'mlstreammemory',
  description : 'MLStream CVPixelBuffer GstMemory',
  requires : ['gstreamer-1.0', 'gstreamer-video-1.0'])

# --- libmlstreaminfer: tensors, parsers, NMS, backend and task base classes
# (stable ABI for custom parsers, backends and tasks)
accelerate_dep = dependency('appleframeworks', modules : ['Accelerate'])
mlstreaminfer_lib = shared_library('mlstreaminfer',
  'mlstreaminfer/mlinfer.c',
  'mlstreaminfer/mlinferbackend.c',
  'mlstreaminfer/mlinfertask.c',
  'mlstreaminfer/parsers/yolo.c',
  'mlstreaminfer/parsers/rtdetr.c',
  'mlstreaminfer/parsers/db.c',
  'mlstreaminfer/tasks/detector.c',
  'mlstreaminfer/tasks/classifier.c',
  'mlstreaminfer/tasks/ctc.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep, mlstreammeta_dep, accelerate_dep, apple_dep],
  version : meson.project_version(),
  install : true,
  install_rpath : ml_install_rpath)

mlstreaminfer_dep = declare_dependency(
  link_with : mlstreaminfer_lib,
  include_directories : mlstream_inc,
  dependencies : [gst_dep, mlstreammeta_dep, apple_dep])

pkg.generate(mlstreaminfer_lib,
  name : 'mlstreaminfer',
  description : 'MLStream inference ABI (tensors, parsers)',
  requires : ['gstreamer-1.0'])

# --- libmlstreamflow: flows (docs/FLOW_CONTRACT.md), their nodes one file each
# in nodes/. json-glib comes with Homebrew's GStreamer, curl with macOS.
json_glib_dep = dependency('json-glib-1.0', version : '>= 1.6')
curl_dep = cc.find_library('curl', has_headers : 'curl/curl.h')
picture_dep = dependency('appleframeworks',
  modules : ['CoreGraphics', 'ImageIO', 'VideoToolbox'])
mlstreamflow_lib = shared_library('mlstreamflow',
  'mlstreamflow/mlflow.c',
  'mlstreamflow/mlflowissues.c',
  'mlstreamflow/mlflowjson.c',
  'mlstreamflow/mlflowkeep.c',
  'mlstreamflow/mlflownode.c',
  'mlstreamflow/mlflowpicture.c',
  'mlstreamflow/mlflowplan.c',
  'mlstreamflow/mlflowrows.c',
  'mlstreamflow/mlflowrun.c',
  'mlstreamflow/mlflowtypes.c',
  'mlstreamflow/mlpictureport.c',
  'mlstreamflow/mlrunner.c',
  'mlstreamflow/mlflowrules.c',
  'mlstreamflow/mlflowplaces.c',
  'mlstreamflow/nodes/begin.c',
  'mlstreamflow/nodes/best.c',
  'mlstreamflow/nodes/count.c',
  'mlstreamflow/nodes/filter.c',
  'mlstreamflow/nodes/if.c',
  'mlstreamflow/nodes/line.c',
  'mlstreamflow/nodes/python.c',
  'mlstreamflow/nodes/save.c',
  'mlstreamflow/nodes/send.c',
  'mlstreamflow/nodes/zone.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep, json_glib_dep, mlstreammeta_dep,
                  mlstreammemory_dep, apple_dep, curl_dep, picture_dep],
  version : meson.project_version(),
  install : true,
  install_rpath : ml_install_rpath)

mlstreamflow_dep = declare_dependency(
  link_with : mlstreamflow_lib,
  include_directories : mlstream_inc,
  dependencies : [gst_dep, json_glib_dep, mlstreammeta_dep, apple_dep])

pkg.generate(mlstreamflow_lib,
  name : 'mlstreamflow',
  description : 'MLStream flows and their nodes',
  requires : ['gstreamer-1.0', 'json-glib-1.0', 'mlstreammeta'])

# The models that flows name ("deim", "yolo", "text"), found next to the
# library. The models themselves are exported by the user (../models).
install_data(
  '../configs/deim_n.ini',
  '../configs/plate.ini',
  '../configs/ppocrv5_det.ini',
  '../configs/ppocrv5_rec_en.ini',
  '../configs/text_labels.txt',
  '../configs/yolov8n.ini',
  '../configs/yolov8n_cls.ini',
  install_dir : get_option('datadir') / 'mlstream' / 'configs')
install_data(
  '../tools/export_common.sh',
  '../tools/export_deim.sh',
  '../tools/export_plate.sh',
  '../tools/export_ppocr.sh',
  '../tools/export_versions.txt',
  '../tools/export_yolo.sh',
  install_mode : 'rwxr-xr-x',
  install_dir : get_option('datadir') / 'mlstream' / 'tools')
