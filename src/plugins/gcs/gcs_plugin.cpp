/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "nixl_types.h"
#include "gcs_backend.h"
#include "backend/backend_plugin.h"

using gcs_plugin_t = nixlBackendPluginCreator<nixlGcsEngine>;

static const nixl_mem_list_t supported_segments = {DRAM_SEG, OBJ_SEG};

// Parameters understood by the GCS backend (informational defaults).
//   bucket                (required) GCS bucket that holds the objects
//   num_threads           worker threads for GCS calls                  (default 4)
//   max_pending           max queued + running operations               (default 256)
//   retry_non_idempotent  also retry PUT on transient errors            (default false)
static const nixl_b_params_t backend_options = {{"bucket", ""},
                                                {"num_threads", "4"},
                                                {"max_pending", "256"},
                                                {"retry_non_idempotent", "false"}};

extern "C" NIXL_PLUGIN_EXPORT nixlBackendPlugin *
nixl_plugin_init() {
    return gcs_plugin_t::create(
        NIXL_PLUGIN_API_VERSION, "GCS", "0.1.0", backend_options, supported_segments);
}

extern "C" NIXL_PLUGIN_EXPORT void
nixl_plugin_fini() {}
