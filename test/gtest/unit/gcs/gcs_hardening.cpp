/*
 * SPDX-License-Identifier: Apache-2.0
 */

// Additional unit tests for the GCS backend: registration rules, asynchronous completion,
// multi-descriptor transfers, failure handling, validation and queryMem.
// These tests use MockGcsClient, so they need no network and no credentials.

#include "gcs_backend.h"
#include "mock_gcs_client.h"

#include <gtest/gtest.h>
#include <chrono>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace gtest::gcs {

class GcsHardeningTest : public testing::Test {
protected:
    nixlBackendInitParams initParams_{};
    nixl_b_params_t customParams_{};
    std::shared_ptr<MockGcsClient> mock_;
    std::unique_ptr<nixlGcsEngineImpl> engine_;

    void
    SetUp() override {
        initParams_.localAgent = "gcs-hardening-agent";
        initParams_.type = "GCS";
        initParams_.customParams = &customParams_;
        initParams_.enableProgTh = false;
        initParams_.pthrDelay = 0;
        initParams_.syncMode = nixl_thread_sync_t::NIXL_THREAD_SYNC_RW;

        mock_ = std::make_shared<MockGcsClient>();
        engine_ = std::make_unique<nixlGcsEngineImpl>(&initParams_, mock_);
    }

    void
    TearDown() override {
        engine_.reset();
        mock_.reset();
    }

    nixl_status_t
    registerObject(uint64_t dev_id, const std::string &key, nixlBackendMD *&md) {
        nixlBlobDesc desc{};
        desc.devId = dev_id;
        desc.metaInfo = key;
        md = nullptr;
        return engine_->registerMem(desc, OBJ_SEG, md);
    }

    // One transfer = parallel lists of local DRAM descriptors and remote OBJ descriptors.
    struct Transfer {
        nixl_meta_dlist_t local;
        nixl_meta_dlist_t remote;
        nixlBackendReqH *handle = nullptr;

        Transfer() : local(DRAM_SEG), remote(OBJ_SEG) {}
    };

    // Always pass the metadata pointer explicitly: the inherited 3-argument nixlMetaDesc
    // constructor leaves metadataP uninitialized.
    static void
    addPair(Transfer &t,
            std::vector<char> &buffer,
            uint64_t obj_dev_id,
            nixlBackendMD *obj_md,
            size_t offset = 0) {
        t.local.addDesc(
            nixlMetaDesc(reinterpret_cast<uintptr_t>(buffer.data()), buffer.size(), 0, nullptr));
        t.remote.addDesc(nixlMetaDesc(offset, buffer.size(), obj_dev_id, obj_md));
    }

    nixl_status_t
    prep(nixl_xfer_op_t op, Transfer &t) {
        return engine_->prepXfer(op,
                                 t.local,
                                 t.remote,
                                 initParams_.localAgent,
                                 initParams_.localAgent,
                                 t.handle,
                                 nullptr);
    }

    nixl_status_t
    post(nixl_xfer_op_t op, Transfer &t) {
        return engine_->postXfer(op, t.local, t.remote, initParams_.localAgent, t.handle, nullptr);
    }
};

// ---------------------------------------------------------------------------
// Registration rules
// ---------------------------------------------------------------------------

TEST_F(GcsHardeningTest, DuplicateDevIdWithDifferentKeyIsRejected) {
    nixlBackendMD *first = nullptr;
    nixlBackendMD *second = nullptr;

    ASSERT_EQ(registerObject(7, "key-a", first), NIXL_SUCCESS);
    ASSERT_NE(first, nullptr);

    EXPECT_EQ(registerObject(7, "key-b", second), NIXL_ERR_INVALID_PARAM);
    EXPECT_EQ(second, nullptr);

    EXPECT_EQ(engine_->deregisterMem(first), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, DuplicateDevIdWithSameKeyIsAllowedAndReferenceCounted) {
    nixlBackendMD *a = nullptr;
    nixlBackendMD *b = nullptr;
    nixlBackendMD *other = nullptr;

    ASSERT_EQ(registerObject(9, "same-key", a), NIXL_SUCCESS);
    ASSERT_EQ(registerObject(9, "same-key", b), NIXL_SUCCESS);

    // One registration is gone, one is left: the devId is still taken.
    ASSERT_EQ(engine_->deregisterMem(a), NIXL_SUCCESS);
    EXPECT_EQ(registerObject(9, "different-key", other), NIXL_ERR_INVALID_PARAM);

    // Last registration gone: the devId is free again.
    ASSERT_EQ(engine_->deregisterMem(b), NIXL_SUCCESS);
    ASSERT_EQ(registerObject(9, "different-key", other), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(other), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, DevIdCanBeReusedAfterDeregister) {
    nixlBackendMD *a = nullptr;
    nixlBackendMD *b = nullptr;

    ASSERT_EQ(registerObject(11, "first", a), NIXL_SUCCESS);
    ASSERT_EQ(engine_->deregisterMem(a), NIXL_SUCCESS);

    ASSERT_EQ(registerObject(11, "second", b), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(b), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, DistinctDevIdsWithDistinctKeysAreAllowed) {
    std::vector<nixlBackendMD *> mds;
    for (uint64_t i = 0; i < 8; ++i) {
        nixlBackendMD *md = nullptr;
        ASSERT_EQ(registerObject(100 + i, "object-" + std::to_string(i), md), NIXL_SUCCESS);
        mds.push_back(md);
    }
    for (auto *md : mds) {
        EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
    }
}

TEST_F(GcsHardeningTest, UnsupportedMemoryTypesAreRejected) {
    nixlBlobDesc desc{};
    desc.devId = 1;
    nixlBackendMD *md = nullptr;

    EXPECT_EQ(engine_->registerMem(desc, VRAM_SEG, md), NIXL_ERR_NOT_SUPPORTED);
    EXPECT_EQ(engine_->registerMem(desc, FILE_SEG, md), NIXL_ERR_NOT_SUPPORTED);
    EXPECT_EQ(md, nullptr);
}

TEST_F(GcsHardeningTest, ObjectWithoutKeyUsesDevIdAsKey) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(42, "", md), NIXL_SUCCESS);

    std::vector<char> buffer(16, 'k');
    Transfer t;
    addPair(t, buffer, 42, md);

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    ASSERT_EQ(mock_->put_requests.size(), 1u);
    EXPECT_EQ(mock_->put_requests[0].key, "42");

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, ConcurrentRegisterAndDeregisterIsSafe) {
    constexpr int kThreads = 4;
    constexpr int kIterations = 200;
    std::atomic<int> failures{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([this, t, &failures]() {
            for (int i = 0; i < kIterations; ++i) {
                // Each thread owns its own devIds, so every registration must succeed.
                const uint64_t dev_id = static_cast<uint64_t>(t) * 1000 + (i % 10);
                const std::string key = "thread-" + std::to_string(t) + "-" + std::to_string(i % 10);

                nixlBlobDesc desc{};
                desc.devId = dev_id;
                desc.metaInfo = key;
                nixlBackendMD *md = nullptr;

                if (engine_->registerMem(desc, OBJ_SEG, md) != NIXL_SUCCESS) {
                    ++failures;
                    continue;
                }
                if (engine_->deregisterMem(md) != NIXL_SUCCESS) ++failures;
            }
        });
    }
    for (auto &th : threads) th.join();

    EXPECT_EQ(failures.load(), 0);
}

// ---------------------------------------------------------------------------
// Asynchronous completion
// ---------------------------------------------------------------------------

TEST_F(GcsHardeningTest, WriteStaysInProgressUntilCallbackRuns) {
    mock_->defer_callbacks = true;

    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(1, "async-write", md), NIXL_SUCCESS);

    std::vector<char> buffer(64, 'w');
    Transfer t;
    addPair(t, buffer, 1, md);

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    EXPECT_EQ(mock_->pendingCount(), 1u);
    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_IN_PROG);

    mock_->runPending();

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, ReadStaysInProgressUntilCallbackRuns) {
    mock_->defer_callbacks = true;
    mock_->get_fill_value = 0x5A;

    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(1, "async-read", md), NIXL_SUCCESS);

    std::vector<char> buffer(32, 0);
    Transfer t;
    addPair(t, buffer, 1, md);

    ASSERT_EQ(prep(NIXL_READ, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_READ, t), NIXL_IN_PROG);

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_IN_PROG);
    EXPECT_EQ(buffer[0], 0) << "buffer must not change before the read completes";

    mock_->runPending();

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    for (char c : buffer) EXPECT_EQ(static_cast<uint8_t>(c), 0x5A);

    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, ReleaseWaitsForInFlightOperations) {
    mock_->defer_callbacks = true;
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(1, "release-in-flight", md), NIXL_SUCCESS);
    std::vector<char> buffer(64, 'r');
    Transfer t;
    addPair(t, buffer, 1, md);
    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    std::atomic<bool> callbacks_started{false};
    std::thread late_callbacks([this, &callbacks_started]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        callbacks_started.store(true);
        mock_->runPending();
    });
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);   // must block until the op ended
    EXPECT_TRUE(callbacks_started.load());
    late_callbacks.join();
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, FailedTransferKeepsReportingFailure) {
    mock_->put_success = false;
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(2, "sticky-failure", md), NIXL_SUCCESS);
    std::vector<char> buffer(32, 's');
    Transfer t;
    addPair(t, buffer, 2, md);
    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);
    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_ERR_BACKEND);
    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_ERR_BACKEND);
    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_ERR_BACKEND);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, WriteWithNonZeroOffsetIsRejectedSynchronously) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(5, "write-offset", md), NIXL_SUCCESS);
    std::vector<char> buffer(16, 'o');
    Transfer t;
    addPair(t, buffer, 5, md, 8);
    EXPECT_EQ(prep(NIXL_WRITE, t), NIXL_ERR_NOT_SUPPORTED);
    EXPECT_TRUE(mock_->put_requests.empty());
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, QueryMemUsesDevIdWhenMetaInfoIsEmpty) {
    mock_->key_exists["42"] = true;
    nixl_reg_dlist_t descs(OBJ_SEG);
    descs.addDesc(nixlBlobDesc(0, 0, 42, ""));
    std::vector<nixl_query_resp_t> resp;
    ASSERT_EQ(engine_->queryMem(descs, resp), NIXL_SUCCESS);
    ASSERT_EQ(mock_->existence_checks.size(), 1u);
    EXPECT_EQ(mock_->existence_checks[0], "42");
    ASSERT_EQ(resp.size(), 1u);
    EXPECT_TRUE(resp[0].has_value());
}

// ---------------------------------------------------------------------------
// Multi-descriptor transfers
// ---------------------------------------------------------------------------

TEST_F(GcsHardeningTest, MultiDescriptorWriteUsesEachObjectKey) {
    std::vector<nixlBackendMD *> mds(3, nullptr);
    std::vector<std::vector<char>> buffers = {
        std::vector<char>(10, 'a'), std::vector<char>(20, 'b'), std::vector<char>(30, 'c')};

    Transfer t;
    for (size_t i = 0; i < 3; ++i) {
        ASSERT_EQ(registerObject(200 + i, "multi-" + std::to_string(i), mds[i]), NIXL_SUCCESS);
        addPair(t, buffers[i], 200 + i, mds[i]);
    }

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    ASSERT_EQ(mock_->put_requests.size(), 3u);
    for (size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(mock_->put_requests[i].key, "multi-" + std::to_string(i));
        EXPECT_EQ(mock_->put_requests[i].data_len, buffers[i].size());
        EXPECT_EQ(mock_->put_requests[i].offset, 0u);
    }

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    for (auto *md : mds) EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, MultiDescriptorWriteReportsOneFailure) {
    mock_->key_put_success["multi-fail-1"] = false;

    std::vector<nixlBackendMD *> mds(3, nullptr);
    std::vector<std::vector<char>> buffers(3, std::vector<char>(16, 'x'));

    Transfer t;
    for (size_t i = 0; i < 3; ++i) {
        ASSERT_EQ(registerObject(300 + i, "multi-fail-" + std::to_string(i), mds[i]), NIXL_SUCCESS);
        addPair(t, buffers[i], 300 + i, mds[i]);
    }

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_ERR_BACKEND);

    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    for (auto *md : mds) EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, NothingIsSubmittedIfAnyDescriptorHasNoMetadata) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(400, "valid-object", md), NIXL_SUCCESS);

    std::vector<char> first(8, '1');
    std::vector<char> second(8, '2');

    Transfer t;
    addPair(t, first, 400, md);
    addPair(t, second, 401, nullptr); // second descriptor has no backend metadata

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    EXPECT_EQ(post(NIXL_WRITE, t), NIXL_ERR_INVALID_PARAM);

    // The valid first descriptor must NOT have been started.
    EXPECT_TRUE(mock_->put_requests.empty());

    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, ReadFromOffsetPassesOffsetToClient) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(500, "offset-object", md), NIXL_SUCCESS);

    std::vector<char> buffer(128, 0);
    Transfer t;
    addPair(t, buffer, 500, md, /*offset=*/4096);

    ASSERT_EQ(prep(NIXL_READ, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_READ, t), NIXL_IN_PROG);

    ASSERT_EQ(mock_->get_requests.size(), 1u);
    EXPECT_EQ(mock_->get_requests[0].offset, 4096u);
    EXPECT_EQ(mock_->get_requests[0].data_len, 128u);

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

TEST_F(GcsHardeningTest, ZeroLengthWriteIsForwardedToClient) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(600, "empty-object", md), NIXL_SUCCESS);

    std::vector<char> empty;
    Transfer t;
    addPair(t, empty, 600, md);

    ASSERT_EQ(prep(NIXL_WRITE, t), NIXL_SUCCESS);
    ASSERT_EQ(post(NIXL_WRITE, t), NIXL_IN_PROG);

    ASSERT_EQ(mock_->put_requests.size(), 1u);
    EXPECT_EQ(mock_->put_requests[0].data_len, 0u);

    EXPECT_EQ(engine_->checkXfer(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->releaseReqH(t.handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

// ---------------------------------------------------------------------------
// prepXfer validation
// ---------------------------------------------------------------------------

TEST_F(GcsHardeningTest, PrepXferRejectsInvalidParameters) {
    nixlBackendMD *md = nullptr;
    ASSERT_EQ(registerObject(700, "prep-object", md), NIXL_SUCCESS);

    std::vector<char> buffer(8, 'p');
    nixlBackendReqH *handle = nullptr;

    // Local memory must be DRAM.
    {
        nixl_meta_dlist_t local(VRAM_SEG);
        nixl_meta_dlist_t remote(OBJ_SEG);
        local.addDesc(nixlMetaDesc(reinterpret_cast<uintptr_t>(buffer.data()), buffer.size(), 0, nullptr));
        remote.addDesc(nixlMetaDesc(0, buffer.size(), 700, md));
        EXPECT_EQ(engine_->prepXfer(NIXL_WRITE, local, remote, initParams_.localAgent,
                                    initParams_.localAgent, handle, nullptr),
                  NIXL_ERR_INVALID_PARAM);
    }

    // Remote memory must be OBJ.
    {
        nixl_meta_dlist_t local(DRAM_SEG);
        nixl_meta_dlist_t remote(DRAM_SEG);
        local.addDesc(nixlMetaDesc(reinterpret_cast<uintptr_t>(buffer.data()), buffer.size(), 0, nullptr));
        remote.addDesc(nixlMetaDesc(0, buffer.size(), 700, md));
        EXPECT_EQ(engine_->prepXfer(NIXL_WRITE, local, remote, initParams_.localAgent,
                                    initParams_.localAgent, handle, nullptr),
                  NIXL_ERR_INVALID_PARAM);
    }

    // Descriptor counts must match.
    {
        Transfer t;
        addPair(t, buffer, 700, md);
        t.local.addDesc(
            nixlMetaDesc(reinterpret_cast<uintptr_t>(buffer.data()), buffer.size(), 0, nullptr));
        EXPECT_EQ(prep(NIXL_WRITE, t), NIXL_ERR_INVALID_PARAM);
    }

    EXPECT_EQ(handle, nullptr);
    EXPECT_EQ(engine_->deregisterMem(md), NIXL_SUCCESS);
}

// ---------------------------------------------------------------------------
// queryMem
// ---------------------------------------------------------------------------

TEST_F(GcsHardeningTest, QueryMemReportsExistingAndMissingObjects) {
    mock_->key_exists["present"] = true;
    mock_->key_exists["absent"] = false;

    nixl_reg_dlist_t descs(OBJ_SEG);
    descs.addDesc(nixlBlobDesc(0, 0, 1, "present"));
    descs.addDesc(nixlBlobDesc(0, 0, 2, "absent"));

    std::vector<nixl_query_resp_t> resp;
    ASSERT_EQ(engine_->queryMem(descs, resp), NIXL_SUCCESS);

    ASSERT_EQ(resp.size(), 2u);
    EXPECT_TRUE(resp[0].has_value());
    EXPECT_FALSE(resp[1].has_value());
}

TEST_F(GcsHardeningTest, QueryMemReportsBackendErrorButKeepsOtherResults) {
    mock_->key_exists["present"] = true;
    mock_->key_exists["broken"] = std::nullopt; // request error

    nixl_reg_dlist_t descs(OBJ_SEG);
    descs.addDesc(nixlBlobDesc(0, 0, 1, "present"));
    descs.addDesc(nixlBlobDesc(0, 0, 2, "broken"));

    std::vector<nixl_query_resp_t> resp;
    EXPECT_EQ(engine_->queryMem(descs, resp), NIXL_ERR_BACKEND);

    ASSERT_EQ(resp.size(), 2u);
    EXPECT_TRUE(resp[0].has_value());
    EXPECT_FALSE(resp[1].has_value());
}

TEST_F(GcsHardeningTest, QueryMemWithEmptyListSucceeds) {
    nixl_reg_dlist_t descs(OBJ_SEG);
    std::vector<nixl_query_resp_t> resp;

    EXPECT_EQ(engine_->queryMem(descs, resp), NIXL_SUCCESS);
    EXPECT_TRUE(resp.empty());
    EXPECT_TRUE(mock_->existence_checks.empty());
}

// ---------------------------------------------------------------------------
// Construction parameters (these never create a real GCS client)
// ---------------------------------------------------------------------------

TEST(GcsEngineParams, MissingOrEmptyBucketFailsConstruction) {
    nixlBackendInitParams params{};
    nixl_b_params_t custom;

    params.customParams = nullptr;
    EXPECT_THROW(nixlGcsEngineImpl{&params}, std::runtime_error);

    params.customParams = &custom;
    EXPECT_THROW(nixlGcsEngineImpl{&params}, std::runtime_error);

    custom["bucket"] = "";
    EXPECT_THROW(nixlGcsEngineImpl{&params}, std::runtime_error);
}

TEST(GcsEngineParams, ZeroThreadsOrQueueFailsConstruction) {
    nixlBackendInitParams params{};
    nixl_b_params_t custom;
    params.customParams = &custom;

    custom["bucket"] = "some-bucket";
    custom["num_threads"] = "0";
    EXPECT_THROW(nixlGcsEngineImpl{&params}, std::runtime_error);

    custom["num_threads"] = "2";
    custom["max_pending"] = "0";
    EXPECT_THROW(nixlGcsEngineImpl{&params}, std::runtime_error);
}

} // namespace gtest::gcs
