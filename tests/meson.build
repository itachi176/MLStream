gst_app_dep = dependency('gstreamer-app-1.0', version : gst_req)

test_env = environment()
test_env.set('G_DEBUG', 'fatal-criticals')
test_env.prepend('GST_PLUGIN_PATH', mlstream_plugin_dir)
test_env.set('MLSTREAM_ROOT', meson.project_source_root())
test_env.set('RTSP_TEST_SERVER', rtsp_test_server.full_path())
test_env.set('MLSTREAM_CACHE_DIR', meson.current_build_dir() / 'cache')
test_env.set('MLSTREAM_HOST', mlstream_host.full_path())

# Loses VideoToolbox sessions for test_mldec; only a library loaded at start
# can replace a system function.
vtlost_dep = declare_dependency(link_with : shared_library('vtlost',
    'vtlost.c',
    dependencies : dependency('appleframeworks',
      modules : ['VideoToolbox', 'CoreMedia', 'CoreFoundation'])))

# Suites: "core" is plain computation, "media" decodes video or uses the GPU,
# which virtual machines (.github/workflows/ci.yml) do not always do right.
foreach t : [
    ['test_meta',   [mlstreammeta_dep, apple_dep], [], 'core'],
    ['test_memory', [mlstreammemory_dep, mlstreammeta_dep], [], 'core'],
    ['test_mldec',  [mlstreammemory_dep, gst_video_dep, gst_app_dep,
                    vtlost_dep], [gstmlstream], 'media'],
    ['test_mlstreammux', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream], 'media'],
    ['test_mltiler', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream], 'media'],
    ['test_infer_core', [mlstreaminfer_dep], [], 'core'],
    ['test_flow_nodes', [mlstreamflow_dep, gst_app_dep], [gstmlstream], 'core'],
    ['test_flow_steps', [mlstreamflow_dep, mlstreammeta_dep,
                    dependency('appleframeworks', modules : ['CoreVideo'])], [],
                    'core'],
    ['test_mlinfer', [mlstreammeta_dep, gst_app_dep], [gstmlstream], 'media'],
    ['test_mlosd', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream], 'media'],
    ['test_mltracker', [mlstreammeta_dep, gst_app_dep], [gstmlstream],
                    'media'],
    ['test_mlstream_dump', [mlstreammeta_dep, gst_app_dep, gst_base_dep],
                    [gstmlstream], 'media'],
    ['test_mlinfer_tasks', [mlstreaminfer_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream], 'media'],
    ['test_mlurisrcbin', [mlstreammeta_dep, gst_app_dep],
                    [gstmlstream, rtsp_test_server], 'media'],
  ]
  exe = executable(t[0], t[0] + '.c', dependencies : t[1])
  # test_mlurisrcbin waits for cameras in real time, a minute in all
  test(t[0], exe, env : test_env, timeout : 240, depends : t[2],
    suite : t[3])
endforeach

# Flows. Reading and checking them needs no video.
test_flow = executable('test_flow', 'test_flow.c',
  dependencies : [mlstreamflow_dep])
flow_check_env = environment()
flow_check_env.set('G_DEBUG', 'fatal-criticals')
flow_check_env.set('MLSTREAM_FLOW_NO_VIDEO', '1')
test('test_flow_check', test_flow, env : flow_check_env, suite : 'core')
test('test_flow', test_flow, env : test_env, timeout : 360, suite : 'media',
  depends : [gstmlstream, rtsp_test_server])

# Metal preprocessing is internal to the plugin: build its source in.
test('test_preprocess', executable('test_preprocess',
    'test_preprocess.c', '../plugins/mlstream/mlpreprocess.m',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [mlstreammemory_dep, mlstreaminfer_dep,
                    dependency('appleframeworks',
                      modules : ['Metal', 'Foundation', 'CoreVideo'])]),
  env : test_env, timeout : 60, suite : 'media')

# (on the CPU)
test('test_coreml', executable('test_coreml', 'test_coreml.m',
    dependencies : [mlstreaminfer_dep,
                    dependency('appleframeworks',
                      modules : ['CoreML', 'Foundation', 'CoreVideo'])]),
  env : test_env, timeout : 60, depends : [gstmlstream], suite : 'core')

# Tracker core: pure C inside the plugin, built in directly.
test('test_tracker_core', executable('test_tracker_core',
    'test_tracker_core.c', '../plugins/mlstream/mltrackercore.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [mlstreammeta_dep]),
  env : test_env, timeout : 30, suite : 'core')

# Two lines of text on one object: the same.
test('test_text_rows', executable('test_text_rows',
    'test_text_rows.c', '../plugins/mlstream/mltextrows.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [mlstreammeta_dep,
                    dependency('appleframeworks', modules : ['CoreVideo'])]),
  env : test_env, timeout : 30, suite : 'core')

# Reordering depth: internal to the plugin too.
test('test_reorder', executable('test_reorder',
    'test_reorder.c', '../plugins/mlstream/mlreorder.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [gst_dep, dependency('gstreamer-codecparsers-1.0',
                      version : gst_req)]),
  env : test_env, timeout : 30, suite : 'core')

# Camera clocks: the same.
test('test_clock_drift', executable('test_clock_drift',
    'test_clock_drift.c', '../plugins/mlstream/mlclockdrift.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [gst_dep]),
  env : test_env, timeout : 30, suite : 'core')

# Python bindings (skipped, exit 77, when that Python has no PyGObject).
python_for_tests = find_program(get_option('python'), 'python3', required : false)
if python_for_tests.found()
  py_env = environment()
  py_env.set('MLSTREAM_ROOT', meson.project_source_root())
  py_env.set('PYTHONPATH', meson.project_source_root() / 'bindings' / 'python')
  py_env.set('MLSTREAM_LIB_DIR', meson.project_build_root() / 'libs')
  py_env.set('RTSP_TEST_SERVER', rtsp_test_server.full_path())
  py_env.set('MLSTREAM_CACHE_DIR', meson.current_build_dir() / 'cache')
  py_env.prepend('GST_PLUGIN_PATH', mlstream_plugin_dir)
  test('test_python', python_for_tests,
    args : [files('test_python.py')],
    env : py_env, timeout : 180, depends : [gstmlstream, rtsp_test_server],
    suite : 'media')
endif

# mlstream-app (config parsing, runs, Ctrl+C)
test('test_mlstream_app', find_program('bash'),
  args : [files('test_mlstream_app.sh'), mlstream_app.full_path()],
  env : test_env, timeout : 120, suite : 'media',
  depends : [gstmlstream, mlstream_app, rtsp_test_server])

# mlstream-host, and pictures between two processes
test('test_host', executable('test_host', 'test_host.c',
    dependencies : [mlstreamflow_dep]),
  env : test_env, timeout : 120, suite : 'media',
  depends : [gstmlstream, mlstream_host])

# mlstream-flow
test('test_mlstream_flow', find_program('bash'),
  args : [files('test_mlstream_flow.sh'), mlstream_flow.full_path()],
  env : test_env, timeout : 120, suite : 'media',
  depends : [gstmlstream, mlstream_flow])
