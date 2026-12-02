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
#include <app/server-cluster/testing/EmptyProvider.h>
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

    // Updating a missing CAID returns NotFound; sentinel 0xFFFF returns ConstraintError.
    req.caid.SetNonNull(99);
    EXPECT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, updatedCaid), Status::NotFound);
    req.caid.SetNonNull(kUndefinedCertificateId);
    EXPECT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, updatedCaid), Status::ConstraintError);
    EXPECT_EQ(mDelegate.FindRootCert(kTestEndpoint, kFabricA, kUndefinedCertificateId, [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_IM_GLOBAL_STATUS(ConstraintError));
    EXPECT_EQ(mDelegate.RemoveRootCert(kTestEndpoint, kFabricA, kUndefinedCertificateId), Status::ConstraintError);

    // Provision a second root cert and verify LoadedRootCerts + RootCertsForFabric return both distinct payloads.
    static constexpr uint8_t kCertV3[] = { 0x30, 0x82, 0x01, 0x01, 0x05, 0x06 };
    req.caid.SetNull();
    req.certificate = ByteSpan(kCertV3);
    TLSCAID caid2   = 0;
    ASSERT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, caid2), Status::Success);
    EXPECT_NE(caid2, caid);

    size_t loadedCount = 0;
    ASSERT_SUCCESS(mDelegate.LoadedRootCerts(kTestEndpoint, kFabricA, [&](auto & cert) -> CHIP_ERROR {
        ++loadedCount;
        EXPECT_TRUE(cert.certificate.HasValue());
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(loadedCount, 2u);

    bool sawV2 = false;
    bool sawV3 = false;
    ASSERT_SUCCESS(mDelegate.RootCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        EXPECT_EQ(certs.size(), 2u);
        for (const auto & cert : certs)
        {
            if (cert.caid == caid && cert.certificate.HasValue() && cert.certificate.Value().data_equal(ByteSpan(kCertV2)))
            {
                sawV2 = true;
            }
            if (cert.caid == caid2 && cert.certificate.HasValue() && cert.certificate.Value().data_equal(ByteSpan(kCertV3)))
            {
                sawV3 = true;
            }
        }
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(sawV2);
    EXPECT_TRUE(sawV3);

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

    // Sentinel 0xFFFF and unknown CCDID checks on client cert CSR.
    csrReq.ccdid.SetNonNull(kUndefinedCertificateId);
    EXPECT_EQ(mDelegate.GenerateClientCsr(kTestEndpoint, kFabricA, csrReq, [](auto &) { return Status::Success; }),
              Status::ConstraintError);
    csrReq.ccdid.SetNonNull(99);
    EXPECT_EQ(mDelegate.GenerateClientCsr(kTestEndpoint, kFabricA, csrReq, [](auto &) { return Status::Success; }),
              Status::NotFound);

    // Re-CSR on existing CCDID reuses the stored keypair and preserves CCDID.
    csrReq.ccdid.SetNonNull(ccdid);
    TLSCCDID reCsrCcdid = 0xFFFF;
    ASSERT_EQ(mDelegate.GenerateClientCsr(kTestEndpoint, kFabricA, csrReq,
                                          [&](auto & resp) -> Status {
                                              reCsrCcdid = resp.ccdid;
                                              EXPECT_SUCCESS(Crypto::VerifyCertificateSigningRequest(resp.csr.data(),
                                                                                                     resp.csr.size(), csrPubKey));
                                              return Status::Success;
                                          }),
              Status::Success);
    EXPECT_EQ(reCsrCcdid, ccdid);

    // Also create a pending (CSR-only) second client cert to test pending cert listing/lookup alongside a provisioned cert.
    csrReq.ccdid.SetNull();
    TLSCCDID pendingCcdid = 0;
    ASSERT_EQ(mDelegate.GenerateClientCsr(kTestEndpoint, kFabricA, csrReq,
                                          [&](auto & resp) -> Status {
                                              pendingCcdid = resp.ccdid;
                                              return Status::Success;
                                          }),
              Status::Success);
    EXPECT_NE(pendingCcdid, ccdid);

    // Sign a valid X.509 certificate for the CSR's public key, plus an unrelated key to test key-mismatch rejection.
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

    Crypto::P256Keypair otherKey;
    ASSERT_SUCCESS(otherKey.Initialize(Crypto::ECPKeyTarget::ECDSA));
    uint8_t mismatchCertBuf[600];
    MutableByteSpan mismatchCertSpan(mismatchCertBuf);
    ASSERT_SUCCESS(Credentials::NewICAX509Cert(certParams, otherKey.Pubkey(), issuerKey, mismatchCertSpan));

    static constexpr uint8_t kIntermediate1[] = { 0x30, 0x82, 0x01, 0x11, 0xAA };
    static constexpr uint8_t kIntermediate2[] = { 0x30, 0x82, 0x01, 0x22, 0xBB, 0xCC };
    const ByteSpan intermediates[]            = { ByteSpan(kIntermediate1), ByteSpan(kIntermediate2) };

    auto encodeAndProvision = [&](TLSCCDID targetId, ByteSpan cert, Span<const ByteSpan> interms) -> Status {
        Commands::ProvisionClientCertificate::Type encReq;
        encReq.ccdid             = targetId;
        encReq.clientCertificate = cert;
        if (!interms.empty())
        {
            encReq.intermediateCertificates = DataModel::List<const ByteSpan>(interms.data(), interms.size());
        }

        uint8_t tlvBuf[1024];
        TLV::TLVWriter writer;
        writer.Init(tlvBuf);
        if (encReq.Encode(writer, TLV::AnonymousTag()) != CHIP_NO_ERROR)
        {
            return Status::Failure;
        }
        TLV::TLVReader reader;
        reader.Init(tlvBuf, writer.GetLengthWritten());
        if (reader.Next() != CHIP_NO_ERROR)
        {
            return Status::Failure;
        }
        Commands::ProvisionClientCertificate::DecodableType provReq;
        if (provReq.Decode(reader, kFabricA) != CHIP_NO_ERROR)
        {
            return Status::Failure;
        }
        return mDelegate.ProvisionClientCert(kTestEndpoint, kFabricA, provReq);
    };

    EXPECT_EQ(encodeAndProvision(kUndefinedCertificateId, clientCertSpan, {}), Status::ConstraintError);
    EXPECT_EQ(encodeAndProvision(ccdid, mismatchCertSpan, {}), Status::DynamicConstraintError);
    ASSERT_EQ(encodeAndProvision(ccdid, clientCertSpan, Span<const ByteSpan>(intermediates)), Status::Success);

    bool found = false;
    ASSERT_SUCCESS(mDelegate.FindClientCert(kTestEndpoint, kFabricA, ccdid, [&](auto & cert) -> CHIP_ERROR {
        bool intermsOk = cert.intermediateCertificates.HasValue() && cert.intermediateCertificates.Value().size() == 2u &&
            cert.intermediateCertificates.Value()[0].data_equal(ByteSpan(kIntermediate1)) &&
            cert.intermediateCertificates.Value()[1].data_equal(ByteSpan(kIntermediate2));
        found = (cert.ccdid == ccdid && cert.clientCertificate.HasValue() && !cert.clientCertificate.Value().IsNull() &&
                 cert.clientCertificate.Value().Value().data_equal(clientCertSpan) && intermsOk);
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(found);

    bool lookedUp = false;
    ASSERT_SUCCESS(mDelegate.LookupClientCert(kTestEndpoint, kFabricA, clientCertSpan, [&](auto & cert) -> CHIP_ERROR {
        lookedUp =
            (cert.ccdid == ccdid && cert.intermediateCertificates.HasValue() && cert.intermediateCertificates.Value().size() == 2u);
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(lookedUp);

    size_t loadedClientCount = 0;
    ASSERT_SUCCESS(mDelegate.LoadedClientCerts(kTestEndpoint, kFabricA, [&](auto &) -> CHIP_ERROR {
        ++loadedClientCount;
        return CHIP_NO_ERROR;
    }));
    EXPECT_EQ(loadedClientCount, 2u);

    bool sawProvisioned = false;
    bool sawPending     = false;
    ASSERT_SUCCESS(mDelegate.ClientCertsForFabric(kTestEndpoint, kFabricA, [&](auto & certs) -> CHIP_ERROR {
        EXPECT_EQ(certs.size(), 2u);
        for (const auto & cert : certs)
        {
            if (cert.ccdid == ccdid && cert.clientCertificate.HasValue() && !cert.clientCertificate.Value().IsNull() &&
                cert.intermediateCertificates.HasValue() && cert.intermediateCertificates.Value().size() == 2u)
            {
                sawProvisioned = true;
            }
            if (cert.ccdid == pendingCcdid && cert.clientCertificate.HasValue() && cert.clientCertificate.Value().IsNull())
            {
                sawPending = true;
            }
        }
        return CHIP_NO_ERROR;
    }));
    EXPECT_TRUE(sawProvisioned);
    EXPECT_TRUE(sawPending);

    // Wrong endpoint, sentinel 0xFFFF, and empty cert edge cases.
    EXPECT_EQ(mDelegate.FindClientCert(kTestEndpoint, kFabricA, kUndefinedCertificateId, [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_IM_GLOBAL_STATUS(ConstraintError));
    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, kUndefinedCertificateId), Status::ConstraintError);
    EXPECT_EQ(mDelegate.LookupClientCert(kTestEndpoint + 1, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_IM_GLOBAL_STATUS(ConstraintError));
    EXPECT_EQ(mDelegate.LookupClientCert(kTestEndpoint, kFabricA, ByteSpan(), [](auto &) { return CHIP_NO_ERROR; }),
              CHIP_ERROR_NOT_FOUND);
    EXPECT_EQ(mDelegate.FindClientCert(kTestEndpoint, kFabricB, ccdid, [](auto &) { return CHIP_NO_ERROR; }), CHIP_ERROR_NOT_FOUND);

    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, ccdid), Status::Success);
    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, ccdid), Status::NotFound);
    EXPECT_EQ(mDelegate.RemoveClientCert(kTestEndpoint, kFabricA, pendingCcdid), Status::Success);
}

TEST_F(TestDefaultTLSCertificateManagementDelegate, FinishClearsStorageAndBlocksSubsequentTableOps)
{
    mTable.Finish();

    EXPECT_EQ(mTable.RemoveRootCertificate(kFabricA, 0), CHIP_ERROR_INTERNAL);

    chip::Testing::EmptyProvider emptyProvider;
    EXPECT_EQ(mTable.RemoveFabric(emptyProvider, kFabricA), CHIP_ERROR_INTERNAL);

    static constexpr uint8_t kCertBytes[] = { 0x30, 0x82, 0x01, 0x01 };
    Commands::ProvisionRootCertificate::DecodableType req;
    req.certificate = ByteSpan(kCertBytes);
    req.caid.SetNull();
    TLSCAID caid = 0;
    EXPECT_EQ(mDelegate.ProvisionRootCert(kTestEndpoint, kFabricA, req, caid), Status::Failure);
}

} // namespace
