gcs_sources = files(
    'gcs_backend.cpp',
    'gcs_backend.h',
    'gcs_client.cpp',
    'gcs_client.h',
    'gcs_plugin.cpp',
)

gcs_sdk_dep = dependency('google_cloud_cpp_storage', required: false)
gcs_asio_dep = dependency('asio', required: false)
if not gcs_sdk_dep.found() or not gcs_asio_dep.found()
    if is_explicit_enable
        error('GCS plugin requested but google_cloud_cpp_storage or asio was not found')
    endif
    message('Google Cloud C++ Storage SDK or asio not found, skipping GCS plugin')
    subdir_done()
endif

gcs_deps = [
    nixl_infra,
    nixl_common_dep,
    gcs_sdk_dep,
    gcs_asio_dep,
]

gcs_backend_lib = shared_library(
    'GCS',
    gcs_sources,
    dependencies: gcs_deps,
    include_directories: [nixl_inc_dirs, utils_inc_dirs],
    cpp_args: ['-Wno-error=deprecated-declarations'],
    install: true,
    name_prefix: 'libplugin_',
    install_dir: plugin_install_dir,
    install_rpath: '$ORIGIN/..')

if get_option('buildtype') == 'debug'
    run_command('sh', '-c',
        'echo "GCS=' + gcs_backend_lib.full_path() + '" >> ' + plugin_build_dir + '/pluginlist',
        check: true)
endif

gcs_backend_interface = declare_dependency(
    link_with: gcs_backend_lib,
    include_directories: [
        nixl_inc_dirs,
        utils_inc_dirs,
        include_directories('.'),
    ],
)
