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
#include <lib/support/DefaultStorageKeyAllocator.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <cstring>
#include <string>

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
        mProvider.RegisterAttributeChangeListener(mTestContext.ChangeListener());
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
    bool fieldsIntact = false;
    ASSERT_SUCCESS(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId, [&](auto & ep) -> CHIP_ERROR {
        refCount     = ep.referenceCount;
        fieldsIntact = (ep.hostname.data_equal(req.hostname) && ep.port == 443u && ep.caid == 1u);
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(refCount, 0u);
    EXPECT_TRUE(fieldsIntact);

    // Reference count overflow above 255 returns CHIP_ERROR_INVALID_ARGUMENT.
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, 127));
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, 127));
    EXPECT_EQ(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, 2), CHIP_ERROR_INVALID_ARGUMENT);
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, -127));
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, endpointId, -127));

    // Sentinel endpoint ID 0xFFFF is rejected by find/remove/mutate.
    EXPECT_EQ(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, kUndefinedTlsEndpointId,
                                                    [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, kUndefinedTlsEndpointId), Status::ConstraintError);
    EXPECT_EQ(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, kUndefinedTlsEndpointId, 1),
              CHIP_ERROR_INVALID_ARGUMENT);

    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, endpointId), Status::Success);
    EXPECT_SUCCESS(mDelegate.RootCertCanBeRemoved(kTestEndpoint, kFabricA, 1));
}

TEST_F(TestDefaultTLSClientManagementDelegate, RemoveFabricUsesClusterProviderAndShutdownReinitWorks)
{
    constexpr FabricIndex kFabricB = 2;
    const char * kHost             = "stream.example.com";
    Commands::ProvisionEndpoint::DecodableType req;
    req.hostname = ByteSpan(reinterpret_cast<const uint8_t *>(kHost), strlen(kHost));
    req.port     = 8443;
    req.caid     = 3;
    req.ccdid.SetNull();
    req.endpointID.SetNull();

    uint16_t endpointIdA = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, endpointIdA).IsSuccess());
    uint16_t endpointIdB = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricB, req, endpointIdB).IsSuccess());

    // Shutdown + re-Startup verifies Finish() cleanly releases storage state.
    mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
    ASSERT_SUCCESS(mCluster->Startup(*mClusterContext));

    size_t countBefore = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++countBefore;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(countBefore, 1u);

    // RemoveFabric removes fabric A endpoints while preserving fabric B endpoints.
    mDelegate.RemoveFabric(kFabricA);

    size_t countAfterA = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++countAfterA;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(countAfterA, 0u);

    size_t countAfterB = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricB, [&](auto &) -> CHIP_ERROR {
        ++countAfterB;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(countAfterB, 1u);
    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricB, endpointIdB), Status::Success);
}

TEST_F(TestDefaultTLSClientManagementDelegate, ProvisionRollsBackOnGlobalDataSaveFailure)
{
    class RejectGlobalSaveStorage : public PersistentStorageDelegate
    {
    public:
        RejectGlobalSaveStorage(PersistentStorageDelegate & inner, std::string blockedKey) :
            mInner(inner), mBlockedKey(std::move(blockedKey))
        {}

        CHIP_ERROR SyncGetKeyValue(const char * key, void * buffer, uint16_t & size) override
        {
            return mInner.SyncGetKeyValue(key, buffer, size);
        }
        CHIP_ERROR SyncSetKeyValue(const char * key, const void * value, uint16_t size) override
        {
            if (mBlockedKey == key)
            {
                return CHIP_ERROR_PERSISTED_STORAGE_FAILED;
            }
            return mInner.SyncSetKeyValue(key, value, size);
        }
        CHIP_ERROR SyncDeleteKeyValue(const char * key) override { return mInner.SyncDeleteKeyValue(key); }

    private:
        PersistentStorageDelegate & mInner;
        std::string mBlockedKey;
    };

    mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
    TestPersistentStorageDelegate backingStorage;
    auto globalKey = DefaultStorageKeyAllocator::TlsClientEndpointGlobalDataKey(kTestEndpoint);
    RejectGlobalSaveStorage rejectingStorage(backingStorage, globalKey.KeyName());

    ServerClusterContext ctx{
        .provider           = mProvider,
        .storage            = rejectingStorage,
        .attributeStorage   = mTestContext.AttributePersistenceProvider(),
        .interactionContext = mTestContext.ImContext(),
    };
    ASSERT_SUCCESS(mCluster->Startup(ctx));

    const char * kHost = "rollback.example.com";
    Commands::ProvisionEndpoint::DecodableType req;
    req.hostname = ByteSpan(reinterpret_cast<const uint8_t *>(kHost), strlen(kHost));
    req.port     = 443;
    req.caid     = 1;
    req.ccdid.SetNull();
    req.endpointID.SetNull();

    uint16_t outId = 0x1234;
    EXPECT_EQ(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, outId), ClusterStatusCode(Status::Failure));
    EXPECT_EQ(outId, 0x1234u);

    size_t remaining = 0;
    ASSERT_SUCCESS(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++remaining;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(remaining, 0u);

    mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
    ASSERT_SUCCESS(mCluster->Startup(*mClusterContext));
}

TEST_F(TestDefaultTLSClientManagementDelegate, UpdatePreservesRefCountAndValidatesCollisionsAndLimits)
{
    constexpr FabricIndex kFabricB = 2;
    const char * kHostA            = "cam-a.example.com";
    const char * kHostB            = "cam-b.example.com";

    Commands::ProvisionEndpoint::DecodableType req;
    req.hostname = ByteSpan(reinterpret_cast<const uint8_t *>(kHostA), strlen(kHostA));
    req.port     = 443;
    req.caid     = 1;
    req.ccdid.SetNonNull(7);
    req.endpointID.SetNull();

    uint16_t epIdA = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, epIdA).IsSuccess());

    // ClientCertCanBeRemoved blocks removal while referenced by an endpoint, and allows unreferenced IDs.
    EXPECT_NE(mDelegate.ClientCertCanBeRemoved(kTestEndpoint, kFabricA, 7), CHIP_NO_ERROR);
    EXPECT_SUCCESS(mDelegate.ClientCertCanBeRemoved(kTestEndpoint, kFabricA, 8));

    // Duplicate hostname + port on same fabric fails with kEndpointAlreadyInstalled, but succeeds on another fabric.
    uint16_t dupId = 0;
    EXPECT_EQ(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, dupId),
              ClusterStatusCode::ClusterSpecificFailure(TlsClientManagement::StatusCodeEnum::kEndpointAlreadyInstalled));
    uint16_t epIdOtherFabric = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricB, req, epIdOtherFabric).IsSuccess());

    // Sentinel endpointID 0xFFFF must be rejected with ConstraintError.
    req.endpointID.SetNonNull(kUndefinedTlsEndpointId);
    EXPECT_EQ(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, dupId), ClusterStatusCode(Status::ConstraintError));

    // Mutating referenceCount marks ProvisionedEndpoints dirty; unchanged count does not notify.
    mTestContext.ChangeListener().DirtyList().clear();
    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, epIdA, 0));
    EXPECT_TRUE(mTestContext.ChangeListener().DirtyList().empty());

    ASSERT_SUCCESS(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, epIdA, 3));
    EXPECT_TRUE(mTestContext.ChangeListener().IsDirty(
        ConcreteAttributePath(kTestEndpoint, TlsClientManagement::Id, Attributes::ProvisionedEndpoints::Id)));
    mTestContext.ChangeListener().DirtyList().clear();

    // Updating an existing endpoint must preserve its referenceCount so in-use endpoints stay protected.
    req.endpointID.SetNonNull(epIdA);
    req.hostname       = ByteSpan(reinterpret_cast<const uint8_t *>(kHostB), strlen(kHostB));
    req.port           = 8443;
    uint16_t updatedId = 0;
    ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, updatedId).IsSuccess());
    EXPECT_EQ(updatedId, epIdA);

    uint8_t refCount = 0;
    ASSERT_SUCCESS(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, epIdA, [&](auto & ep) -> CHIP_ERROR {
        refCount = ep.referenceCount;
        EXPECT_EQ(ep.port, 8443u);
        EXPECT_TRUE(ep.hostname.data_equal(req.hostname));
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(refCount, 3u);
    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, epIdA), Status::InvalidInState);

    // Table exhaustion returns ResourceExhausted.
    req.endpointID.SetNull();
    for (uint8_t i = 1; i < kMaxProvisionedTlsEndpoints; ++i)
    {
        req.port    = static_cast<uint16_t>(9000 + i);
        uint16_t id = 0;
        ASSERT_TRUE(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, id).IsSuccess());
    }
    req.port            = 9999;
    uint16_t overflowId = 0;
    EXPECT_EQ(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, overflowId), ClusterStatusCode(Status::ResourceExhausted));

    // Operations after Finish() fail safely instead of dereferencing cleared storage.
    mCluster->Shutdown(ClusterShutdownType::kClusterShutdown);
    EXPECT_EQ(mDelegate.ForEachEndpoint(kTestEndpoint, kFabricA, [](auto &) { return CHIP_NO_ERROR; }), CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(mDelegate.FindProvisionedEndpointByID(kTestEndpoint, kFabricA, epIdA, [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(mDelegate.ProvisionEndpoint(kTestEndpoint, kFabricA, req, overflowId), ClusterStatusCode(Status::Failure));
    EXPECT_EQ(mDelegate.RemoveProvisionedEndpointByID(kTestEndpoint, kFabricA, epIdA), Status::Failure);
    EXPECT_EQ(mDelegate.RootCertCanBeRemoved(kTestEndpoint, kFabricA, 1), CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(mDelegate.ClientCertCanBeRemoved(kTestEndpoint, kFabricA, 7), CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(mDelegate.MutateEndpointReferenceCount(kTestEndpoint, kFabricA, epIdA, 1), CHIP_ERROR_INCORRECT_STATE);

    ASSERT_SUCCESS(mCluster->Startup(*mClusterContext));
}

} // namespace
