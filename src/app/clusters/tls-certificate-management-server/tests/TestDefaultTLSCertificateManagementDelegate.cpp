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
#include <app/clusters/tls-certificate-management-server/DefaultTLSCertificateManagementDelegate.h>
#include <lib/support/TestPersistentStorageDelegate.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <array>

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::Tls;
using namespace chip::app::Clusters::TlsCertificateManagement;
using namespace Protocols::InteractionModel;

namespace {

constexpr EndpointId kTestEndpoint = 0;
constexpr FabricIndex kFabricA     = 1;
constexpr FabricIndex kFabricB     = 2;

class TestDefaultTLSCertificateManagementDelegate : public ::testing::Test
{
public:
    static void SetUpTestSuite() { ASSERT_SUCCESS(Platform::MemoryInit()); }
    static void TearDownTestSuite() { Platform::MemoryShutdown(); }

    void SetUp() override
    {
        ASSERT_SUCCESS(mTable.SetEndpoint(kTestEndpoint));
        ASSERT_SUCCESS(mTable.Init(mStorage));
    }

    void TearDown() override { mTable.Finish(); }

protected:
    TestPersistentStorageDelegate mStorage;
    CertificateTableImpl mTable;
    DefaultTLSCertificateManagementDelegate mDelegate{ mTable, kTestEndpoint };
};

TEST_F(TestDefaultTLSCertificateManagementDelegate, EmptyFabricReturnsEmptyList)
{
    bool called  = false;
    size_t count = 99;
    ASSERT_SUCCESS(mDelegate.RootCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        called = true;
        count  = certs.size();
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(called);
    EXPECT_EQ(count, 0u);

    called = false;
    count  = 99;
    ASSERT_SUCCESS(mDelegate.ClientCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        called = true;
        count  = certs.size();
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(called);
    EXPECT_EQ(count, 0u);
}

TEST_F(TestDefaultTLSCertificateManagementDelegate, ProvisionLookupFindAndRemoveRootCert)
{
    static constexpr uint8_t kCertBytes[] = { 0x30, 0x82, 0x01, 0x01, 0x11, 0x22, 0x33 };
    Commands::ProvisionRootCertificate::DecodableType req;
    req.certificate = ByteSpan(kCertBytes);
    req.caid.SetNull();

    TLSCAID caid = 0;
    EXPECT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, caid), Status::Success);

    bool found = false;
    ASSERT_SUCCESS(mDelegate.FindRootCert(kTestEndpoint, kFabricA, caid, [&](auto & cert) -> CHIP_ERROR {
        found = cert.caid == caid && cert.certificate.HasValue() && cert.certificate.Value().data_equal(ByteSpan(kCertBytes));
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(found);

    bool lookedUp = false;
    ASSERT_SUCCESS(mDelegate.LookupRootCert(kTestEndpoint, kFabricA, ByteSpan(kCertBytes), [&](auto & cert) -> CHIP_ERROR {
        lookedUp = (cert.caid == caid);
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(lookedUp);

    size_t listCount = 0;
    ASSERT_SUCCESS(mDelegate.RootCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        listCount = certs.size();
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(listCount, 1u);

    // Other fabric must not see fabric A's cert.
    EXPECT_EQ(mDelegate.FindRootCert(kTestEndpoint, kFabricB, caid, [](auto &) { return CHIP_NO_ERROR; }), CHIP_ERROR_NOT_FOUND);

    // Wrong endpoint returns ConstraintError.
    EXPECT_EQ(mDelegate.RemoveRootCert(kTestEndpoint + 1, kFabricA, caid), Status::ConstraintError);

    EXPECT_EQ(mDelegate.RemoveRootCert(kTestEndpoint, kFabricA, caid), Status::Success);
    EXPECT_EQ(mDelegate.RemoveRootCert(kTestEndpoint, kFabricA, caid), Status::NotFound);
}

TEST_F(TestDefaultTLSCertificateManagementDelegate, ProvisionRootCertReturnsResourceExhaustedWhenTableFull)
{
    for (uint16_t i = 0; i < kMaxRootCertificatesPerFabric; ++i)
    {
        std::array<uint8_t, 8> certBytes = { 0x30, 0x82, 0x01, 0x01, static_cast<uint8_t>(i), 0xAA, 0xBB, 0xCC };
        Commands::ProvisionRootCertificate::DecodableType req;
        req.certificate = ByteSpan(certBytes);
        req.caid.SetNull();

        TLSCAID caid = 0;
        ASSERT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, caid), Status::Success);
    }

    std::array<uint8_t, 8> overflowCert = { 0x30, 0x82, 0x01, 0x01, 0xFF, 0xAA, 0xBB, 0xCC };
    Commands::ProvisionRootCertificate::DecodableType overflowReq;
    overflowReq.certificate = ByteSpan(overflowCert);
    overflowReq.caid.SetNull();

    TLSCAID overflowCaid = 0;
    EXPECT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, overflowReq, overflowCaid), Status::ResourceExhausted);
}

} // namespace
