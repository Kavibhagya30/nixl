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

#include "gcs_client.h"
#include "common/nixl_log.h"

#include <google/cloud/options.h>
#include <google/cloud/storage/options.h>
#include <google/cloud/storage/retry_policy.h>
#include <google/cloud/storage/client.h>
#include <asio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

namespace {

using GcsClock = std::chrono::steady_clock;

long long
elapsedMs(GcsClock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(GcsClock::now() - start).count();
}

// One-line, human readable description of a Google Cloud status.
// Example: "code=7 message=Permission denied on bucket x"
std::string
describe(const google::cloud::Status &status) {
    std::ostringstream out;
    out << "code=" << static_cast<int>(status.code()) << " message=" << status.message();
    return out.str();
}

google::cloud::Options
makeOptions(const GcsClientConfig &config) {
    namespace gcs = google::cloud::storage;

    auto options =
        google::cloud::Options{}
            .set<gcs::RetryPolicyOption>(std::make_shared<gcs::LimitedErrorCountRetryPolicy>(3))
            .set<gcs::BackoffPolicyOption>(std::make_shared<gcs::ExponentialBackoffPolicy>(
                std::chrono::milliseconds(500), std::chrono::seconds(2), 2.0))
            .set<gcs::TransferStallTimeoutOption>(std::chrono::seconds(30));

    if (config.retryNonIdempotent) {
        options.set<gcs::IdempotencyPolicyOption>(
            std::make_shared<gcs::AlwaysRetryIdempotencyPolicy>());
    } else {
        options.set<gcs::IdempotencyPolicyOption>(std::make_shared<gcs::StrictIdempotencyPolicy>());
    }
    return options;
}

} // namespace

class GcsClient::Impl {
public:
    Impl(const std::string &bucket, const GcsClientConfig &config)
        : client_(makeOptions(config)),
          bucket_(bucket),
          maxPending_(std::max<size_t>(1, config.maxPending)),
          pool_(std::max<size_t>(1, config.numThreads)) {
        NIXL_INFO << "GCS client: bucket=" << bucket_
                  << ", threads=" << std::max<size_t>(1, config.numThreads)
                  << ", max_pending=" << maxPending_
                  << ", retry_non_idempotent=" << (config.retryNonIdempotent ? "true" : "false");
    }

    ~Impl() {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            shuttingDown_ = true;
            idle_.wait(lock, [this] { return pending_ == 0; });
        }

        pool_.stop();
        pool_.join();
    }

    // Queue a task. Returns false if it was rejected (shutting down or queue full).
    template<typename Task>
    bool
    submit(Task &&task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shuttingDown_ || pending_ >= maxPending_) {
                const auto count = ++rejected_;
                // Log the first rejection and then every 100th one, so a full queue
                // does not flood the log.
                if (count == 1 || count % 100 == 0) {
                    NIXL_ERROR << "GCS task submission rejected: shutting_down="
                               << (shuttingDown_ ? "true" : "false") << ", pending=" << pending_
                               << ", max_pending=" << maxPending_ << ", rejected_total=" << count;
                }
                return false;
            }
            ++pending_;
        }

        auto finish = [this] {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                --pending_;
            }
            idle_.notify_all();
        };

        try {
            asio::post(pool_, [finish, task = std::forward<Task>(task)]() mutable {
                try {
                    task();
                }
                catch (const std::exception &e) {
                    NIXL_ERROR << "GCS worker task exception: " << e.what();
                }
                catch (...) {
                    NIXL_ERROR << "GCS worker task failed with an unknown exception";
                }
                finish();
            });
        }
        catch (const std::exception &e) {
            finish();
            NIXL_ERROR << "GCS task could not be queued: " << e.what();
            return false;
        }
        catch (...) {
            finish();
            NIXL_ERROR << "GCS task could not be queued due to an unknown exception";
            return false;
        }

        return true;
    }

    google::cloud::storage::Client client_;
    std::string bucket_;

private:
    const size_t maxPending_;
    asio::thread_pool pool_;
    std::mutex mutex_;
    std::condition_variable idle_;
    size_t pending_ = 0;
    size_t rejected_ = 0;
    bool shuttingDown_ = false;
};

GcsClient::GcsClient(const std::string &bucket, const GcsClientConfig &config)
    : impl_(std::make_unique<Impl>(bucket, config)) {}

GcsClient::~GcsClient() = default;

void
GcsClient::putObjectAsync(std::string_view key,
                          uintptr_t data_ptr,
                          size_t data_len,
                          size_t offset,
                          gcs_transfer_callback_t callback) {
    const std::string object_key(key);
    const std::string bucket = impl_->bucket_;
    auto client = impl_->client_;
    auto callback_ptr = std::make_shared<gcs_transfer_callback_t>(std::move(callback));

    const bool submitted = impl_->submit(
        [client, bucket, object_key, data_ptr, data_len, offset, callback_ptr]() mutable {
            const auto start = GcsClock::now();

            NIXL_DEBUG << "GCS PUT started: bucket=" << bucket << ", object=" << object_key
                       << ", bytes=" << data_len << ", offset=" << offset;

            bool success = false;

            try {
                if (offset != 0) {
                    NIXL_ERROR << "GCS PUT rejected: non-zero offset=" << offset
                               << " (partial writes are not supported), object=" << object_key;
                } else {
                    auto stream = client.WriteObject(bucket, object_key);

                    stream.write(reinterpret_cast<const char *>(data_ptr),
                                 static_cast<std::streamsize>(data_len));

                    stream.Close();

                    const auto &metadata = stream.metadata();
                    success = metadata.ok();
                    if (!success) {
                        NIXL_ERROR << "GCS PUT status: bucket=" << bucket
                                   << ", object=" << object_key << ", "
                                   << describe(metadata.status());
                    }
                }
            }
            catch (const std::exception &e) {
                NIXL_ERROR << "GCS PUT exception: bucket=" << bucket << ", object=" << object_key
                           << ", error=" << e.what();
            }
            catch (...) {
                NIXL_ERROR << "GCS PUT failed with an unknown exception: object=" << object_key;
            }

            if (success) {
                NIXL_DEBUG << "GCS PUT completed: object=" << object_key << ", bytes=" << data_len
                           << ", duration_ms=" << elapsedMs(start);
            } else {
                NIXL_ERROR << "GCS PUT failed: object=" << object_key
                           << ", duration_ms=" << elapsedMs(start);
            }

            (*callback_ptr)(success);
        });

    if (!submitted) {
        NIXL_ERROR << "GCS PUT could not be submitted: object=" << object_key;
        (*callback_ptr)(false);
    }
}

void
GcsClient::getObjectAsync(std::string_view key,
                          uintptr_t data_ptr,
                          size_t data_len,
                          size_t offset,
                          gcs_transfer_callback_t callback) {
    const std::string object_key(key);
    const std::string bucket = impl_->bucket_;
    auto client = impl_->client_;
    auto callback_ptr = std::make_shared<gcs_transfer_callback_t>(std::move(callback));

    const bool submitted = impl_->submit(
        [client, bucket, object_key, data_ptr, data_len, offset, callback_ptr]() mutable {
            const auto start = GcsClock::now();

            NIXL_DEBUG << "GCS GET started: bucket=" << bucket << ", object=" << object_key
                       << ", bytes=" << data_len << ", offset=" << offset;

            bool success = false;

            try {
                if (data_len == 0) {
                    // Nothing to read: only check that the object exists.
                    auto metadata = client.GetObjectMetadata(bucket, object_key);
                    success = metadata.ok();
                    if (!success) {
                        NIXL_ERROR << "GCS GET (0 bytes) status: bucket=" << bucket
                                   << ", object=" << object_key << ", "
                                   << describe(metadata.status());
                    }
                } else {
                    // ReadRange is [begin, end): the end offset is exclusive.
                    auto stream =
                        client.ReadObject(bucket,
                                          object_key,
                                          google::cloud::storage::ReadRange(
                                              static_cast<std::int64_t>(offset),
                                              static_cast<std::int64_t>(offset + data_len)));

                    stream.read(reinterpret_cast<char *>(data_ptr),
                                static_cast<std::streamsize>(data_len));

                    const auto bytes_read = stream.gcount();
                    stream.Close();

                    const bool status_ok = stream.status().ok();
                    success = (bytes_read == static_cast<std::streamsize>(data_len)) && status_ok;

                    if (!status_ok) {
                        NIXL_ERROR << "GCS GET status: bucket=" << bucket
                                   << ", object=" << object_key << ", "
                                   << describe(stream.status());
                    } else if (!success) {
                        NIXL_ERROR << "GCS GET short read: object=" << object_key
                                   << ", expected=" << data_len << ", got=" << bytes_read
                                   << ", offset=" << offset;
                    }
                }
            }
            catch (const std::exception &e) {
                NIXL_ERROR << "GCS GET exception: bucket=" << bucket << ", object=" << object_key
                           << ", error=" << e.what();
            }
            catch (...) {
                NIXL_ERROR << "GCS GET failed with an unknown exception: object=" << object_key;
            }

            if (success) {
                NIXL_DEBUG << "GCS GET completed: object=" << object_key << ", bytes=" << data_len
                           << ", duration_ms=" << elapsedMs(start);
            } else {
                NIXL_ERROR << "GCS GET failed: object=" << object_key
                           << ", duration_ms=" << elapsedMs(start);
            }

            (*callback_ptr)(success);
        });

    if (!submitted) {
        NIXL_ERROR << "GCS GET could not be submitted: object=" << object_key;
        (*callback_ptr)(false);
    }
}

void
GcsClient::checkObjectExistsAsync(std::string_view key, gcs_check_callback_t callback) {
    const std::string object_key(key);
    const std::string bucket = impl_->bucket_;
    auto client = impl_->client_;
    auto callback_ptr = std::make_shared<gcs_check_callback_t>(std::move(callback));

    const bool submitted = impl_->submit([client, bucket, object_key, callback_ptr]() mutable {
        const auto start = GcsClock::now();

        NIXL_DEBUG << "GCS existence check started: bucket=" << bucket << ", object=" << object_key;

        std::optional<bool> result = std::nullopt;

        try {
            auto metadata = client.GetObjectMetadata(bucket, object_key);

            if (metadata.ok()) {
                result = true;
            } else if (metadata.status().code() == google::cloud::StatusCode::kNotFound) {
                result = false;
            } else {
                NIXL_ERROR << "GCS existence check status: bucket=" << bucket
                           << ", object=" << object_key << ", " << describe(metadata.status());
            }
        }
        catch (const std::exception &e) {
            NIXL_ERROR << "GCS existence check exception: bucket=" << bucket
                       << ", object=" << object_key << ", error=" << e.what();
        }
        catch (...) {
            NIXL_ERROR << "GCS existence check failed with an unknown exception: " << object_key;
        }

        if (result.has_value()) {
            NIXL_DEBUG << "GCS existence check completed: object=" << object_key
                       << ", exists=" << (*result ? "true" : "false")
                       << ", duration_ms=" << elapsedMs(start);
        } else {
            NIXL_ERROR << "GCS existence check failed: object=" << object_key
                       << ", duration_ms=" << elapsedMs(start);
        }

        (*callback_ptr)(result);
    });

    if (!submitted) {
        NIXL_ERROR << "GCS existence check could not be submitted: object=" << object_key;
        (*callback_ptr)(std::nullopt);
    }
}
