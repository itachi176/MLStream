test_env = environment()
test_env.set('GST_REGISTRY_UPDATE', 'no')
test_env.set('G_DEBUG', 'fatal-warnings,fatal-criticals')

foreach t : [
    ['test_meta',   [mlstreammeta_dep]],
    ['test_memory', [mlstreammemory_dep, mlstreammeta_dep]],
  ]
  exe = executable(t[0], t[0] + '.c', dependencies : t[1])
  test(t[0], exe, env : test_env, timeout : 60)
endforeach
