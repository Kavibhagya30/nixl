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

#ifndef NIXL_GCS_CLIENT_H
#define NIXL_GCS_CLIENT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

using gcs_transfer_callback_t = std::function<void(bool success)>;

// std::optional<bool>: true = exists, false = not found, std::nullopt = request error
using gcs_check_callback_t = std::function<void(std::optional<bool> exists)>;

/**
 * Tunables for the real GCS client. Every field has a safe default, so
 * `GcsClient(bucket)` keeps working exactly as before.
 */
struct GcsClientConfig {
    /** Worker threads that run the blocking Google Cloud calls. */
    size_t numThreads = 4;

    /** Maximum number of queued + running operations before new ones are rejected. */
    size_t maxPending = 256;

    /**
     * false (default): StrictIdempotencyPolicy. Operations that are not provably
     *                  idempotent (e.g. an upload without a precondition) are not retried.
     * true:            AlwaysRetryIdempotencyPolicy. A failed PUT is retried. This is safe for
     *                  NIXL WRITE (whole-object overwrite with the same bytes) as long as
     *                  there is a single writer per key.
     */
    bool retryNonIdempotent = false;
};

class iGcsClient {
public:
    virtual ~iGcsClient() = default;

    virtual void
    putObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) = 0;

    virtual void
    getObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) = 0;

    virtual void
    checkObjectExistsAsync(std::string_view key, gcs_check_callback_t callback) = 0;
};

class GcsClient : public iGcsClient {
public:
    explicit GcsClient(const std::string &bucket,
                       const GcsClientConfig &config = GcsClientConfig{});
    ~GcsClient() override;

    void
    putObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) override;

    void
    getObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) override;

    void
    checkObjectExistsAsync(std::string_view key, gcs_check_callback_t callback) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

#endif
