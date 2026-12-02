# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

gcs_sdk_test_dep = dependency('google_cloud_cpp_storage', required: false)
if not gcs_sdk_test_dep.found()
    message('Google Cloud C++ Storage SDK not found, skipping gcs_gtest build')
    subdir_done()
endif

gcs_test_exe = executable('gcs_gtest',
    sources : [
        'gcs_test.cpp',
        '../../main.cpp',
        '../../common.cpp',
    ],
    include_directories: [nixl_inc_dirs, utils_inc_dirs, plugins_inc_dirs, '.'],
    dependencies : [
        nixl_dep,
        gtest_dep,
        absl_log_dep,
        absl_strings_dep,
        absl_time_dep,
        gcs_sdk_test_dep,
        gcs_backend_interface
    ],
    link_with: [nixl_build_lib],
    install : true
)

test('gcs_gtest', gcs_test_exe)
