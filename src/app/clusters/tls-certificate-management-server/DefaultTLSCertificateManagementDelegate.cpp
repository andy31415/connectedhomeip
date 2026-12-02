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
#include <app/clusters/tls-certificate-management-server/DefaultTLSCertificateManagementDelegate.h>

#include <app/clusters/tls-certificate-management-server/CertificateTableImpl.h>
#include <crypto/CHIPCryptoPAL.h>
#include <lib/support/CHIPMem.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/PersistentData.h>
#include <lib/support/ScopedMemoryBuffer.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <new>

using namespace chip;
using namespace chip::app;
using namespace chip::app::DataModel;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::Tls;
using namespace chip::app::Clusters::TlsCertificateManagement;
using namespace chip::app::Clusters::TlsCertificateManagement::Structs;
using namespace chip::Crypto;
using namespace chip::Platform;
using namespace Protocols::InteractionModel;

namespace {

constexpr uint16_t kSpecMaxCertBytes     = 3000;
constexpr uint16_t kMaxIntermediateCerts = 10;

template <typename T>
class PlatformArray
{
    static_assert(alignof(T) <= alignof(std::max_align_t), "PlatformArray requires standard alignment");

public:
    PlatformArray() = default;
    ~PlatformArray() { Free(); }

    PlatformArray(const PlatformArray &)             = delete;
    PlatformArray & operator=(const PlatformArray &) = delete;

    bool Alloc(size_t count)
    {
        Free();
        if (count == 0)
        {
            return true;
        }
        if (count > SIZE_MAX / sizeof(T))
        {
            return false;
        }
        void * mem = MemoryAlloc(count * sizeof(T));
        if (mem == nullptr)
        {
            return false;
        }
        mData = static_cast<T *>(mem);
        for (size_t i = 0; i < count; ++i)
        {
            new (&mData[i]) T();
        }
        mCount = count;
        return true;
    }

    void Free()
    {
        if (mData != nullptr)
        {
            for (size_t i = mCount; i > 0; --i)
            {
                mData[i - 1].~T();
            }
            MemoryFree(mData);
            mData  = nullptr;
            mCount = 0;
        }
    }

    T * Get() { return mData; }
    T & operator[](size_t idx) { return mData[idx]; }

private:
    T * mData     = nullptr;
    size_t mCount = 0;
};

struct InlineBufferedRootCert : CertificateTable::BufferedRootCert
{
    PersistenceBuffer<CHIP_CONFIG_TLS_PERSISTED_ROOT_CERT_BYTES> buffer;
    InlineBufferedRootCert() : CertificateTable::BufferedRootCert(buffer) {}
};

struct InlineBufferedClientCert : CertificateTable::BufferedClientCert
{
    PersistenceBuffer<CHIP_CONFIG_TLS_PERSISTED_CLIENT_CERT_BYTES> buffer;
    InlineBufferedClientCert() : CertificateTable::BufferedClientCert(buffer) {}
    ~InlineBufferedClientCert() { ClearSecretData(buffer.mBuffer, sizeof(buffer.mBuffer)); }
};

CHIP_ERROR BuildRootCertView(FabricIndex fabric, const CertificateTable::RootCertStruct & src, TLSCertStruct::Type & out)
{
    VerifyOrReturnError(src.certificate.HasValue(), CHIP_ERROR_INTERNAL);
    const ByteSpan srcCert = src.certificate.Value();
    VerifyOrReturnError(srcCert.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
    out.fabricIndex = fabric;
    out.caid        = src.caid;
    out.certificate.SetValue(srcCert);
    return CHIP_NO_ERROR;
}

struct ClientCertSpanView
{
    std::array<ByteSpan, kMaxIntermediateCerts> intermediateSpans{};

    CHIP_ERROR Populate(FabricIndex fabric, const CertificateTable::ClientCertStruct & src,
                        TLSClientCertificateDetailStruct::Type & out)
    {
        VerifyOrReturnError(src.clientCertificate.HasValue(), CHIP_ERROR_INTERNAL);
        if (!src.clientCertificate.Value().IsNull())
        {
            const ByteSpan srcCert = src.clientCertificate.Value().Value();
            VerifyOrReturnError(srcCert.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
            out.clientCertificate.SetValue(Nullable<ByteSpan>(srcCert));
        }
        else
        {
            out.clientCertificate.SetValue(Nullable<ByteSpan>());
        }

        if (src.intermediateCertificates.HasValue())
        {
            auto srcIter = src.intermediateCertificates.Value().begin();
            uint8_t idx  = 0;
            while (srcIter.Next())
            {
                VerifyOrReturnError(idx < kMaxIntermediateCerts, CHIP_ERROR_NO_MEMORY);
                const ByteSpan srcInter = srcIter.GetValue();
                VerifyOrReturnError(srcInter.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
                intermediateSpans[idx] = srcInter;
                ++idx;
            }
            ReturnErrorOnFailure(srcIter.GetStatus());
            out.intermediateCertificates.SetValue(List<ByteSpan>(intermediateSpans.data(), idx));
        }
        else
        {
            out.intermediateCertificates.SetValue(List<ByteSpan>());
        }

        out.fabricIndex = fabric;
        out.ccdid       = src.ccdid;
        return CHIP_NO_ERROR;
    }
};

struct OwnedRootCertBuffer
{
    ScopedMemoryBuffer<uint8_t> certBytes;

    CHIP_ERROR Populate(FabricIndex fabric, const CertificateTable::RootCertStruct & src, TLSCertStruct::Type & out)
    {
        VerifyOrReturnError(src.certificate.HasValue(), CHIP_ERROR_INTERNAL);
        const ByteSpan srcCert = src.certificate.Value();
        VerifyOrReturnError(srcCert.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
        certBytes.Free();
        if (!srcCert.empty())
        {
            VerifyOrReturnError(certBytes.Alloc(srcCert.size()), CHIP_ERROR_NO_MEMORY);
            memcpy(certBytes.Get(), srcCert.data(), srcCert.size());
        }

        out.fabricIndex = fabric;
        out.caid        = src.caid;
        out.certificate.SetValue(ByteSpan(certBytes.Get(), srcCert.size()));
        return CHIP_NO_ERROR;
    }
};

struct OwnedClientCertBuffer
{
    ScopedMemoryBuffer<uint8_t> certBytes;
    std::array<ScopedMemoryBuffer<uint8_t>, kMaxIntermediateCerts> intermediateBytes;
    std::array<ByteSpan, kMaxIntermediateCerts> intermediateSpans{};

    CHIP_ERROR Populate(FabricIndex fabric, const CertificateTable::ClientCertStruct & src,
                        TLSClientCertificateDetailStruct::Type & out)
    {
        VerifyOrReturnError(src.clientCertificate.HasValue(), CHIP_ERROR_INTERNAL);
        certBytes.Free();
        for (auto & buf : intermediateBytes)
        {
            buf.Free();
        }

        if (!src.clientCertificate.Value().IsNull())
        {
            const ByteSpan srcCert = src.clientCertificate.Value().Value();
            VerifyOrReturnError(srcCert.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
            if (!srcCert.empty())
            {
                VerifyOrReturnError(certBytes.Alloc(srcCert.size()), CHIP_ERROR_NO_MEMORY);
                memcpy(certBytes.Get(), srcCert.data(), srcCert.size());
            }
            out.clientCertificate.SetValue(Nullable<ByteSpan>(ByteSpan(certBytes.Get(), srcCert.size())));
        }
        else
        {
            out.clientCertificate.SetValue(Nullable<ByteSpan>());
        }

        if (src.intermediateCertificates.HasValue())
        {
            auto srcIter = src.intermediateCertificates.Value().begin();
            uint8_t idx  = 0;
            while (srcIter.Next())
            {
                VerifyOrReturnError(idx < kMaxIntermediateCerts, CHIP_ERROR_NO_MEMORY);
                const ByteSpan srcInter = srcIter.GetValue();
                VerifyOrReturnError(srcInter.size() <= kSpecMaxCertBytes, CHIP_ERROR_BUFFER_TOO_SMALL);
                if (!srcInter.empty())
                {
                    VerifyOrReturnError(intermediateBytes[idx].Alloc(srcInter.size()), CHIP_ERROR_NO_MEMORY);
                    memcpy(intermediateBytes[idx].Get(), srcInter.data(), srcInter.size());
                }
                intermediateSpans[idx] = ByteSpan(intermediateBytes[idx].Get(), srcInter.size());
                ++idx;
            }
            ReturnErrorOnFailure(srcIter.GetStatus());
            out.intermediateCertificates.SetValue(List<ByteSpan>(intermediateSpans.data(), idx));
        }
        else
        {
            out.intermediateCertificates.SetValue(List<ByteSpan>());
        }

        out.fabricIndex = fabric;
        out.ccdid       = src.ccdid;
        return CHIP_NO_ERROR;
    }
};

CHIP_ERROR FingerprintMatch(ByteSpan fingerprint, ByteSpan cert, bool & outMatch)
{
    if (fingerprint.size() != kSHA256_Hash_Length)
    {
        outMatch = false;
        return CHIP_NO_ERROR;
    }

    static constexpr uint8_t kEmpty = 0;
    const uint8_t * dataPtr         = cert.empty() ? &kEmpty : cert.data();
    std::array<uint8_t, kSHA256_Hash_Length> fingerprintPayload{};
    MutableByteSpan calculatedFingerprint(fingerprintPayload);
    ReturnErrorOnFailure(Hash_SHA256(dataPtr, cert.size(), fingerprintPayload.data()));
    outMatch = fingerprint.data_equal(calculatedFingerprint);
    return CHIP_NO_ERROR;
}

Status MapStorageErrorToStatus(CHIP_ERROR err)
{
    if (err == CHIP_NO_ERROR)
    {
        return Status::Success;
    }
    if (err == CHIP_ERROR_NO_MEMORY || err == CHIP_ERROR_BUFFER_TOO_SMALL)
    {
        return Status::ResourceExhausted;
    }
    if (err == CHIP_ERROR_NOT_FOUND)
    {
        return Status::NotFound;
    }
    if (err == CHIP_ERROR_INVALID_ARGUMENT)
    {
        return Status::DynamicConstraintError;
    }
    return Status::Failure;
}

} // namespace

namespace chip {
namespace app {
namespace Clusters {

Status DefaultTLSCertificateManagementDelegate::ProvisionRootCert(EndpointId matterEndpoint, FabricIndex fabric,
                                                                  const ProvisionRootCertificateType & provisionReq,
                                                                  Tls::TLSCAID & outCaid)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);

    Optional<Tls::TLSCAID> localId;
    if (!provisionReq.caid.IsNull())
    {
        VerifyOrReturnValue(provisionReq.caid.Value() <= kMaxRootCertId, Status::ConstraintError);
        CHIP_ERROR hasErr = mCertificateTable.HasRootCertificateEntry(fabric, provisionReq.caid.Value());
        VerifyOrReturnValue(hasErr != CHIP_ERROR_NOT_FOUND, Status::NotFound);
        VerifyOrReturnValue(hasErr == CHIP_NO_ERROR, MapStorageErrorToStatus(hasErr));
        localId.SetValue(provisionReq.caid.Value());
    }
    UniquePtr<InlineBufferedRootCert> certBuffer(New<InlineBufferedRootCert>());
    VerifyOrReturnValue(certBuffer, Status::ResourceExhausted);

    auto result = mCertificateTable.UpsertRootCertificateEntry(fabric, localId, certBuffer->buffer, provisionReq.certificate);
    if (result != CHIP_NO_ERROR)
    {
        return MapStorageErrorToStatus(result);
    }

    outCaid = localId.Value();
    return Status::Success;
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::LoadedRootCerts(EndpointId matterEndpoint, FabricIndex fabric,
                                                                    LoadedRootCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    UniquePtr<InlineBufferedRootCert> certBuffer(New<InlineBufferedRootCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);

    TLSCertStruct::Type certStruct;

    return mCertificateTable.IterateRootCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->GetCert()))
        {
            ReturnErrorOnFailure(BuildRootCertView(fabric, certBuffer->GetCert(), certStruct));
            ReturnErrorOnFailure(loadedCallback(certStruct));
        }
        return CHIP_NO_ERROR;
    });
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::RootCertsForFabric(EndpointId matterEndpoint, FabricIndex fabric,
                                                                       RootCertificateListCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    uint8_t numRootCerts = 0;
    ReturnErrorOnFailure(mCertificateTable.GetRootCertificateCount(fabric, numRootCerts));
    if (numRootCerts == 0)
    {
        List<const RootCertStructType> emptyList;
        return loadedCallback(emptyList);
    }

    PlatformArray<OwnedRootCertBuffer> rootCertificatePayloads;
    PlatformArray<RootCertStructType> rootCertificates;
    UniquePtr<InlineBufferedRootCert> certBuffer(New<InlineBufferedRootCert>());
    VerifyOrReturnError(certBuffer && rootCertificatePayloads.Alloc(numRootCerts) && rootCertificates.Alloc(numRootCerts),
                        CHIP_ERROR_NO_MEMORY);

    uint8_t count = 0;
    auto result   = mCertificateTable.IterateRootCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->GetCert()))
        {
            VerifyOrReturnError(count < numRootCerts, CHIP_ERROR_INTERNAL);
            ReturnErrorOnFailure(rootCertificatePayloads[count].Populate(fabric, certBuffer->GetCert(), rootCertificates[count]));
            ++count;
        }
        return CHIP_NO_ERROR;
    });
    ReturnErrorOnFailure(result);

    List<const RootCertStructType> rootCertificatesList(rootCertificates.Get(), count);
    return loadedCallback(rootCertificatesList);
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::FindRootCert(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCAID id,
                                                                 LoadedRootCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(id <= kMaxRootCertId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    UniquePtr<InlineBufferedRootCert> certBuffer(New<InlineBufferedRootCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);

    ReturnErrorOnFailure(mCertificateTable.GetRootCertificateEntry(fabric, id, *certBuffer));

    TLSCertStruct::Type certStruct;
    ReturnErrorOnFailure(BuildRootCertView(fabric, certBuffer->GetCert(), certStruct));
    return loadedCallback(certStruct);
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::LookupRootCertByFingerprint(EndpointId matterEndpoint, FabricIndex fabric,
                                                                                const ByteSpan & fingerprint,
                                                                                LoadedRootCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(fingerprint.size() == kSHA256_Hash_Length, CHIP_ERROR_NOT_FOUND);

    UniquePtr<InlineBufferedRootCert> certBuffer(New<InlineBufferedRootCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);
    return mCertificateTable.IterateRootCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->GetCert()))
        {
            const auto & cert = certBuffer->GetCert();
            if (!cert.certificate.HasValue())
            {
                continue;
            }
            bool match = false;
            ReturnErrorOnFailure(FingerprintMatch(fingerprint, cert.certificate.Value(), match));
            if (match)
            {
                TLSCertStruct::Type certStruct;
                ReturnErrorOnFailure(BuildRootCertView(fabric, cert, certStruct));
                return loadedCallback(certStruct);
            }
        }
        return CHIP_ERROR_NOT_FOUND;
    });
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::LookupRootCert(EndpointId matterEndpoint, FabricIndex fabric,
                                                                   const ByteSpan & certificate,
                                                                   LoadedRootCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(!certificate.empty(), CHIP_ERROR_NOT_FOUND);

    std::array<uint8_t, kSHA256_Hash_Length> fingerprintPayload{};
    MutableByteSpan calculatedFingerprint(fingerprintPayload);
    ReturnErrorOnFailure(Hash_SHA256(certificate.data(), certificate.size(), fingerprintPayload.data()));
    return LookupRootCertByFingerprint(matterEndpoint, fabric, calculatedFingerprint, loadedCallback);
}

Status DefaultTLSCertificateManagementDelegate::RemoveRootCert(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCAID id)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);
    VerifyOrReturnValue(id <= kMaxRootCertId, Status::ConstraintError);
    return MapStorageErrorToStatus(mCertificateTable.RemoveRootCertificate(fabric, id));
}

Status DefaultTLSCertificateManagementDelegate::GenerateClientCsr(EndpointId matterEndpoint, FabricIndex fabric,
                                                                  const ClientCsrType & request,
                                                                  GeneratedCsrCallback loadedCallback) const
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);
    VerifyOrReturnValue(request.ccdid.IsNull() || request.ccdid.Value() <= kMaxClientCertId, Status::ConstraintError);

    ScopedMemoryBuffer<uint8_t> csrData;
    VerifyOrReturnValue(csrData.Alloc(kSpecMaxCertBytes), Status::ResourceExhausted);
    MutableByteSpan csr(csrData.Get(), kSpecMaxCertBytes);

    std::array<uint8_t, 128> nonceData{};
    MutableByteSpan nonceSignature(nonceData);

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    VerifyOrReturnValue(certBuffer, Status::ResourceExhausted);

    Optional<TLSCCDID> id;
    if (!request.ccdid.IsNull())
    {
        id.SetValue(request.ccdid.Value());
    }
    auto result = mCertificateTable.PrepareClientCertificate(fabric, request.nonce, certBuffer->buffer, id, csr, nonceSignature);
    if (result != CHIP_NO_ERROR)
    {
        return MapStorageErrorToStatus(result);
    }

    ClientCsrResponseType csrResponse;
    csrResponse.ccdid          = id.Value();
    csrResponse.csr            = csr;
    csrResponse.nonceSignature = nonceSignature;
    return loadedCallback(csrResponse);
}

Status DefaultTLSCertificateManagementDelegate::ProvisionClientCert(EndpointId matterEndpoint, FabricIndex fabric,
                                                                    const ProvisionClientCertificateType & provisionReq)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);
    VerifyOrReturnValue(provisionReq.ccdid <= kMaxClientCertId, Status::ConstraintError);

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    VerifyOrReturnValue(certBuffer, Status::ResourceExhausted);

    TLSClientCertificateDetailStruct::DecodableType details;
    details.ccdid = provisionReq.ccdid;
    details.clientCertificate.SetValue(provisionReq.clientCertificate);
    details.intermediateCertificates.SetValue(provisionReq.intermediateCertificates);
    details.SetFabricIndex(fabric);

    auto result = mCertificateTable.UpdateClientCertificateEntry(fabric, provisionReq.ccdid, certBuffer->buffer, details);
    return MapStorageErrorToStatus(result);
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::LoadedClientCerts(EndpointId matterEndpoint, FabricIndex fabric,
                                                                      LoadedClientCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);

    ClientCertSpanView view;
    TLSClientCertificateDetailStruct::Type certStruct;

    return mCertificateTable.IterateClientCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->mCertWithKey))
        {
            ReturnErrorOnFailure(view.Populate(fabric, certBuffer->GetCert(), certStruct));
            ReturnErrorOnFailure(loadedCallback(certStruct));
        }
        return CHIP_NO_ERROR;
    });
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::ClientCertsForFabric(EndpointId matterEndpoint, FabricIndex fabric,
                                                                         ClientCertificateListCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    uint8_t numClientCerts = 0;
    ReturnErrorOnFailure(mCertificateTable.GetClientCertificateCount(fabric, numClientCerts));
    if (numClientCerts == 0)
    {
        List<const ClientCertStructType> emptyList;
        return loadedCallback(emptyList);
    }

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    PlatformArray<OwnedClientCertBuffer> clientCertificatePayloads;
    PlatformArray<ClientCertStructType> clientCertificates;
    VerifyOrReturnError(certBuffer && clientCertificatePayloads.Alloc(numClientCerts) && clientCertificates.Alloc(numClientCerts),
                        CHIP_ERROR_NO_MEMORY);

    uint8_t count = 0;
    auto result   = mCertificateTable.IterateClientCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->mCertWithKey))
        {
            VerifyOrReturnError(count < numClientCerts, CHIP_ERROR_INTERNAL);
            ReturnErrorOnFailure(
                clientCertificatePayloads[count].Populate(fabric, certBuffer->GetCert(), clientCertificates[count]));
            ++count;
        }
        return CHIP_NO_ERROR;
    });
    ReturnErrorOnFailure(result);

    List<const ClientCertStructType> clientCertificatesList(clientCertificates.Get(), count);
    return loadedCallback(clientCertificatesList);
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::FindClientCert(EndpointId matterEndpoint, FabricIndex fabric, TLSCCDID id,
                                                                   LoadedClientCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(id <= kMaxClientCertId, CHIP_IM_GLOBAL_STATUS(ConstraintError));

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);

    ReturnErrorOnFailure(mCertificateTable.GetClientCertificateEntry(fabric, id, *certBuffer));

    ClientCertSpanView view;
    TLSClientCertificateDetailStruct::Type certStruct;
    ReturnErrorOnFailure(view.Populate(fabric, certBuffer->GetCert(), certStruct));
    return loadedCallback(certStruct);
}

CHIP_ERROR
DefaultTLSCertificateManagementDelegate::LookupClientCertByFingerprint(EndpointId matterEndpoint, FabricIndex fabric,
                                                                       const ByteSpan & fingerprint,
                                                                       LoadedClientCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(fingerprint.size() == kSHA256_Hash_Length, CHIP_ERROR_NOT_FOUND);

    UniquePtr<InlineBufferedClientCert> certBuffer(New<InlineBufferedClientCert>());
    VerifyOrReturnError(certBuffer, CHIP_ERROR_NO_MEMORY);

    return mCertificateTable.IterateClientCertificates(fabric, *certBuffer, [&](auto & iterator) -> CHIP_ERROR {
        while (iterator.Next(certBuffer->mCertWithKey))
        {
            const auto & cert = certBuffer->GetCert();
            if (!cert.clientCertificate.HasValue() || cert.clientCertificate.Value().IsNull())
            {
                continue;
            }
            bool match = false;
            ReturnErrorOnFailure(FingerprintMatch(fingerprint, cert.clientCertificate.Value().Value(), match));
            if (match)
            {
                ClientCertSpanView view;
                TLSClientCertificateDetailStruct::Type certStruct;
                ReturnErrorOnFailure(view.Populate(fabric, cert, certStruct));
                return loadedCallback(certStruct);
            }
        }
        return CHIP_ERROR_NOT_FOUND;
    });
}

CHIP_ERROR DefaultTLSCertificateManagementDelegate::LookupClientCert(EndpointId matterEndpoint, FabricIndex fabric,
                                                                     const ByteSpan & certificate,
                                                                     LoadedClientCertificateCallback loadedCallback) const
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_IM_GLOBAL_STATUS(ConstraintError));
    VerifyOrReturnError(!certificate.empty(), CHIP_ERROR_NOT_FOUND);

    std::array<uint8_t, kSHA256_Hash_Length> fingerprintPayload{};
    MutableByteSpan calculatedFingerprint(fingerprintPayload);
    ReturnErrorOnFailure(Hash_SHA256(certificate.data(), certificate.size(), fingerprintPayload.data()));
    return LookupClientCertByFingerprint(matterEndpoint, fabric, calculatedFingerprint, loadedCallback);
}

Status DefaultTLSCertificateManagementDelegate::RemoveClientCert(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCCDID id)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);
    VerifyOrReturnValue(id <= kMaxClientCertId, Status::ConstraintError);
    return MapStorageErrorToStatus(mCertificateTable.RemoveClientCertificate(fabric, id));
}

} // namespace Clusters
} // namespace app
} // namespace chip
