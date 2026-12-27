project('gitadorahax', 'c', 'cpp', version: '4.2_pre',
    default_options: [
        'cpp_std=c++23',
        'buildtype=release',
        'strip=true',
        'werror=true',
    ],
    meson_version: '>=1.2.0',
)

add_project_link_arguments('-static', language: 'cpp')
add_project_arguments(
    '-DVER_STRING="' + meson.project_version() + '"',
    '-DNOMINMAX',
    '-DWIN32_LEAN_AND_MEAN',
    language: 'cpp',
)

if host_machine.cpu_family() == 'x86_64'
    bits = 64
elif host_machine.cpu_family() == 'x86'
    bits = 32
else
    error('Unsupported CPU family: ' + host_machine.cpu_family())
endif

# Meson's strip option normally applies only on install. Both hook DLLs
# also ship directly from the build directory. Keep unstripped builds
# available for source-level debugging, independently of the in-game panel.
hook_link_args = []
if bits == 64 and host_machine.system() == 'windows' and get_option('buildtype') == 'release'
    add_project_arguments('-ffunction-sections', '-fdata-sections', language: ['c', 'cpp'])
    hook_link_args = ['-Wl,--gc-sections']
    if get_option('strip') and not get_option('debug')
        hook_link_args += ['-Wl,--strip-all']
    endif
endif

# note: not using fmt from the wrapdb because it needs pkgconfig which doesn't
# work for cross builds
fmt_lib = static_library('fmt',
    sources: [
        'src/3rd_party/fmt/src/format.cc',
        'src/3rd_party/fmt/src/os.cc',
    ],
    include_directories: 'src/3rd_party/fmt/include',
)

fmt_dep = declare_dependency(
    include_directories: 'src/3rd_party/fmt/include',
    link_with: fmt_lib,
)

third_party = static_library('3rd_party',
    sources: [
        'src/3rd_party/GuillotineBinPack.cpp',
        'src/3rd_party/Rect.cpp',
        'src/3rd_party/lodepng.cpp',
        'src/3rd_party/stb_dxt.cpp',
        'src/3rd_party/md5.cpp',

        'src/3rd_party/libsquish/alpha.cpp',
        'src/3rd_party/libsquish/clusterfit.cpp',
        'src/3rd_party/libsquish/colourblock.cpp',
        'src/3rd_party/libsquish/colourfit.cpp',
        'src/3rd_party/libsquish/colourset.cpp',
        'src/3rd_party/libsquish/maths.cpp',
        'src/3rd_party/libsquish/rangefit.cpp',
        'src/3rd_party/libsquish/singlecolourfit.cpp',
        'src/3rd_party/libsquish/squish.cpp',

        'src/3rd_party/minhook/src/buffer.c',
        'src/3rd_party/minhook/src/hde/hde32.c',
        'src/3rd_party/minhook/src/hde/hde64.c',
        'src/3rd_party/minhook/src/hook.c',
        'src/3rd_party/minhook/src/trampoline.c',
    ],
    # ignore warnings in 3rd party libs
    cpp_args: '-w',
)

texbin_lib = static_library('texbin', 'src/texbin.cpp', dependencies: fmt_dep)
texbin_verbose_lib = static_library('texbin_verbose',
    'src/texbin.cpp',
    cpp_args: '-DTEXBIN_VERBOSE',
    dependencies: fmt_dep,
)

select_timer_sources = files('src/select_timer_targets.cpp', 'src/select_timer_early.cpp', 'src/select_timer_mid.cpp',
                             'src/select_timer_fuzz.cpp', 'src/select_timer_delta.cpp')
premium_sources = []
layeredfs_deps = [fmt_dep]
if bits == 64
    comctl32 = meson.get_compiler('cpp').find_library('comctl32')
    layeredfs_deps += [comctl32]
    premium_sources = files('src/premium_history.cpp', 'src/premium_stage.cpp',
                            'src/hook_ini.cpp', 'src/premium_config.cpp', 'src/premium_transfer.cpp', 'src/premium_layout.cpp',
                            'src/select_timer.cpp', 'src/native_error.cpp',
                            'src/playlog.cpp', 'src/playlog_native.cpp',
                            'src/hyper_random.cpp', 'src/hyper_options.cpp',
                            'src/song_search.cpp', 'src/song_search_native.cpp',
                            'src/song_search_layer.cpp', 'src/song_search_text.cpp',
                            'src/song_search_paint.cpp', 'src/song_search_d3d9.cpp') + select_timer_sources
endif

layeredfs_lib = static_library('layeredfs',
    sources: [
        'src/arc.cpp',
        'src/avs.cpp',
        'src/config.cpp',
        'src/dllmain.cpp',
        'src/gitadora_customs.cpp',
        'src/hook.cpp',
        'src/imagefs.cpp',
        'src/log.cpp',
        'src/modpath_handler.cpp',
        'src/ramfs_demangler.cpp',
        'src/texture_packer.cpp',
        'src/utils.cpp',
    ] + premium_sources,
    link_with: third_party,
    dependencies: layeredfs_deps,
)

avs_standalone_lib = static_library('avs_standalone',
    sources: 'src/avs_standalone.cpp',
    dependencies: fmt_dep,
)

if bits == 64
    # Only the debug target links the panel, hotkey and minidump writer.
    hyper_labels = import('windows').compile_resources('src/hyper_options.rc',
        include_directories: 'src', depend_files: files('src/hyper_options.bin'))
    gitadora_variants = []
    foreach with_panel : [false, true]
        variant = with_panel ? 'gitadorahax-debug' : 'gitadorahax'
        gitadora_variants += [shared_library(variant,
            link_args: hook_link_args,
            link_with: [layeredfs_lib, texbin_lib],
            sources: ['src/buildconfig.cpp', hyper_labels] + (with_panel ? ['src/debug_panel.cpp'] : []),
            cpp_args: ['-DGITADORA_CUSTOMS', '-DCFG_LOGFILE'] + (with_panel ? ['-DGITADORA_DEBUG'] : []),
            dependencies: fmt_dep,
            name_prefix: '',
            install_dir: '/',
            install: true,
        )]
    endforeach
    alias_target('gitadorahax-both', gitadora_variants)
    executable('gitadora_customs_probe',
        sources: ['tests/customs_probe.cpp', 'src/buildconfig.cpp'],
        include_directories: 'src',
        link_with: [layeredfs_lib, texbin_lib],
        dependencies: fmt_dep,
        build_by_default: false,
    )
endif

gtest_proj = subproject('gtest', required: false, default_options: {'default_library': 'static'})
gtest_main_dep = gtest_proj.get_variable('gtest_main_dep')
gmock_dep = gtest_proj.get_variable('gmock_dep')

if bits == 64
    test('search subscreen controls', executable('song_search_layer_tests',
        sources: ['tests/song_search_layer_tests.cpp', 'src/song_search.cpp', 'src/song_search_layer.cpp',
                  'src/song_search_text.cpp', 'src/song_search_paint.cpp'],
        dependencies: comctl32, link_with: third_party, include_directories: 'src',
        cpp_args: '-UNDEBUG', build_by_default: false))
    test('song search', executable('song_search_tests',
        sources: ['tests/song_search_tests.cpp', 'src/song_search.cpp'], include_directories: 'src',
        cpp_args: '-UNDEBUG', build_by_default: false))
    executable('song_search_native', sources: ['tests/song_search_native.cpp', 'src/song_search.cpp'],
        include_directories: 'src', cpp_args: '-UNDEBUG', link_args: '-municode', build_by_default: false)
    test('normal song-select timer', executable('select_timer_tests',
        sources: ['tests/select_timer_tests.cpp'] + select_timer_sources, include_directories: 'src',
        cpp_args: '-UNDEBUG', link_args: '-municode', build_by_default: false))
    test('premium session settings', executable('premium_config_tests',
        sources: ['tests/premium_config_tests.cpp', 'src/buildconfig.cpp'], include_directories: 'src',
        link_with: layeredfs_lib, dependencies: [gtest_main_dep, fmt_dep],
        build_by_default: false))
    foreach probe : ['premium_history_native', 'premium_stage_native', 'premium_history_legacy_native']
        executable(probe, sources: ['tests' / (probe + '.cpp'), 'src/buildconfig.cpp'], include_directories: 'src',
            link_with: layeredfs_lib, dependencies: fmt_dep, cpp_args: '-UNDEBUG',
            link_args: '-municode', build_by_default: false)
    endforeach
    playlog_probe = executable('playlog_native', sources: ['tests/playlog_native.cpp', 'src/playlog.cpp'],
        include_directories: 'src', link_with: third_party, dependencies: fmt_dep,
        cpp_args: '-UNDEBUG', link_args: '-municode', build_by_default: false)
    test('Playlog recording', playlog_probe, args: ['--self-test'])
    executable('premium_transfer_native', sources: ['tests/premium_transfer_native.cpp', 'src/premium_stage.cpp'],
        include_directories: 'src', link_with: third_party, dependencies: fmt_dep, cpp_args: '-UNDEBUG',
        link_args: '-municode', build_by_default: false)
endif

# Test texture packing independently of AVS.
test('texture packing', executable('texture_packer_tests',
        sources: 'src/texture_packer_tests.cpp',
        link_with: layeredfs_lib,
        dependencies: [gtest_main_dep, fmt_dep],
        build_by_default: false,
    ),
)

default_build_config = static_library('default_build_config',
    sources: 'src/buildconfig.cpp'
)

test('commandline parsing test', executable('test_commandline',
        sources: 'src/test_commandline.cpp',
        link_with: [layeredfs_lib, texbin_lib, avs_standalone_lib, default_build_config],
        dependencies: [gtest_main_dep, gmock_dep, fmt_dep],
        build_by_default: false,
    ),
    workdir: meson.current_source_dir(),
    args: [
        '--layered-disable',
        '--layered-verbose',
        '--layered-devmode',
        '--layered-allowlist=allowed,these folders',
        '--layered-blocklist=blocked,these folders',
        '--layered-logfile=some logfile.log',
        '--layered-data-mods-folder=./some modfolder',
    ]
)
