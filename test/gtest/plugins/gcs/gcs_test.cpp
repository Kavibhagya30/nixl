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

#include <gtest/gtest.h>
#include <cstdlib>
#include <string>
#include <google/cloud/storage/client.h>

#include "../plugins_common.h"
#include "../transfer_handler.h"
#include "gcs/gcs_backend.h"

namespace gtest::plugins::gcs {
/**
 * @note To run GCS plugin tests, the NIXL_GCS_BUCKET environment variable must name an existing
 * bucket. Credentials come from Application Default Credentials. To run against an emulator, set
 * CLOUD_STORAGE_EMULATOR_ENDPOINT (for example http://localhost:4588) and create the bucket first.
 * The tests write objects named "test-obj-key-<n>" and delete them afterwards.
 */

namespace gcs_sdk = google::cloud::storage;

nixl_b_params_t gcs_params;
const std::string local_agent_name = "Agent1";
const std::string test_key_prefix = "test-obj-key-";
const nixlBackendInitParams gcs_test_params = {.localAgent = local_agent_name,
                                               .type = "GCS",
                                               .customParams = &gcs_params,
                                               .enableProgTh = false,
                                               .pthrDelay = 0,
                                               .syncMode =
                                                   nixl_thread_sync_t::NIXL_THREAD_SYNC_RW};

class setupGcsTestFixture : public setupBackendTestFixture {
protected:
    void
    SetUp() override {
        const char *bucket = std::getenv("NIXL_GCS_BUCKET");
        ASSERT_TRUE(bucket && bucket[0] != '\0')
            << "NIXL_GCS_BUCKET environment variable must be set to run GCS plugin tests";
        bucket_ = bucket;
        gcs_params["bucket"] = bucket_;
        localBackendEngine_ = std::make_shared<nixlGcsEngine>(&GetParam());
        setupBackendTestFixture::SetUp();
    }

    void
    TearDown() override {
        if (bucket_.empty()) {
            return;
        }
        auto client = gcs_sdk::Client();
        for (auto &&object : client.ListObjects(bucket_, gcs_sdk::Prefix(test_key_prefix))) {
            if (object) {
                (void)client.DeleteObject(bucket_, object->name());
            }
        }
    }

private:
    std::string bucket_;
};

TEST_P(setupGcsTestFixture, XferTest) {
    transferHandler<DRAM_SEG, OBJ_SEG> transfer(
        localBackendEngine_, localBackendEngine_, local_agent_name, local_agent_name, false, 1);
    transfer.setLocalMem();
    transfer.testTransfer(NIXL_WRITE);
    transfer.resetLocalMem();
    transfer.testTransfer(NIXL_READ);
    transfer.checkLocalMem();
}

TEST_P(setupGcsTestFixture, XferMultiBufsTest) {
    transferHandler<DRAM_SEG, OBJ_SEG> transfer(
        localBackendEngine_, localBackendEngine_, local_agent_name, local_agent_name, false, 3);
    transfer.setLocalMem();
    transfer.testTransfer(NIXL_WRITE);
    transfer.resetLocalMem();
    transfer.testTransfer(NIXL_READ);
    transfer.checkLocalMem();
}

TEST_P(setupGcsTestFixture, XferLargeBufferTest) {       // one 1 MiB object
    transferHandler<DRAM_SEG, OBJ_SEG> transfer(localBackendEngine_, localBackendEngine_,
        local_agent_name, local_agent_name, false, 1, 1024 * 1024);
    transfer.setLocalMem();
    transfer.testTransfer(NIXL_WRITE);
    transfer.resetLocalMem();
    transfer.testTransfer(NIXL_READ);
    transfer.checkLocalMem();
}
TEST_P(setupGcsTestFixture, XferMultiLargeBufsTest) {    // four 256 KiB objects
    transferHandler<DRAM_SEG, OBJ_SEG> transfer(localBackendEngine_, localBackendEngine_,
        local_agent_name, local_agent_name, false, 4, 256 * 1024);
    transfer.setLocalMem();
    transfer.testTransfer(NIXL_WRITE);
    transfer.resetLocalMem();
    transfer.testTransfer(NIXL_READ);
    transfer.checkLocalMem();
}

TEST_P(setupGcsTestFixture, queryMemTest) {
    transferHandler<DRAM_SEG, OBJ_SEG> transfer(
        localBackendEngine_, localBackendEngine_, local_agent_name, local_agent_name, false, 3);
    transfer.setLocalMem();
    transfer.testTransfer(NIXL_WRITE);

    nixl_reg_dlist_t descs(OBJ_SEG);
    descs.addDesc(nixlBlobDesc(nixlBasicDesc(), "test-obj-key-0"));
    descs.addDesc(nixlBlobDesc(nixlBasicDesc(), "test-obj-key-1"));
    descs.addDesc(nixlBlobDesc(nixlBasicDesc(), "test-obj-key-nonexistent"));
    std::vector<nixl_query_resp_t> resp;
    localBackendEngine_->queryMem(descs, resp);

    EXPECT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0].has_value(), true);
    EXPECT_EQ(resp[1].has_value(), true);
    EXPECT_EQ(resp[2].has_value(), false);
}

INSTANTIATE_TEST_SUITE_P(GcsTests, setupGcsTestFixture, testing::Values(gcs_test_params));

} // namespace gtest::plugins::gcs
