mlstream_inc = include_directories('include')

install_headers(
  'include/mlstream/mlbatchmeta.h',
  'include/mlstream/mlpixelbuffermemory.h',
  'include/mlstream/mlinfer.h',
  'include/mlstream/mlinferbackend.h',
  'include/mlstream/mlinfertask.h',
  'include/mlstream/mlflownode.h',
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

# --- libmlstreamflow: the nodes of a flow (docs/FLOW_CONTRACT.md), one file
# each in nodes/. json-glib comes with Homebrew's GStreamer.
json_glib_dep = dependency('json-glib-1.0', version : '>= 1.6')
mlstreamflow_lib = shared_library('mlstreamflow',
  'mlstreamflow/mlflownode.c',
  'mlstreamflow/mlflowrules.c',
  'mlstreamflow/mlflowplaces.c',
  'mlstreamflow/nodes/filter.c',
  'mlstreamflow/nodes/if.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep, json_glib_dep, mlstreammeta_dep, apple_dep],
  version : meson.project_version(),
  install : true,
  install_rpath : ml_install_rpath)

mlstreamflow_dep = declare_dependency(
  link_with : mlstreamflow_lib,
  include_directories : mlstream_inc,
  dependencies : [gst_dep, json_glib_dep, mlstreammeta_dep, apple_dep])

pkg.generate(mlstreamflow_lib,
  name : 'mlstreamflow',
  description : 'MLStream flow nodes',
  requires : ['gstreamer-1.0', 'json-glib-1.0', 'mlstreammeta'])
