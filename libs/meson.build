mlstream_inc = include_directories('include')

install_headers(
  'include/mlstream/mlbatchmeta.h',
  'include/mlstream/mlpixelbuffermemory.h',
  subdir : 'mlstream')

# --- libmlstreammeta: batch/frame/object metadata -------------------------
mlstreammeta_lib = shared_library('mlstreammeta',
  'mlstreammeta/mlbatchmeta.c',
  include_directories : mlstream_inc,
  dependencies : [gst_dep],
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
