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

#include "gcs_backend.h"
#include "mock_gcs_client.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace gtest::gcs {

class GcsTestFixture : public testing::Test {
protected:
    nixlBackendInitParams initParams_{};
    nixl_b_params_t customParams_{};
    std::shared_ptr<MockGcsClient> mockClient_;
    std::unique_ptr<nixlGcsEngineImpl> engine_;

    void
    SetUp() override {
        initParams_.localAgent = "gcs-unit-test-agent";
        initParams_.type = "GCS";
        initParams_.customParams = &customParams_;
        initParams_.enableProgTh = false;
        initParams_.pthrDelay = 0;
        initParams_.syncMode = nixl_thread_sync_t::NIXL_THREAD_SYNC_RW;

        mockClient_ = std::make_shared<MockGcsClient>();
        engine_ = std::make_unique<nixlGcsEngineImpl>(&initParams_, mockClient_);
    }

    void
    TearDown() override {
        engine_.reset();
        mockClient_.reset();
    }
};

TEST_F(GcsTestFixture, GetSupportedMems) {
    const auto supported = engine_->getSupportedMems();

    EXPECT_EQ(supported.size(), 2);
    EXPECT_NE(std::find(supported.begin(), supported.end(), DRAM_SEG), supported.end());
    EXPECT_NE(std::find(supported.begin(), supported.end(), OBJ_SEG), supported.end());
}

TEST_F(GcsTestFixture, RegisterAndDeregisterObjectMemory) {
    nixlBlobDesc desc{};
    desc.devId = 42;
    desc.metaInfo = "unit-test-object";

    nixlBackendMD *metadata = nullptr;

    ASSERT_EQ(engine_->registerMem(desc, OBJ_SEG, metadata), NIXL_SUCCESS);
    ASSERT_NE(metadata, nullptr);

    EXPECT_EQ(engine_->deregisterMem(metadata), NIXL_SUCCESS);
}

TEST_F(GcsTestFixture, RegisterDramMemory) {
    nixlBlobDesc desc{};
    desc.devId = 1;

    nixlBackendMD *metadata = nullptr;

    EXPECT_EQ(engine_->registerMem(desc, DRAM_SEG, metadata), NIXL_SUCCESS);
    EXPECT_EQ(metadata, nullptr);
}

TEST_F(GcsTestFixture, WriteTransferCallsMockClient) {
    std::vector<char> buffer(128, 'W');

    nixlBlobDesc localDesc{};
    localDesc.addr = reinterpret_cast<uintptr_t>(buffer.data());
    localDesc.len = buffer.size();
    localDesc.devId = 1;

    nixlBlobDesc remoteDesc{};
    remoteDesc.devId = 2;
    remoteDesc.metaInfo = "write-test-object";

    nixlBackendMD *localMetadata = nullptr;
    nixlBackendMD *remoteMetadata = nullptr;

    ASSERT_EQ(engine_->registerMem(localDesc, DRAM_SEG, localMetadata), NIXL_SUCCESS);
    ASSERT_EQ(engine_->registerMem(remoteDesc, OBJ_SEG, remoteMetadata), NIXL_SUCCESS);

    nixl_meta_dlist_t localDescs(DRAM_SEG);
    nixl_meta_dlist_t remoteDescs(OBJ_SEG);

    localDescs.addDesc(nixlMetaDesc(localDesc.addr, localDesc.len, localDesc.devId, localMetadata));

    remoteDescs.addDesc(nixlMetaDesc(16, buffer.size(), remoteDesc.devId, remoteMetadata));
    nixlBackendReqH *handle = nullptr;
    ASSERT_EQ(engine_->prepXfer(NIXL_WRITE,
                                localDescs,
                                remoteDescs,
                                initParams_.localAgent,
                                initParams_.localAgent,
                                handle,
                                nullptr),
              NIXL_SUCCESS);

    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(engine_->postXfer(
                  NIXL_WRITE, localDescs, remoteDescs, initParams_.localAgent, handle, nullptr),
              NIXL_IN_PROG);

    ASSERT_EQ(mockClient_->put_requests.size(), 1);
    EXPECT_EQ(mockClient_->put_requests[0].key, "write-test-object");
    EXPECT_EQ(mockClient_->put_requests[0].data_ptr, reinterpret_cast<uintptr_t>(buffer.data()));
    EXPECT_EQ(mockClient_->put_requests[0].data_len, buffer.size());
    EXPECT_EQ(mockClient_->put_requests[0].offset, 16);

    EXPECT_EQ(engine_->checkXfer(handle), NIXL_SUCCESS);

    EXPECT_EQ(engine_->releaseReqH(handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(localMetadata), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(remoteMetadata), NIXL_SUCCESS);
}

TEST_F(GcsTestFixture, ReadTransferCallsMockClient) {
    std::vector<char> buffer(128, 'X');
    mockClient_->get_fill_value = 0xAB;

    nixlBlobDesc localDesc{};
    localDesc.addr = reinterpret_cast<uintptr_t>(buffer.data());
    localDesc.len = buffer.size();
    localDesc.devId = 1;

    nixlBlobDesc remoteDesc{};
    remoteDesc.devId = 2;
    remoteDesc.metaInfo = "read-test-object";

    nixlBackendMD *localMetadata = nullptr;
    nixlBackendMD *remoteMetadata = nullptr;

    ASSERT_EQ(engine_->registerMem(localDesc, DRAM_SEG, localMetadata), NIXL_SUCCESS);
    ASSERT_EQ(engine_->registerMem(remoteDesc, OBJ_SEG, remoteMetadata), NIXL_SUCCESS);

    nixl_meta_dlist_t localDescs(DRAM_SEG);
    nixl_meta_dlist_t remoteDescs(OBJ_SEG);

    localDescs.addDesc(nixlMetaDesc(localDesc.addr, localDesc.len, localDesc.devId, localMetadata));

    remoteDescs.addDesc(nixlMetaDesc(32, buffer.size(), remoteDesc.devId, remoteMetadata));
    nixlBackendReqH *handle = nullptr;
    ASSERT_EQ(engine_->prepXfer(NIXL_WRITE,
                                localDescs,
                                remoteDescs,
                                initParams_.localAgent,
                                initParams_.localAgent,
                                handle,
                                nullptr),
              NIXL_SUCCESS);

    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(engine_->postXfer(
                  NIXL_READ, localDescs, remoteDescs, initParams_.localAgent, handle, nullptr),
              NIXL_IN_PROG);

    ASSERT_EQ(mockClient_->get_requests.size(), 1);
    EXPECT_EQ(mockClient_->get_requests[0].key, "read-test-object");
    EXPECT_EQ(mockClient_->get_requests[0].offset, 32);

    EXPECT_EQ(engine_->checkXfer(handle), NIXL_SUCCESS);

    EXPECT_TRUE(std::all_of(buffer.begin(), buffer.end(), [](char value) {
        return static_cast<unsigned char>(value) == 0xAB;
    }));

    EXPECT_EQ(engine_->releaseReqH(handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(localMetadata), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(remoteMetadata), NIXL_SUCCESS);
}

TEST_F(GcsTestFixture, WriteFailureIsReported) {
    mockClient_->put_success = false;

    std::vector<char> buffer(64, 'W');

    nixlBlobDesc localDesc{};
    localDesc.addr = reinterpret_cast<uintptr_t>(buffer.data());
    localDesc.len = buffer.size();
    localDesc.devId = 1;

    nixlBlobDesc remoteDesc{};
    remoteDesc.devId = 2;
    remoteDesc.metaInfo = "failed-write-object";

    nixlBackendMD *localMetadata = nullptr;
    nixlBackendMD *remoteMetadata = nullptr;

    ASSERT_EQ(engine_->registerMem(localDesc, DRAM_SEG, localMetadata), NIXL_SUCCESS);
    ASSERT_EQ(engine_->registerMem(remoteDesc, OBJ_SEG, remoteMetadata), NIXL_SUCCESS);

    nixl_meta_dlist_t localDescs(DRAM_SEG);
    nixl_meta_dlist_t remoteDescs(OBJ_SEG);
    localDescs.addDesc(nixlMetaDesc(localDesc.addr, localDesc.len, localDesc.devId, localMetadata));

    remoteDescs.addDesc(nixlMetaDesc(0, buffer.size(), remoteDesc.devId, remoteMetadata));
    nixlBackendReqH *handle = nullptr;
    ASSERT_EQ(engine_->prepXfer(NIXL_WRITE,
                                localDescs,
                                remoteDescs,
                                initParams_.localAgent,
                                initParams_.localAgent,
                                handle,
                                nullptr),
              NIXL_SUCCESS);

    EXPECT_EQ(engine_->postXfer(
                  NIXL_WRITE, localDescs, remoteDescs, initParams_.localAgent, handle, nullptr),
              NIXL_IN_PROG);

    EXPECT_EQ(engine_->checkXfer(handle), NIXL_ERR_BACKEND);

    EXPECT_EQ(engine_->releaseReqH(handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(localMetadata), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(remoteMetadata), NIXL_SUCCESS);
}

TEST_F(GcsTestFixture, MissingRemoteMappingIsRejectedBeforeSubmission) {
    std::vector<char> buffer(64, 'W');

    nixlBlobDesc localDesc{};
    localDesc.addr = reinterpret_cast<uintptr_t>(buffer.data());
    localDesc.len = buffer.size();
    localDesc.devId = 1;

    nixlBackendMD *localMetadata = nullptr;

    ASSERT_EQ(engine_->registerMem(localDesc, DRAM_SEG, localMetadata), NIXL_SUCCESS);

    nixl_meta_dlist_t localDescs(DRAM_SEG);
    nixl_meta_dlist_t remoteDescs(OBJ_SEG);

    // Always pass the metadata pointer explicitly: the inherited 3-argument
    // constructor leaves nixlMetaDesc::metadataP uninitialized.
    localDescs.addDesc(nixlMetaDesc(localDesc.addr, localDesc.len, localDesc.devId, nullptr));

    // devId 999 has deliberately not been registered as OBJ_SEG.
    remoteDescs.addDesc(nixlMetaDesc(0, buffer.size(), 999, nullptr));

    nixlBackendReqH *handle = nullptr;
    ASSERT_EQ(engine_->prepXfer(NIXL_WRITE,
                                localDescs,
                                remoteDescs,
                                initParams_.localAgent,
                                initParams_.localAgent,
                                handle,
                                nullptr),
              NIXL_SUCCESS);

    EXPECT_EQ(engine_->postXfer(
                  NIXL_WRITE, localDescs, remoteDescs, initParams_.localAgent, handle, nullptr),
              NIXL_ERR_INVALID_PARAM);

    EXPECT_TRUE(mockClient_->put_requests.empty());

    EXPECT_EQ(engine_->releaseReqH(handle), NIXL_SUCCESS);
    EXPECT_EQ(engine_->deregisterMem(localMetadata), NIXL_SUCCESS);
}

TEST_F(GcsTestFixture, NullRequestHandlesAreRejected) {
    EXPECT_EQ(engine_->checkXfer(nullptr), NIXL_ERR_INVALID_PARAM);
    EXPECT_EQ(engine_->releaseReqH(nullptr), NIXL_ERR_INVALID_PARAM);

    nixl_meta_dlist_t localDescs(DRAM_SEG);
    nixl_meta_dlist_t remoteDescs(OBJ_SEG);
    nixlBackendReqH *handle = nullptr;

    EXPECT_EQ(engine_->postXfer(
                  NIXL_WRITE, localDescs, remoteDescs, initParams_.localAgent, handle, nullptr),
              NIXL_ERR_INVALID_PARAM);
}

} // namespace gtest::gcs
