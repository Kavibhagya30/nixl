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

#ifndef NIXL_MOCK_GCS_CLIENT_H
#define NIXL_MOCK_GCS_CLIENT_H

#include "gcs_client.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct MockGcsRequest {
    std::string key;
    uintptr_t data_ptr;
    size_t data_len;
    size_t offset;
};

// Fake GCS client for unit tests.
//
// Default behaviour (defer_callbacks == false): callbacks run immediately, inside the call.
// With defer_callbacks == true the callbacks are queued and only run when the test calls
// runPending(). This lets a test observe the "in progress" state, release a request while
// work is still in flight, or destroy the engine with callbacks pending.
class MockGcsClient : public iGcsClient {
public:
    // Global outcomes.
    bool put_success = true;
    bool get_success = true;
    std::optional<bool> object_exists = true;

    // Per-key overrides (take priority over the global outcomes).
    std::map<std::string, bool> key_put_success;
    std::map<std::string, bool> key_get_success;
    std::map<std::string, std::optional<bool>> key_exists;

    bool defer_callbacks = false;

    std::vector<MockGcsRequest> put_requests;
    std::vector<MockGcsRequest> get_requests;
    std::vector<std::string> existence_checks;

    uint8_t get_fill_value = 0xAB;

    void
    putObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) override {
        const std::string k(key);
        put_requests.push_back({k, data_ptr, data_len, offset});

        const auto it = key_put_success.find(k);
        const bool ok = (it != key_put_success.end()) ? it->second : put_success;

        dispatch([callback = std::move(callback), ok]() {
            if (callback) {
                callback(ok);
            }
        });
    }

    void
    getObjectAsync(std::string_view key,
                   uintptr_t data_ptr,
                   size_t data_len,
                   size_t offset,
                   gcs_transfer_callback_t callback) override {
        const std::string k(key);
        get_requests.push_back({k, data_ptr, data_len, offset});

        const auto it = key_get_success.find(k);
        const bool ok = (it != key_get_success.end()) ? it->second : get_success;
        const uint8_t fill = get_fill_value;

        dispatch([callback = std::move(callback), ok, data_ptr, data_len, fill]() {
            if (ok && data_ptr != 0 && data_len > 0) {
                std::fill_n(reinterpret_cast<uint8_t *>(data_ptr), data_len, fill);
            }
            if (callback) {
                callback(ok);
            }
        });
    }

    void
    checkObjectExistsAsync(std::string_view key, gcs_check_callback_t callback) override {
        const std::string k(key);
        existence_checks.push_back(k);

        const auto it = key_exists.find(k);
        const std::optional<bool> result = (it != key_exists.end()) ? it->second : object_exists;

        dispatch([callback = std::move(callback), result]() {
            if (callback) {
                callback(result);
            }
        });
    }

    size_t
    pendingCount() const {
        return pending_.size();
    }

    // Run every queued callback (in submission order).
    void
    runPending() {
        auto work = std::move(pending_);
        pending_.clear();
        for (auto &fn : work) {
            fn();
        }
    }

private:
    void
    dispatch(std::function<void()> fn) {
        if (defer_callbacks) {
            pending_.push_back(std::move(fn));
        } else {
            fn();
        }
    }

    std::vector<std::function<void()>> pending_;
};

#endif // NIXL_MOCK_GCS_CLIENT_H
