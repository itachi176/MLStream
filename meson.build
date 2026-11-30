project('mlstream', 'c', 'objc',
  version : '0.1.0',
  license : 'LGPL-2.1-or-later',
  license_files : 'LICENSE',
  meson_version : '>= 1.1',
  default_options : [
    'c_std=gnu11',
    'warning_level=2',
    'buildtype=debugoptimized',
  ])

if host_machine.system() != 'darwin'
  error('MLStream targets macOS only')
endif

cc = meson.get_compiler('c')
add_project_arguments(cc.get_supported_arguments([
    '-Wno-unused-parameter',
    '-Wno-missing-field-initializers',
  ]), language : ['c', 'objc'])
add_project_arguments('-fobjc-arc', language : 'objc')

gst_req = '>= 1.22'
gst_dep       = dependency('gstreamer-1.0',       version : gst_req)
gst_base_dep  = dependency('gstreamer-base-1.0',  version : gst_req)
gst_video_dep = dependency('gstreamer-video-1.0', version : gst_req)
apple_dep     = dependency('appleframeworks',
                  modules : ['CoreFoundation', 'CoreVideo', 'IOSurface'])

pkg = import('pkgconfig')

# Installed plugin/tools find the installed libraries through this rpath
# (the libraries' install names are @rpath/libmlstream*.dylib).
ml_install_rpath = get_option('prefix') / get_option('libdir')
ml_plugindir = get_option('plugindir') != '' ? get_option('plugindir') : \
  get_option('prefix') / get_option('libdir') / 'gstreamer-1.0'

subdir('libs')
subdir('plugins')
subdir('tools')

if get_option('tests')
  subdir('tests')
endif
