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
  # mlconfig-private.h, mlflow-private.h (the runner)
  include_directories : include_directories('../libs/mlstreaminfer',
                                            '../libs/mlstreamflow'),
  dependencies : [mlstreammeta_dep, mlstreamflow_dep, gst_dep,
                  dependency('gstreamer-rtsp-server-1.0', version : gst_req)],
  install : true,
  install_rpath : ml_install_rpath)

mlstream_flow = executable('mlstream-flow', 'mlstream-flow.c',
  include_directories : include_directories('../libs/mlstreamflow'),
  dependencies : [mlstreammeta_dep, mlstreamflow_dep, gst_dep],
  install : true,
  install_rpath : ml_install_rpath)

# Runs the flows of MLStream Studio, each in a process of its own.
mlstream_host = executable('mlstream-host', 'mlstream-host.c',
  c_args : ['-DMLSTREAM_VERSION="@0@"'.format(meson.project_version())],
  include_directories : include_directories('../libs/mlstreamflow'),
  dependencies : [mlstreammeta_dep, mlstreamflow_dep, gst_dep],
  install : true,
  install_rpath : ml_install_rpath)
