/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
 *    All rights reserved.
 *
 *    Licensed under the Apache License, Version 2.0 (the "License");
 *    you may not use this file except in compliance with the License.
 *    You may obtain a copy of the License at
 *
 *        http://www.apache.org/licenses/LICENSE-2.0
 *
 *    Unless required by applicable law or agreed to in writing, software
 *    distributed under the License is distributed on an "AS IS" BASIS,
 *    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *    See the License for the specific language governing permissions and
 *    limitations under the License.
 */

#include <app/clusters/tls-certificate-management-server/CertificateTableImpl.h>
#include <app/clusters/tls-client-management-server/DefaultTLSClientManagementDelegate.h>
#include <app/clusters/tls-client-management-server/TLSClientManagementCluster.h>
#include <app/server-cluster/testing/TestServerClusterContext.h>
#include <credentials/FabricTable.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <cstring>

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::Tls;
using namespace chip::app::Clusters::TlsClientManagement;
using namespace chip::Testing;
using namespace Protocols::InteractionModel;

namespace {

constexpr EndpointId kTestEndpoint = 0;
constexpr FabricIndex kFabricA     = 1;

class SingleEndpointProvider : public EmptyProvider
{
public:
    CHIP_ERROR Endpoints(ReadOnlyBufferBuilder<DataModel::EndpointEntry> & out) override
    {
        return out.AppendElements({ DataModel::EndpointEntry{
            .id                 = kTestEndpoint,
            .parentId           = kInvalidEndpointId,
            .compositionPattern = DataModel::EndpointCompositionPattern::kFullFamily,
        } });
    }
};

class TestDefaultTLSClientManagementDelegate : public ::testing::Test
{
public:
    static void SetUpTestSuite() { ASSERT_SUCCESS(Platform::MemoryInit()); }
    static void TearDownTestSuite() { Platform::MemoryShutdown(); }

    void SetUp() override
    {
        ASSERT_SUCCESS(mCertTable.SetEndpoint(kTestEndpoint));
        mClusterContext.emplace(ServerClusterContext{
            .provider           = mProvider,
            .storage            = mTestContext.StorageDelegate(),
            .attributeStorage   = mTestContext.AttributePersistenceProvider(),
            .interactionContext = mTestContext.ImContext(),
        });
        mCluster.emplace(TLSClientManagementCluster::Context{ .fabricTable = mFabricTable }, kTestEndpoint, mDelegate, mCertTable,
                         kMaxProvisionedTlsEndpoints);
        ASSERT_SUCCESS(mCluster->Startup(*mClusterContext));
    }

    void TearDown() override
    {
        if (mCluster.has_value())
        {
            mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
            mCluster.reset();
        }
        mClusterContext.reset();
    }

protected:
    TestServerClusterContext mTestContext;
    SingleEndpointProvider mProvider;
    std::optional<ServerClusterContext> mClusterContext;
    FabricTable mFabricTable;
    CertificateTableImpl mCertTable;
    DefaultTLSClientManagementDelegate mDelegate{ kTestEndpoint };
    std::optional<TLSClientManagementCluster> mCluster;
};

TEST_F(TestDefaultTLSClientManagementDelegate, ProvisionFindMutateRefCountAndRemove)
{
    const char * kHost = "camera.example.com";
    Commands::ProvisionEndpoint::DecodableType req;
    req.hostname = ByteSpan(reinterpret_cast<const uint8_t *>(kHost), strlen(kHost));
    req.port     = 443;
    req.caid     = 1;
    req.ccdid.SetNull();
    req.endpointID.SetNull();

    uint16_t endpointId = 0;
    EXPECT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, endpointId).IsSuccess());

    bool found = false;
    ASSERT_SUCCESS(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId, [&](auto & ep) -> CHIP_ERROR {
        found = (ep.port == 443 && ep.caid == 1 && ep.referenceCount == 0);
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(found);

    // Dependency checker blocks root cert removal while endpoint references it.
    EXPECT_NE(mDelegate.RootCertCanBeRemoved(kTestEndpoint, kFabricA, 1), CHIP_NO_ERROR);
    EXPECT_SUCCESS(mDelegate.RootCertCanBeRemoved(kTestEndpoint, kFabricA, 2));

    // Reference count increment blocks endpoint removal; decrement restores it; underflow clamps to 0.
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, 2));
    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId), Status::InvalidInState);

    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, -5));
    uint8_t refCount = 99;
    ASSERT_SUCCESS(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId, [&](auto & ep) -> CHIP_ERROR {
        refCount = ep.referenceCount;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(refCount, 0u);

    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId), Status::Success);
    EXPECT_SUCCESS(mDelegate.RootCertCanBeRemoved(kTestEndpoint, kFabricA, 1));
}

TEST_F(TestDefaultTLSClientManagementDelegate, RemoveFabricUsesClusterProviderAndShutdownReinitWorks)
{
    const char * kHost = "stream.example.com";
    Commands::ProvisionEndpoint::DecodableType req;
    req.hostname = ByteSpan(reinterpret_cast<const uint8_t *>(kHost), strlen(kHost));
    req.port     = 8443;
    req.caid     = 3;
    req.ccdid.SetNull();
    req.endpointID.SetNull();

    uint16_t endpointId = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, endpointId).IsSuccess());

    // Shutdown + re-Startup verifies Finish() cleanly releases storage state.
    mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
    ASSERT_SUCCESS(mCluster->Startup(*mClusterContext));

    size_t countBefore = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++countBefore;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(countBefore, 1u);

    // RemoveFabric obtains DataModel::Provider from TLSClientManagementCluster context.
    mDelegate.RemoveFabric(kFabricA);

    size_t countAfter = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++countAfter;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(countAfter, 0u);
}

} // namespace
