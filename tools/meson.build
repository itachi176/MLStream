gst_app_dep_tools = dependency('gstreamer-app-1.0', version : gst_req)

executable('mlstream-dump', 'mlstream-dump.c',
  dependencies : [mlstreammeta_dep, gst_app_dep_tools],
  install : true,
  install_rpath : ml_install_rpath)

rtsp_test_server = executable('rtsp-test-server', 'rtsp-test-server.c',
  dependencies : [gst_dep,
                  dependency('gstreamer-rtsp-server-1.0', version : gst_req),
                  dependency('gstreamer-pbutils-1.0', version : gst_req)],
  install : true)

mlstream_app = executable('mlstream-app', 'mlstream-app.c',
  # mlconfig-private.h
  include_directories : include_directories('../libs/mlstreaminfer'),
  dependencies : [mlstreammeta_dep, gst_dep,
                  dependency('gstreamer-rtsp-server-1.0', version : gst_req)],
  install : true,
  install_rpath : ml_install_rpath)
