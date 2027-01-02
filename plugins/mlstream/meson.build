vt_dep = dependency('appleframeworks',
  modules : ['VideoToolbox', 'CoreMedia', 'CoreVideo', 'CoreFoundation'])
metal_dep = dependency('appleframeworks',
  modules : ['Metal', 'Foundation', 'CoreVideo'])
coreml_dep = dependency('appleframeworks', modules : ['CoreML', 'Foundation'])
draw_dep = dependency('appleframeworks', modules : ['CoreGraphics', 'CoreText'])
codecparsers_dep = dependency('gstreamer-codecparsers-1.0', version : gst_req)

gstmlstream = shared_library('gstmlstream',
  'plugin.c',
  'gstmldec.c',
  'mlreorder.c',
  'gstmldownload.c',
  'gstmlstreammux.c',
  'gstmlupload.c',
  'gstmltiler.m',
  'gstmlinfer.c',
  'gstmlurisrcbin.c',
  'mlclockdrift.c',
  'gstmlosd.c',
  'mlosdlook.c',
  'gstmltracker.c',
  'gstmlnode.c',
  'mltrackercore.c',
  'mltextrows.c',
  'mlinferconfig.c',
  'backends/coreml.m',
  'backends/coremlcache.m',
  'mlpreprocess.m',
  c_args : ['-DMLSTREAM_VERSION="@0@"'.format(meson.project_version())],
  # mlconfig-private.h
  include_directories : include_directories('../../libs/mlstreaminfer'),
  dependencies : [gst_dep, gst_base_dep, gst_video_dep, vt_dep, metal_dep,
                  coreml_dep, draw_dep, codecparsers_dep, mlstreaminfer_dep,
                  mlstreamflow_dep,
                  mlstreammeta_dep, mlstreammemory_dep],
  install : true,
  install_dir : ml_plugindir,
  install_rpath : ml_install_rpath)

# Directory containing the built plugin, for GST_PLUGIN_PATH in tests/tools.
mlstream_plugin_dir = meson.current_build_dir()
