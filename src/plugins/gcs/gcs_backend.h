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

#ifndef NIXL_GCS_BACKEND_H
#define NIXL_GCS_BACKEND_H

#include "backend/backend_engine.h"
#include "gcs_client.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class nixlGcsEngineImpl {
public:
    explicit nixlGcsEngineImpl(const nixlBackendInitParams *init_params);

    // Test constructor: use an injected (mock) client instead of a real GCS client.
    nixlGcsEngineImpl(const nixlBackendInitParams *init_params, std::shared_ptr<iGcsClient> client);

    ~nixlGcsEngineImpl();

    nixl_mem_list_t
    getSupportedMems() const;

    nixl_status_t
    registerMem(const nixlBlobDesc &mem, const nixl_mem_t &nixl_mem, nixlBackendMD *&out);

    nixl_status_t
    deregisterMem(nixlBackendMD *meta);

    nixl_status_t
    queryMem(const nixl_reg_dlist_t &descs, std::vector<nixl_query_resp_t> &resp) const;

    nixl_status_t
    prepXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             const std::string &local_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args) const;

    nixl_status_t
    postXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args) const;

    nixl_status_t
    checkXfer(nixlBackendReqH *handle) const;

    nixl_status_t
    releaseReqH(nixlBackendReqH *handle) const;

private:
    std::shared_ptr<iGcsClient> gcsClient_;

    // Validation-only registry: devId -> {object key, number of registrations}.
    // NIXL identifies an OBJ_SEG region by (addr, len, devId); the object key is NOT part of
    // that identity. Two registrations with the same devId but different keys would be
    // indistinguishable to the core and silently route to one key, so they are rejected here.
    // Routing itself never reads this map (the key travels in the descriptor metadata).
    struct RegEntry {
        std::string objKey;
        size_t refCount = 0;
    };

    std::mutex regMutex_;
    std::unordered_map<uint64_t, RegEntry> regs_;
};

class nixlGcsEngine : public nixlBackendEngine {
public:
    explicit nixlGcsEngine(const nixlBackendInitParams *init_params);

    ~nixlGcsEngine() override;

    bool
    supportsRemote() const override {
        return false;
    }

    bool
    supportsLocal() const override {
        return true;
    }

    bool
    supportsNotif() const override {
        return false;
    }

    nixl_mem_list_t
    getSupportedMems() const override;

    nixl_status_t
    registerMem(const nixlBlobDesc &mem, const nixl_mem_t &nixl_mem, nixlBackendMD *&out) override;

    nixl_status_t
    deregisterMem(nixlBackendMD *meta) override;

    nixl_status_t
    queryMem(const nixl_reg_dlist_t &descs, std::vector<nixl_query_resp_t> &resp) const override;

    nixl_status_t
    connect(const std::string &remote_agent) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    disconnect(const std::string &remote_agent) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    unloadMD(nixlBackendMD *input) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    prepXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args = nullptr) const override;

    nixl_status_t
    postXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args = nullptr) const override;

    nixl_status_t
    checkXfer(nixlBackendReqH *handle) const override;

    nixl_status_t
    releaseReqH(nixlBackendReqH *handle) const override;

    nixl_status_t
    loadLocalMD(nixlBackendMD *input, nixlBackendMD *&output) override {
        output = input;
        return NIXL_SUCCESS;
    }

private:
    std::unique_ptr<nixlGcsEngineImpl> impl_;
};

#endif
