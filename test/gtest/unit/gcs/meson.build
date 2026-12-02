# SPDX-License-Identifier: Apache-2.0

gcs_test_sources = ['gcs.cpp', 'gcs_hardening.cpp']

gcs_unit_test_dep = declare_dependency(
    sources: gcs_test_sources,
    include_directories: [
        nixl_inc_dirs,
        utils_inc_dirs,
        '../../../../src/plugins/gcs',
    ],
    dependencies: [
        gcs_backend_interface,
    ],
)
