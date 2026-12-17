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
#include <app/clusters/tls-client-management-server/DefaultTLSClientManagementDelegate.h>

#include <app/clusters/tls-certificate-management-server/IncrementingIdHelper.h>
#include <app/storage/FabricTableImpl.ipp>
#include <lib/support/CHIPMem.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/DefaultStorageKeyAllocator.h>
#include <lib/support/PersistentData.h>
#include <lib/support/logging/CHIPLogging.h>

#include <cstring>

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::Tls;
using namespace chip::app::Storage;
using namespace chip::app::Storage::Data;
using namespace chip::Platform;
using namespace Protocols::InteractionModel;

namespace {

enum class TagEndpoint : uint8_t
{
    kTlsEndpointId,
    kEndpointPayload,
    kNextId,
    kStoredFabricIndex,
    kEndpointMapping,
};

constexpr size_t kPersistentBufferNextIdBytes = TLV::EstimateStructOverhead(
    sizeof(uint16_t), // mNextId
    TLV::EstimateStructOverhead(sizeof(uint16_t), sizeof(FabricIndex)) *
        (static_cast<size_t>(kMaxProvisionedTlsEndpoints) * CHIP_CONFIG_MAX_FABRICS)); // mEndpointMapping

constexpr size_t kTlsEndpointMaxBytes =
    TLV::EstimateStructOverhead(sizeof(FabricIndex),                                            // Fabric ID
                                sizeof(uint16_t),                                               // endpointID
                                TLV::EstimateStructOverhead(sizeof(uint16_t),                   // endpointID
                                                            sizeof(uint8_t) * kSpecMaxHostname, // hostname
                                                            sizeof(uint16_t),                   // port
                                                            sizeof(uint16_t),                   // caid
                                                            sizeof(DataModel::Nullable<uint16_t>), // ccdid
                                                            sizeof(uint8_t),                    // referenceCount
                                                            sizeof(FabricIndex)));              // fabricIndex

struct BufferedEndpoint
{
    TLSClientManagementDelegate::EndpointStructType mEndpoint;
    PersistenceBuffer<kTlsEndpointMaxBytes> mBuffer;
};

class GlobalEndpointData : public PersistableData<kPersistentBufferNextIdBytes>
{
    IncrementingIdHelper<TlsEndpointId, static_cast<size_t>(kMaxProvisionedTlsEndpoints) * CHIP_CONFIG_MAX_FABRICS> mEndpoints;
    EndpointId mEndpointId = kInvalidEndpointId;

public:
    explicit GlobalEndpointData(EndpointId endpoint) : mEndpointId(endpoint) {}
    ~GlobalEndpointData() override = default;

    void Clear() override { mEndpoints.Clear(); }

    CHIP_ERROR UpdateKey(StorageKeyName & key) const override
    {
        VerifyOrReturnError(kInvalidEndpointId != mEndpointId, CHIP_ERROR_INVALID_ARGUMENT);
        key = DefaultStorageKeyAllocator::TlsClientEndpointGlobalDataKey(mEndpointId);
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR Serialize(TLV::TLVWriter & writer) const override
    {
        TLV::TLVType container;
        ReturnErrorOnFailure(writer.StartContainer(TLV::AnonymousTag(), TLV::kTLVType_Structure, container));
        ReturnErrorOnFailure(writer.Put(TLV::ContextTag(TagEndpoint::kNextId), mEndpoints.mNextId));

        TLV::TLVType entryMapContainer;
        ReturnErrorOnFailure(
            writer.StartContainer(TLV::ContextTag(TagEndpoint::kEndpointMapping), TLV::kTLVType_Array, entryMapContainer));
        ReturnErrorOnFailure(mEndpoints.SerializeMapping(writer, TLV::ContextTag(TagEndpoint::kTlsEndpointId),
                                                         TLV::ContextTag(TagEndpoint::kStoredFabricIndex)));
        ReturnErrorOnFailure(writer.EndContainer(entryMapContainer));

        return writer.EndContainer(container);
    }

    CHIP_ERROR Deserialize(TLV::TLVReader & reader) override
    {
        ReturnErrorOnFailure(reader.Next(TLV::kTLVType_Structure, TLV::AnonymousTag()));

        TLV::TLVType container;
        ReturnErrorOnFailure(reader.EnterContainer(container));
        ReturnErrorOnFailure(reader.Next(TLV::ContextTag(TagEndpoint::kNextId)));
        ReturnErrorOnFailure(reader.Get(mEndpoints.mNextId));

        TLV::TLVType entryMapContainer;
        ReturnErrorOnFailure(reader.Next(TLV::kTLVType_Array, TLV::ContextTag(TagEndpoint::kEndpointMapping)));
        ReturnErrorOnFailure(reader.EnterContainer(entryMapContainer));
        ReturnErrorOnFailure(mEndpoints.DeserializeMapping(reader, TLV::ContextTag(TagEndpoint::kTlsEndpointId),
                                                           TLV::ContextTag(TagEndpoint::kStoredFabricIndex)));
        ReturnErrorOnFailure(reader.ExitContainer(entryMapContainer));

        return reader.ExitContainer(container);
    }

    CHIP_ERROR Load(PersistentStorageDelegate * storage) // NOLINT(bugprone-derived-method-shadowing-base-method)
    {
        CHIP_ERROR err = PersistableData::Load(storage);
        return err.NoErrorIf(CHIP_ERROR_NOT_FOUND); // NOT_FOUND is OK; DataAccessor::Load already called Clear()
    }

    CHIP_ERROR GetNextId(FabricIndex fabric, uint16_t & id)
    {
        ReturnErrorOnFailure(mEndpoints.GetNextId(UINT16_MAX));
        return mEndpoints.ConsumeId(fabric, id);
    }

    CHIP_ERROR Remove(PersistentStorageDelegate & storage, TlsEndpointTable & table, FabricIndex fabric, uint16_t id)
    {
        return mEndpoints.Remove(table, fabric, TlsEndpointId(id), [&, this]() { return Save(&storage); });
    }

    CHIP_ERROR RemoveAll(PersistentStorageDelegate & storage, FabricIndex fabric)
    {
        return mEndpoints.RemoveAll(fabric, [&, this]() { return Save(&storage); });
    }
};

using InnerIterator = TableEntryDataConvertingIterator<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>;

} // namespace

namespace chip::app::Storage {

using EndpointSerializer = DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>;

template <>
StorageKeyName DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::EndpointEntryCountKey(
    EndpointId endpoint_id)
{
    return DefaultStorageKeyAllocator::TlsClientEndpointCountKey(endpoint_id);
}

template <>
StorageKeyName DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::FabricEntryDataKey(
    FabricIndex fabric, EndpointId endpoint)
{
    return DefaultStorageKeyAllocator::TlsClientEndpointFabricDataKey(fabric, endpoint);
}

template <>
StorageKeyName DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::FabricEntryKey(
    FabricIndex fabric, EndpointId endpoint, uint16_t idx)
{
    return DefaultStorageKeyAllocator::TlsClientEndpointEntityKey(fabric, endpoint, idx);
}

template <>
constexpr size_t DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::kEntryMaxBytes()
{
    return kTlsEndpointMaxBytes;
}

template <>
constexpr uint16_t DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::kMaxPerFabric()
{
    return kMaxProvisionedTlsEndpoints;
}

template <>
constexpr uint16_t DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::kMaxPerEndpoint()
{
    return UINT16_MAX;
}

template <>
CHIP_ERROR DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::SerializeId(
    TLV::TLVWriter & writer, const TlsEndpointId & id)
{
    return writer.Put(TLV::ContextTag(TagEndpoint::kTlsEndpointId), id.mEndpointId);
}

template <>
CHIP_ERROR DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::DeserializeId(
    TLV::TLVReader & reader, TlsEndpointId & id)
{
    ReturnErrorOnFailure(reader.Next(TLV::ContextTag(TagEndpoint::kTlsEndpointId)));
    return reader.Get(id.mEndpointId);
}

template <>
CHIP_ERROR DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::SerializeData(
    TLV::TLVWriter & writer, const TLSClientManagementDelegate::EndpointStructType & data)
{
    return data.EncodeForRead(writer, TLV::ContextTag(TagEndpoint::kEndpointPayload), data.GetFabricIndex());
}

template <>
CHIP_ERROR DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::DeserializeData(
    TLV::TLVReader & reader, TLSClientManagementDelegate::EndpointStructType & data)
{
    ReturnErrorOnFailure(reader.Next(TLV::kTLVType_Structure, TLV::ContextTag(TagEndpoint::kEndpointPayload)));
    return data.Decode(reader);
}

template <>
void DefaultSerializer<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>::Clear(
    TLSClientManagementDelegate::EndpointStructType & data)
{
    data = {};
}

} // namespace chip::app::Storage

template class chip::app::Storage::FabricTableImpl<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>;

namespace chip {
namespace app {
namespace Clusters {

CHIP_ERROR DefaultTLSClientManagementDelegate::Init(PersistentStorageDelegate & storage)
{
    mStorage = &storage;
    mProvisioned.SetEndpoint(mEndpointId);
    CHIP_ERROR err = mProvisioned.Init(storage);
    if (err != CHIP_NO_ERROR)
    {
        mStorage = nullptr;
    }
    return err;
}

void DefaultTLSClientManagementDelegate::Finish()
{
    mProvisioned.Finish();
    mStorage = nullptr;
}

CHIP_ERROR DefaultTLSClientManagementDelegate::ForEachEndpoint(EndpointId matterEndpoint, FabricIndex fabric,
                                                               LoadedEndpointCallback callback)
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_ERROR_INTERNAL);
    VerifyOrReturnError(mStorage != nullptr, CHIP_ERROR_INCORRECT_STATE);

    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnError(endpoint, CHIP_ERROR_NO_MEMORY);
    return mProvisioned.IterateEntries(fabric, endpoint->mBuffer, [&](auto & iterator) {
        InnerIterator innerIter(iterator);
        while (innerIter.Next(endpoint->mEndpoint))
        {
            ReturnErrorOnFailure(callback(endpoint->mEndpoint));
        }
        return CHIP_NO_ERROR;
    });
}

ClusterStatusCode DefaultTLSClientManagementDelegate::ProvisionEndpoint(
    EndpointId matterEndpoint, FabricIndex fabric,
    const TlsClientManagement::Commands::ProvisionEndpoint::DecodableType & provisionReq, uint16_t & endpointID)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, ClusterStatusCode(Status::ConstraintError));
    VerifyOrReturnValue(mStorage != nullptr, ClusterStatusCode(Status::Failure));
    VerifyOrReturnValue(provisionReq.endpointID.IsNull() || provisionReq.endpointID.Value() != kUndefinedTlsEndpointId,
                        ClusterStatusCode(Status::ConstraintError));

    uint16_t numInFabric = 0;

    ClusterStatusCode installedCheck(Status::Failure);
    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnValue(endpoint, ClusterStatusCode(Status::ResourceExhausted));
    CHIP_ERROR entryCheck = mProvisioned.IterateEntries(fabric, endpoint->mBuffer, [&](auto & iterator) {
        InnerIterator innerIter(iterator);
        while (innerIter.Next(endpoint->mEndpoint))
        {
            numInFabric++;
            auto & endpointStruct = endpoint->mEndpoint;
            if (endpointStruct.hostname.data_equal(provisionReq.hostname) && (endpointStruct.port == provisionReq.port) &&
                (provisionReq.endpointID.IsNull() || provisionReq.endpointID.Value() != endpointStruct.endpointID))
            {
                installedCheck =
                    ClusterStatusCode::ClusterSpecificFailure(TlsClientManagement::StatusCodeEnum::kEndpointAlreadyInstalled);
                return CHIP_ERROR_BAD_REQUEST;
            }
        }
        return CHIP_NO_ERROR;
    });
    VerifyOrReturnValue(entryCheck == CHIP_NO_ERROR, installedCheck);

    UniquePtr<GlobalEndpointData> newGlobalData;
    uint8_t existingRefCount  = 0;
    uint16_t targetEndpointId = kUndefinedTlsEndpointId;
    if (provisionReq.endpointID.IsNull())
    {
        VerifyOrReturnValue(mTLSClientManagementCluster != nullptr, ClusterStatusCode(Status::Failure));
        VerifyOrReturnValue(numInFabric < mTLSClientManagementCluster->GetMaxProvisioned(),
                            ClusterStatusCode(Status::ResourceExhausted));
        EndpointSerializer::Clear(endpoint->mEndpoint);

        newGlobalData.reset(New<GlobalEndpointData>(mEndpointId));
        VerifyOrReturnValue(newGlobalData, ClusterStatusCode(Status::ResourceExhausted));
        ReturnValueOnFailure(newGlobalData->Load(mStorage), ClusterStatusCode(Status::Failure));

        uint16_t nextId = 0;
        ReturnValueOnFailure(newGlobalData->GetNextId(fabric, nextId), ClusterStatusCode(Status::ResourceExhausted));
        endpoint->mEndpoint.endpointID = nextId;
        targetEndpointId               = nextId;
    }
    else
    {
        TlsEndpointId localId(provisionReq.endpointID.Value());
        CHIP_ERROR getErr = mProvisioned.GetTableEntry(fabric, localId, endpoint->mEndpoint, endpoint->mBuffer);
        VerifyOrReturnValue(getErr != CHIP_ERROR_NOT_FOUND, ClusterStatusCode(Status::NotFound));
        VerifyOrReturnValue(getErr == CHIP_NO_ERROR, ClusterStatusCode(Status::Failure));
        existingRefCount = endpoint->mEndpoint.referenceCount;
        targetEndpointId = provisionReq.endpointID.Value();
    }

    auto & endpointStruct         = endpoint->mEndpoint;
    endpointStruct.hostname       = provisionReq.hostname;
    endpointStruct.port           = provisionReq.port;
    endpointStruct.caid           = provisionReq.caid;
    endpointStruct.ccdid          = provisionReq.ccdid;
    endpointStruct.referenceCount = existingRefCount;
    endpointStruct.SetFabricIndex(fabric);

    TlsEndpointId localId(targetEndpointId);
    CHIP_ERROR saveErr = mProvisioned.SetTableEntry(fabric, localId, endpointStruct, endpoint->mBuffer);
    if (saveErr == CHIP_ERROR_NO_MEMORY || saveErr == CHIP_ERROR_BUFFER_TOO_SMALL)
    {
        return ClusterStatusCode(Status::ResourceExhausted);
    }
    VerifyOrReturnValue(saveErr == CHIP_NO_ERROR, ClusterStatusCode(Status::Failure));

    if (newGlobalData)
    {
        CHIP_ERROR globalSaveErr = newGlobalData->Save(mStorage);
        if (globalSaveErr != CHIP_NO_ERROR)
        {
            LogErrorOnFailure(mProvisioned.RemoveTableEntry(fabric, localId));
            return ClusterStatusCode(Status::Failure);
        }
    }

    endpointID = targetEndpointId;
    return ClusterStatusCode(Status::Success);
}

CHIP_ERROR DefaultTLSClientManagementDelegate::FindProvisionedEndpointByID(EndpointId matterEndpoint, FabricIndex fabric,
                                                                           uint16_t endpointID, LoadedEndpointCallback callback)
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_ERROR_INTERNAL);
    VerifyOrReturnError(mStorage != nullptr, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(endpointID != kUndefinedTlsEndpointId, CHIP_ERROR_INVALID_ARGUMENT);

    TlsEndpointId localId(endpointID);
    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnError(endpoint, CHIP_ERROR_NO_MEMORY);
    ReturnErrorOnFailure(mProvisioned.GetTableEntry(fabric, localId, endpoint->mEndpoint, endpoint->mBuffer));
    return callback(endpoint->mEndpoint);
}

Status DefaultTLSClientManagementDelegate::RemoveProvisionedEndpointByID(EndpointId matterEndpoint, FabricIndex fabric,
                                                                         uint16_t endpointID)
{
    VerifyOrReturnValue(matterEndpoint == mEndpointId, Status::ConstraintError);
    VerifyOrReturnValue(mStorage != nullptr, Status::Failure);
    VerifyOrReturnValue(endpointID != kUndefinedTlsEndpointId, Status::ConstraintError);

    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnValue(endpoint, Status::ResourceExhausted);
    TlsEndpointId localId(endpointID);
    CHIP_ERROR result = mProvisioned.GetTableEntry(fabric, localId, endpoint->mEndpoint, endpoint->mBuffer);
    VerifyOrReturnValue(result != CHIP_ERROR_NOT_FOUND, Status::NotFound);
    VerifyOrReturnValue(result == CHIP_NO_ERROR, Status::Failure);
    VerifyOrReturnValue(endpoint->mEndpoint.referenceCount == 0, Status::InvalidInState);

    UniquePtr<GlobalEndpointData> globalData(New<GlobalEndpointData>(matterEndpoint));
    VerifyOrReturnValue(globalData, Status::ResourceExhausted);
    ReturnValueOnFailure(globalData->Load(mStorage), Status::Failure);
    result = globalData->Remove(*mStorage, mProvisioned, fabric, endpointID);
    VerifyOrReturnValue(result != CHIP_ERROR_NOT_FOUND, Status::NotFound);
    VerifyOrReturnValue(result == CHIP_NO_ERROR, Status::Failure);

    return Status::Success;
}

CHIP_ERROR DefaultTLSClientManagementDelegate::RootCertCanBeRemoved(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCAID id)
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_ERROR_INTERNAL);
    VerifyOrReturnError(mStorage != nullptr, CHIP_ERROR_INCORRECT_STATE);

    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnError(endpoint, CHIP_ERROR_NO_MEMORY);
    return mProvisioned.IterateEntries(fabric, endpoint->mBuffer, [&](auto & iterator) {
        InnerIterator innerIter(iterator);
        while (innerIter.Next(endpoint->mEndpoint))
        {
            VerifyOrReturnError(endpoint->mEndpoint.caid != id, CHIP_ERROR_BAD_REQUEST);
        }
        return CHIP_NO_ERROR;
    });
}

CHIP_ERROR DefaultTLSClientManagementDelegate::ClientCertCanBeRemoved(EndpointId matterEndpoint, FabricIndex fabric,
                                                                      Tls::TLSCCDID id)
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_ERROR_INTERNAL);
    VerifyOrReturnError(mStorage != nullptr, CHIP_ERROR_INCORRECT_STATE);

    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnError(endpoint, CHIP_ERROR_NO_MEMORY);
    return mProvisioned.IterateEntries(fabric, endpoint->mBuffer, [&](auto & iterator) {
        InnerIterator innerIter(iterator);
        while (innerIter.Next(endpoint->mEndpoint))
        {
            VerifyOrReturnError(endpoint->mEndpoint.ccdid != id, CHIP_ERROR_BAD_REQUEST);
        }
        return CHIP_NO_ERROR;
    });
}

void DefaultTLSClientManagementDelegate::RemoveFabric(FabricIndex fabric)
{
    VerifyOrReturn(mStorage != nullptr);
    DataModel::Provider * provider =
        mTLSClientManagementCluster != nullptr ? mTLSClientManagementCluster->GetDataModelProvider() : nullptr;
    VerifyOrReturn(provider != nullptr, ChipLogError(AppServer, "No data model provider on fabric removal."));

    LogErrorOnFailure(mProvisioned.RemoveFabric(*provider, fabric));

    UniquePtr<GlobalEndpointData> globalData(New<GlobalEndpointData>(mEndpointId));
    VerifyOrReturn(globalData, ChipLogError(AppServer, "Failed to allocate GlobalEndpointData on fabric removal"));
    ReturnAndLogOnFailure(globalData->Load(mStorage), AppServer, "Failed to load GlobalEndpointData on fabric removal");

    // Not having endpoint data for a fabric is not an error; the fabric may never
    // have had TLS endpoints provisioned.
    ReturnAndLogOnFailure(globalData->RemoveAll(*mStorage, fabric).NoErrorIf(CHIP_ERROR_NOT_FOUND), AppServer,
                          "Failure clearing TLS endpoint data for fabric");
}

CHIP_ERROR DefaultTLSClientManagementDelegate::MutateEndpointReferenceCount(EndpointId matterEndpoint, FabricIndex fabric,
                                                                            uint16_t endpointID, int8_t delta)
{
    VerifyOrReturnError(matterEndpoint == mEndpointId, CHIP_ERROR_INTERNAL);
    VerifyOrReturnError(mStorage != nullptr, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(endpointID != kUndefinedTlsEndpointId, CHIP_ERROR_INVALID_ARGUMENT);

    UniquePtr<BufferedEndpoint> endpoint(New<BufferedEndpoint>());
    VerifyOrReturnError(endpoint, CHIP_ERROR_NO_MEMORY);
    TlsEndpointId localId(endpointID);
    ReturnErrorOnFailure(mProvisioned.GetTableEntry(fabric, localId, endpoint->mEndpoint, endpoint->mBuffer));

    const int16_t updated = static_cast<int16_t>(endpoint->mEndpoint.referenceCount) + static_cast<int16_t>(delta);
    uint8_t newCount      = 0;
    if (updated >= 0)
    {
        VerifyOrReturnError(updated <= UINT8_MAX, CHIP_ERROR_INVALID_ARGUMENT);
        newCount = static_cast<uint8_t>(updated);
    }

    if (newCount == endpoint->mEndpoint.referenceCount)
    {
        return CHIP_NO_ERROR;
    }

    endpoint->mEndpoint.referenceCount = newCount;

    // Copy hostname out of endpoint->mBuffer before SetTableEntry reuses mBuffer for serialization.
    uint8_t hostnameCopy[kSpecMaxHostname];
    const size_t hostnameLen = endpoint->mEndpoint.hostname.size();
    VerifyOrReturnError(hostnameLen <= sizeof(hostnameCopy), CHIP_ERROR_BUFFER_TOO_SMALL);
    if (hostnameLen > 0)
    {
        memcpy(hostnameCopy, endpoint->mEndpoint.hostname.data(), hostnameLen);
    }
    endpoint->mEndpoint.hostname = ByteSpan(hostnameCopy, hostnameLen);

    ReturnErrorOnFailure(mProvisioned.SetTableEntry(fabric, localId, endpoint->mEndpoint, endpoint->mBuffer));
    NotifyProvisionedEndpointsChanged();
    return CHIP_NO_ERROR;
}

} // namespace Clusters
} // namespace app
} // namespace chip
