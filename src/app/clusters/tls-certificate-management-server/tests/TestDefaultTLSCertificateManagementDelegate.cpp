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
#include <credentials/CHIPCert.h>
#include <crypto/CHIPCryptoPAL.h>
#include <lib/core/TLV.h>
#include <lib/support/TestPersistentStorageDelegate.h>
#include <lib/support/TimeUtils.h>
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

TEST_F(TestDefaultTLSCertificateManagementDelegate, UpdateRootCertAndLookupEdgeCases)
{
    static constexpr uint8_t kCertV1[] = { 0x30, 0x82, 0x01, 0x01, 0x01, 0x02 };
    static constexpr uint8_t kCertV2[] = { 0x30, 0x82, 0x01, 0x01, 0x03, 0x04 };
    Commands::ProvisionRootCertificate::DecodableType req;
    req.certificate = ByteSpan(kCertV1);
    req.caid.SetNull();

    TLSCAID caid = 0;
    ASSERT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, caid), Status::Success);

    // Updating an existing CAID replaces the certificate in place.
    req.caid.SetNonNull(caid);
    req.certificate     = ByteSpan(kCertV2);
    TLSCAID updatedCaid = 0;
    ASSERT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, updatedCaid), Status::Success);
    EXPECT_EQ(updatedCaid, caid);

    bool matchedV2 = false;
    ASSERT_SUCCESS(mDelegate.FindRootCert(kTestEndpoint, kFabricA, caid, [&](auto & cert) -> CHIP_ERROR {
        matchedV2 = cert.certificate.HasValue() && cert.certificate.Value().data_equal(ByteSpan(kCertV2));
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(matchedV2);

    // Wrong endpoint checked before hashing; empty cert and invalid fingerprint length return NotFound.
    EXPECT_EQ(mDelegate.LookupRootCert(kTestEndpoint + 1, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_IM_GLOBAL_STATUS(ConstraintError));
    EXPECT_EQ(mDelegate.LookupRootCert(kTestEndpoint, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_ERROR_NOT_FOUND);
    static constexpr uint8_t kShortFp[] = { 0x01, 0x02, 0x03 };
    EXPECT_EQ(
        mDelegate.LookupRootCertByFingerprint(kTestEndpoint, kFabricA, ByteSpan(kShortFp), [](auto &) { return CHIP_NO_ERROR; }),
        CHIP_ERROR_NOT_FOUND);
}

TEST_F(TestDefaultTLSCertificateManagementDelegate, ClientCertCsrProvisionFindLookupListAndRemove)
{
    std::array<uint8_t, 32> nonce{};
    nonce.fill(0x5A);
    Commands::ClientCSR::DecodableType csrReq;
    csrReq.nonce = ByteSpan(nonce);
    csrReq.ccdid.SetNull();

    TLSCCDID ccdid = 0;
    bool csrCalled = false;
    Crypto::P256PublicKey csrPubKey;
    Status csrStatus = mDelegate.GenerateClientCsr(kTestEndpoint, kFabricA, csrReq, [&](auto & resp) -> Status {
        csrCalled = true;
        ccdid     = resp.ccdid;
        EXPECT_FALSE(resp.csr.empty());
        EXPECT_FALSE(resp.nonceSignature.empty());
        EXPECT_SUCCESS(Crypto::VerifyCertificateSigningRequest(resp.csr.data(), resp.csr.size(), csrPubKey));
        return Status::Success;
    });
    ASSERT_EQ(csrStatus, Status::Success);
    ASSERT_TRUE(csrCalled);

    // Sign a valid X.509 certificate for the CSR's public key.
    Crypto::P256Keypair issuerKey;
    ASSERT_SUCCESS(issuerKey.Initialize(Crypto::ECPKeyTarget::ECDSA));
    Credentials::ChipDN subjectDn;
    ASSERT_SUCCESS(subjectDn.AddAttribute_MatterICACId(0x1234ABCD));
    Credentials::ChipDN issuerDn;
    ASSERT_SUCCESS(issuerDn.AddAttribute_MatterRCACId(0x5678DCBA));
    Credentials::X509CertRequestParams certParams = { 1, 1, Credentials::kNullCertTime, subjectDn, issuerDn };
    uint8_t clientCertBuf[600];
    MutableByteSpan clientCertSpan(clientCertBuf);
    ASSERT_SUCCESS(Credentials::NewICAX509Cert(certParams, csrPubKey, issuerKey, clientCertSpan));

    Commands::ProvisionClientCertificate::Type encReq;
    encReq.ccdid             = ccdid;
    encReq.clientCertificate = clientCertSpan;

    uint8_t tlvBuf[1024];
    TLV::TLVWriter writer;
    writer.Init(tlvBuf);
    ASSERT_SUCCESS(encReq.Encode(writer, TLV::AnonymousTag()));

    TLV::TLVReader reader;
    reader.Init(tlvBuf, writer.GetLengthWritten());
    ASSERT_SUCCESS(reader.Next());

    Commands::ProvisionClientCertificate::DecodableType provReq;
    ASSERT_SUCCESS(provReq.Decode(reader, kFabricA));
    ASSERT_EQ(mDelegate.ProvisionClientCert(kTestEndpoint, kFabricA, provReq), Status::Success);

    bool found = false;
    ASSERT_SUCCESS(mDelegate.FindClientCert(kTestEndpoint, kFabricA, ccdid, [&](auto & cert) -> CHIP_ERROR {
        found = (cert.ccdid == ccdid && cert.clientCertificate.HasValue() && !cert.clientCertificate.Value().IsNull() &&
                 cert.clientCertificate.Value().Value().data_equal(clientCertSpan));
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(found);

    bool lookedUp = false;
    ASSERT_SUCCESS(mDelegate.LookupClientCert(kTestEndpoint, kFabricA, clientCertSpan, [&](auto & cert) -> CHIP_ERROR {
        lookedUp = (cert.ccdid == ccdid);
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(lookedUp);

    size_t listCount = 0;
    ASSERT_SUCCESS(mDelegate.ClientCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        listCount = certs.size();
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(listCount, 1u);

    // Wrong endpoint and empty cert edge cases.
    EXPECT_EQ(mDelegate.LookupClientCert(kTestEndpoint + 1, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_IM_GLOBAL_STATUS(ConstraintError));
    EXPECT_EQ(mDelegate.LookupClientCert(kTestEndpoint, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_ERROR_NOT_FOUND);
    EXPECT_EQ(mDelegate.FindClientCert(kTestEndpoint, kFabricB, ccdid, [](auto &) { return CHIP_NO_ERROR; }), CHIP_ERROR_NOT_FOUND);

    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, ccdid), Status::Success);
    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, ccdid), Status::NotFound);
}

} // namespace
