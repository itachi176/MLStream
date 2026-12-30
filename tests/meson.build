gst_app_dep = dependency('gstreamer-app-1.0', version : gst_req)

test_env = environment()
test_env.set('G_DEBUG', 'fatal-criticals')
test_env.prepend('GST_PLUGIN_PATH', mlstream_plugin_dir)
test_env.set('MLSTREAM_ROOT', meson.project_source_root())
test_env.set('RTSP_TEST_SERVER', rtsp_test_server.full_path())

foreach t : [
    ['test_meta',   [mlstreammeta_dep], []],
    ['test_memory', [mlstreammemory_dep, mlstreammeta_dep], []],
    ['test_mldec',  [mlstreammemory_dep, gst_video_dep, gst_app_dep],
                    [gstmlstream]],
    ['test_mlstreammux', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream]],
    ['test_mltiler', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream]],
    ['test_infer_core', [mlstreaminfer_dep], []],
    ['test_mlinfer', [mlstreammeta_dep, gst_app_dep], [gstmlstream]],
    ['test_mlosd', [mlstreammemory_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream]],
    ['test_mltracker', [mlstreammeta_dep, gst_app_dep], [gstmlstream]],
    ['test_mlinfer_tasks', [mlstreaminfer_dep, mlstreammeta_dep, gst_app_dep],
                    [gstmlstream]],
    ['test_mlurisrcbin', [mlstreammeta_dep, gst_app_dep],
                    [gstmlstream, rtsp_test_server]],
  ]
  exe = executable(t[0], t[0] + '.c', dependencies : t[1])
  test(t[0], exe, env : test_env, timeout : 120, depends : t[2])
endforeach

# Metal preprocessing is internal to the plugin: build its source in.
test('test_preprocess', executable('test_preprocess',
    'test_preprocess.c', '../plugins/mlstream/mlpreprocess.m',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [mlstreammemory_dep, mlstreaminfer_dep,
                    dependency('appleframeworks',
                      modules : ['Metal', 'Foundation', 'CoreVideo'])]),
  env : test_env, timeout : 60)

# Tracker core: pure C inside the plugin, built in directly.
test('test_tracker_core', executable('test_tracker_core',
    'test_tracker_core.c', '../plugins/mlstream/mltrackercore.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [mlstreammeta_dep]),
  env : test_env, timeout : 30)

# Reordering depth: internal to the plugin too.
test('test_reorder', executable('test_reorder',
    'test_reorder.c', '../plugins/mlstream/mlreorder.c',
    include_directories : include_directories('../plugins/mlstream'),
    dependencies : [gst_dep, dependency('gstreamer-codecparsers-1.0',
                      version : gst_req)]),
  env : test_env, timeout : 30)

# Python bindings (skipped, exit 77, when that Python has no PyGObject).
python_for_tests = find_program(get_option('python'), 'python3', required : false)
if python_for_tests.found()
  py_env = environment()
  py_env.set('MLSTREAM_ROOT', meson.project_source_root())
  py_env.set('PYTHONPATH', meson.project_source_root() / 'bindings' / 'python')
  py_env.set('MLSTREAM_LIB_DIR', meson.project_build_root() / 'libs')
  py_env.prepend('GST_PLUGIN_PATH', mlstream_plugin_dir)
  test('test_python', python_for_tests,
    args : [files('test_python.py')],
    env : py_env, timeout : 180, depends : [gstmlstream])
endif

# mlstream-app (config parsing, runs, Ctrl+C)
test('test_mlstream_app', find_program('bash'),
  args : [files('test_mlstream_app.sh'), mlstream_app.full_path()],
  env : test_env, timeout : 120, depends : [gstmlstream, mlstream_app])
