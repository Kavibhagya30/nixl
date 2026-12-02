/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "gcs_backend.h"

#include "common/backend.h"
#include "common/nixl_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

bool
isValidPrepXferParams(
    const nixl_xfer_op_t &operation,
    const nixl_meta_dlist_t &local,
    const nixl_meta_dlist_t &remote,
    const std::string &remote_agent,
    const std::string &local_agent)
{
    if (operation != NIXL_WRITE &&
        operation != NIXL_READ) {
        NIXL_ERROR << "Invalid GCS transfer operation";
        return false;
    }

    if (remote_agent != local_agent) {
        NIXL_WARN
            << "Remote agent does not match local agent";
    }

    if (local.getType() != DRAM_SEG) {
        NIXL_ERROR
            << "GCS local memory must be DRAM_SEG";
        return false;
    }

    if (remote.getType() != OBJ_SEG) {
        NIXL_ERROR
            << "GCS remote memory must be OBJ_SEG";
        return false;
    }

    if (local.descCount() != remote.descCount()) {
        NIXL_ERROR
            << "Local and remote descriptor counts differ";
        return false;
    }

    return true;
}

class nixlGcsBackendReqH : public nixlBackendReqH {
public:
    std::vector<std::future<nixl_status_t>>
        statusFutures_;

    nixl_status_t
    getOverallStatus()
    {
        auto it = statusFutures_.begin();

        while (it != statusFutures_.end()) {
            if (it->wait_for(
                    std::chrono::seconds(0)) ==
                std::future_status::ready) {

                const auto status = it->get();

                if (status != NIXL_SUCCESS) {
                    statusFutures_.clear();
                    return status;
                }

                it = statusFutures_.erase(it);
            }
            else {
                return NIXL_IN_PROG;
            }
        }

        return NIXL_SUCCESS;
    }
};

class nixlGcsMetadata : public nixlBackendMD {
public:
    nixlGcsMetadata(nixl_mem_t nixl_mem,
                    uint64_t dev_id,
                    std::string obj_key)
        : nixlBackendMD(true),
          nixlMem(nixl_mem),
          devId(dev_id),
          objKey(std::move(obj_key))
    {}

    nixl_mem_t nixlMem;
    uint64_t devId;
    std::string objKey;
};

} // namespace

nixlGcsEngineImpl::nixlGcsEngineImpl(
    const nixlBackendInitParams *init_params)
{
    if (!init_params ||
        !init_params->customParams) {
        throw std::runtime_error(
            "GCS backend initialization parameters are missing");
    }

    const auto &params =
        *init_params->customParams;

    const auto bucket_it =
        params.find("bucket");

    if (bucket_it == params.end() ||
        bucket_it->second.empty()) {
        throw std::runtime_error(
            "GCS backend requires a 'bucket' parameter");
    }

    // Optional tuning parameters (all have defaults):
    //   num_threads          worker threads for GCS calls        (default 4)
    //   max_pending          max queued + running operations     (default 256)
    //   retry_non_idempotent retry PUT too (see GcsClientConfig) (default false)
    GcsClientConfig config;
    config.numThreads = nixl::getBackendParamDefaulted(
        init_params->customParams, "num_threads", config.numThreads);
    config.maxPending = nixl::getBackendParamDefaulted(
        init_params->customParams, "max_pending", config.maxPending);
    config.retryNonIdempotent = nixl::getBackendParamDefaulted(
        init_params->customParams, "retry_non_idempotent", config.retryNonIdempotent);

    if (config.numThreads == 0 || config.maxPending == 0) {
        throw std::runtime_error(
            "GCS backend parameters 'num_threads' and 'max_pending' must be greater than 0");
    }

    gcsClient_ =
        std::make_shared<GcsClient>(
            bucket_it->second, config);

    NIXL_INFO
        << "Initialized GCS backend for bucket: "
        << bucket_it->second;
}
nixlGcsEngineImpl::nixlGcsEngineImpl(
    const nixlBackendInitParams *init_params,
    std::shared_ptr<iGcsClient> client)
{
    if (!init_params || !init_params->customParams) {
        throw std::runtime_error(
            "GCS backend initialization parameters are missing");
    }

    if (!client) {
        throw std::runtime_error(
            "GCS client cannot be null");
    }

    gcsClient_ = std::move(client);

    NIXL_INFO << "Initialized GCS backend with injected client";
}
nixlGcsEngineImpl::~nixlGcsEngineImpl() = default;

nixl_mem_list_t
nixlGcsEngineImpl::getSupportedMems() const
{
    return {DRAM_SEG, OBJ_SEG};
}

nixl_status_t
nixlGcsEngineImpl::registerMem(
    const nixlBlobDesc &mem,
    const nixl_mem_t &nixl_mem,
    nixlBackendMD *&out)
{
    if (nixl_mem != DRAM_SEG &&
        nixl_mem != OBJ_SEG) {
        return NIXL_ERR_NOT_SUPPORTED;
    }

    if (nixl_mem == DRAM_SEG) {
        out = nullptr;
        return NIXL_SUCCESS;
    }

    const std::string object_key =
        mem.metaInfo.empty()
            ? std::to_string(mem.devId)
            : mem.metaInfo;

    {
        std::lock_guard<std::mutex> lock(regMutex_);

        auto it = regs_.find(mem.devId);
        if (it != regs_.end() && it->second.objKey != object_key) {
            NIXL_ERROR
                << "GCS: devId " << mem.devId
                << " is already registered for object '" << it->second.objKey
                << "'; refusing to also map it to '" << object_key
                << "'. Use a unique devId for every object.";
            return NIXL_ERR_INVALID_PARAM;
        }

        auto &entry = regs_[mem.devId];
        entry.objKey = object_key;
        ++entry.refCount;
    }

    auto metadata =
        std::make_unique<nixlGcsMetadata>(
            nixl_mem,
            mem.devId,
            object_key);

    out = metadata.release();

    return NIXL_SUCCESS;
}

nixl_status_t
nixlGcsEngineImpl::deregisterMem(
    nixlBackendMD *meta)
{
    if (!meta) {
        // DRAM registrations carry no backend metadata.
        return NIXL_SUCCESS;
    }

    if (const auto *gcs_meta = dynamic_cast<const nixlGcsMetadata *>(meta)) {
        if (gcs_meta->nixlMem == OBJ_SEG) {
            std::lock_guard<std::mutex> lock(regMutex_);

            auto it = regs_.find(gcs_meta->devId);
            if (it != regs_.end() && it->second.objKey == gcs_meta->objKey) {
                if (it->second.refCount <= 1) {
                    regs_.erase(it);
                } else {
                    --it->second.refCount;
                }
            }
        }
    }

    delete meta;

    return NIXL_SUCCESS;
}

nixl_status_t
nixlGcsEngineImpl::queryMem(
    const nixl_reg_dlist_t &descs,
    std::vector<nixl_query_resp_t> &resp) const
{
    resp.assign(
        descs.descCount(),
        std::nullopt);

    if (!gcsClient_) {
        return NIXL_ERR_BACKEND;
    }

    struct QueryState {
        std::shared_ptr<std::promise<void>> promise;
        std::shared_ptr<std::atomic<bool>> completed;
    };

    std::vector<std::future<void>> futures;
    std::vector<QueryState> states;

    futures.reserve(descs.descCount());
    states.reserve(descs.descCount());

    std::atomic<bool> has_error{false};

    constexpr auto timeout =
        std::chrono::seconds(30);

    for (int i = 0;
         i < descs.descCount();
         ++i) {

        const auto &desc = descs[i];

        auto state =
            QueryState{
                std::make_shared<std::promise<void>>(),
                std::make_shared<std::atomic<bool>>(false)};

        auto future =
            state.promise->get_future();

        gcsClient_->checkObjectExistsAsync(
            desc.metaInfo,
            [&resp,
             &has_error,
             i,
             promise = state.promise,
             completed = state.completed](
                std::optional<bool> exists) {

                if (completed->exchange(true)) {
                    return;
                }

                if (!exists.has_value()) {
                    has_error.store(
                        true,
                        std::memory_order_relaxed);
                }
                else if (*exists) {
                    resp[i] =
                        nixl_query_resp_t{
                            nixl_b_params_t{}};
                }

                try {
                    promise->set_value();
                }
                catch (...) {
                }
            });

        futures.push_back(
            std::move(future));

        states.push_back(
            std::move(state));
    }

    for (size_t i = 0;
         i < futures.size();
         ++i) {

        if (futures[i].wait_for(timeout) ==
            std::future_status::timeout) {

            if (!states[i].completed->exchange(true)) {
                has_error.store(
                    true,
                    std::memory_order_relaxed);

                try {
                    states[i].promise->set_value();
                }
                catch (...) {
                }
            }

            NIXL_ERROR
                << "GCS object existence query timed out";
        }
    }

    for (auto &future : futures) {
        future.wait();
    }

    return has_error.load(
               std::memory_order_relaxed)
        ? NIXL_ERR_BACKEND
        : NIXL_SUCCESS;
}

nixl_status_t
nixlGcsEngineImpl::prepXfer(
    const nixl_xfer_op_t &operation,
    const nixl_meta_dlist_t &local,
    const nixl_meta_dlist_t &remote,
    const std::string &remote_agent,
    const std::string &local_agent,
    nixlBackendReqH *&handle,
    const nixl_opt_b_args_t *opt_args) const
{
    (void)opt_args;

    if (!isValidPrepXferParams(
            operation,
            local,
            remote,
            remote_agent,
            local_agent)) {
        return NIXL_ERR_INVALID_PARAM;
    }

    auto request =
        std::make_unique<nixlGcsBackendReqH>();

    handle = request.release();

    return NIXL_SUCCESS;
}

nixl_status_t
nixlGcsEngineImpl::postXfer(
    const nixl_xfer_op_t &operation,
    const nixl_meta_dlist_t &local,
    const nixl_meta_dlist_t &remote,
    const std::string &remote_agent,
    nixlBackendReqH *&handle,
    const nixl_opt_b_args_t *opt_args) const
{
    (void)remote_agent;
    (void)opt_args;

    if (!handle) {
        return NIXL_ERR_INVALID_PARAM;
    }

    auto *request =
        static_cast<nixlGcsBackendReqH *>(handle);
    // Validate all object mappings before starting any transfers.
    // Validate all object metadata before submitting transfers.
    for (int i = 0; i < local.descCount(); ++i) {
        const auto &remote_desc = remote[i];

        if (!remote_desc.metadataP) {
            NIXL_ERROR << "GCS object metadata is missing";
            return NIXL_ERR_INVALID_PARAM;
        }

        const auto *gcs_meta =
            dynamic_cast<const nixlGcsMetadata *>(
                remote_desc.metadataP);

        if (!gcs_meta || gcs_meta->nixlMem != OBJ_SEG) {
            NIXL_ERROR << "Invalid GCS object metadata";
            return NIXL_ERR_INVALID_PARAM;
        }
    }

    for (int i = 0; i < local.descCount(); ++i) {
        const auto &local_desc = local[i];
        const auto &remote_desc = remote[i];

        const auto *gcs_meta =
            static_cast<const nixlGcsMetadata *>(
                remote_desc.metadataP);

        const std::string &object_key = gcs_meta->objKey;

        auto promise =
            std::make_shared<std::promise<nixl_status_t>>();

        request->statusFutures_.push_back(
            promise->get_future());

        const uintptr_t data_ptr = local_desc.addr;
        const size_t data_len = local_desc.len;
        const size_t offset = remote_desc.addr;

        auto completed =
            std::make_shared<std::atomic<bool>>(false);

        auto callback =
            [promise, completed](bool success) {
                if (completed->exchange(true)) {
                    return;
                }

                promise->set_value(
                    success ? NIXL_SUCCESS : NIXL_ERR_BACKEND);
            };

        if (operation == NIXL_WRITE) {
            gcsClient_->putObjectAsync(
                object_key,
                data_ptr,
                data_len,
                offset,
                std::move(callback));
        } else {
            gcsClient_->getObjectAsync(
                object_key,
                data_ptr,
                data_len,
                offset,
                std::move(callback));
        }
    }
    return NIXL_IN_PROG;
}

nixl_status_t
nixlGcsEngineImpl::checkXfer(
    nixlBackendReqH *handle) const
{
    if (!handle) {
        return NIXL_ERR_INVALID_PARAM;
    }

    auto *request =
        static_cast<nixlGcsBackendReqH *>(handle);

    return request->getOverallStatus();
}

nixl_status_t
nixlGcsEngineImpl::releaseReqH(
    nixlBackendReqH *handle) const
{
    if (!handle) {
        return NIXL_ERR_INVALID_PARAM;
    }

    auto *request =
        static_cast<nixlGcsBackendReqH *>(handle);

    delete request;

    return NIXL_SUCCESS;
}

nixlGcsEngine::nixlGcsEngine(
    const nixlBackendInitParams *init_params)
    : nixlBackendEngine(init_params),
      impl_(
          std::make_unique<nixlGcsEngineImpl>(
              init_params))
{}

nixlGcsEngine::~nixlGcsEngine() = default;

nixl_mem_list_t
nixlGcsEngine::getSupportedMems() const
{
    return impl_->getSupportedMems();
}

nixl_status_t
nixlGcsEngine::registerMem(
    const nixlBlobDesc &mem,
    const nixl_mem_t &nixl_mem,
    nixlBackendMD *&out)
{
    return impl_->registerMem(
        mem,
        nixl_mem,
        out);
}

nixl_status_t
nixlGcsEngine::deregisterMem(
    nixlBackendMD *meta)
{
    return impl_->deregisterMem(meta);
}

nixl_status_t
nixlGcsEngine::queryMem(
    const nixl_reg_dlist_t &descs,
    std::vector<nixl_query_resp_t> &resp) const
{
    return impl_->queryMem(
        descs,
        resp);
}

nixl_status_t
nixlGcsEngine::prepXfer(
    const nixl_xfer_op_t &operation,
    const nixl_meta_dlist_t &local,
    const nixl_meta_dlist_t &remote,
    const std::string &remote_agent,
    nixlBackendReqH *&handle,
    const nixl_opt_b_args_t *opt_args) const
{
    return impl_->prepXfer(
        operation,
        local,
        remote,
        remote_agent,
        localAgent,
        handle,
        opt_args);
}

nixl_status_t
nixlGcsEngine::postXfer(
    const nixl_xfer_op_t &operation,
    const nixl_meta_dlist_t &local,
    const nixl_meta_dlist_t &remote,
    const std::string &remote_agent,
    nixlBackendReqH *&handle,
    const nixl_opt_b_args_t *opt_args) const
{
    return impl_->postXfer(
        operation,
        local,
        remote,
        remote_agent,
        handle,
        opt_args);
}

nixl_status_t
nixlGcsEngine::checkXfer(
    nixlBackendReqH *handle) const
{
    return impl_->checkXfer(handle);
}

nixl_status_t
nixlGcsEngine::releaseReqH(
    nixlBackendReqH *handle) const
{
    return impl_->releaseReqH(handle);
}
