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
#pragma once

#include <cstdint>

#include <app/clusters/tls-client-management-server/TLSClientManagementCluster.h>
#include <app/storage/FabricTableImpl.h>
#include <lib/core/CHIPConfig.h>
#include <lib/core/CHIPError.h>
#include <lib/core/CHIPPersistentStorageDelegate.h>
#include <lib/core/DataModelTypes.h>
#include <protocols/interaction_model/StatusCode.h>

namespace chip {
namespace app {
namespace Clusters {
namespace Tls {

inline constexpr uint16_t kUndefinedTlsEndpointId    = 0xffff;
inline constexpr uint8_t kMaxProvisionedTlsEndpoints = CHIP_CONFIG_TLS_MAX_PROVISIONED_ENDPOINTS;

static_assert(kMaxProvisionedTlsEndpoints >= 5, "Per spec, kMaxProvisionedTlsEndpoints must be at least 5");
static_assert(kMaxProvisionedTlsEndpoints <= 254, "Per spec, kMaxProvisionedTlsEndpoints must be at most 254");

struct TlsEndpointId
{
    uint16_t mEndpointId = kUndefinedTlsEndpointId;

    TlsEndpointId() = default;
    explicit TlsEndpointId(uint16_t id) : mEndpointId(id) {}

    uint16_t & Value() { return mEndpointId; }
    const uint16_t & Value() const { return mEndpointId; }

    void Clear() { mEndpointId = kUndefinedTlsEndpointId; }

    bool IsValid() const { return (mEndpointId != kUndefinedTlsEndpointId); }

    bool operator==(const TlsEndpointId & other) const { return (mEndpointId == other.mEndpointId); }
    bool operator==(uint16_t other) const { return (mEndpointId == other); }
};

class TlsEndpointTable : public Storage::FabricTableImpl<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>
{
public:
    using Super = Storage::FabricTableImpl<TlsEndpointId, TLSClientManagementDelegate::EndpointStructType>;

    TlsEndpointTable() : Super(kMaxProvisionedTlsEndpoints, UINT16_MAX) {}
    ~TlsEndpointTable() override { Finish(); }
};

} // namespace Tls

/// Persistent delegate for `TLSClientManagementCluster` and
/// `Tls::CertificateDependencyChecker` without global singletons or ZAP dependencies.
class DefaultTLSClientManagementDelegate : public TLSClientManagementDelegate
{
public:
    explicit DefaultTLSClientManagementDelegate(EndpointId endpointId = kRootEndpointId) : mEndpointId(endpointId) {}
    ~DefaultTLSClientManagementDelegate() override = default;

    void SetEndpoint(EndpointId endpointId) { mEndpointId = endpointId; }

    CHIP_ERROR Init(PersistentStorageDelegate & storage) override;
    void Finish() override;

    CHIP_ERROR ForEachEndpoint(EndpointId matterEndpoint, FabricIndex fabric, LoadedEndpointCallback callback) override;

    Protocols::InteractionModel::ClusterStatusCode
    ProvisionEndpoint(EndpointId matterEndpoint, FabricIndex fabric,
                      const TlsClientManagement::Commands::ProvisionEndpoint::DecodableType & provisionReq,
                      uint16_t & endpointID) override;

    CHIP_ERROR FindProvisionedEndpointByID(EndpointId matterEndpoint, FabricIndex fabric, uint16_t endpointID,
                                           LoadedEndpointCallback callback) override;

    Protocols::InteractionModel::Status RemoveProvisionedEndpointByID(EndpointId matterEndpoint, FabricIndex fabric,
                                                                      uint16_t endpointID) override;

    CHIP_ERROR RootCertCanBeRemoved(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCAID id) override;
    CHIP_ERROR ClientCertCanBeRemoved(EndpointId matterEndpoint, FabricIndex fabric, Tls::TLSCCDID id) override;

    void RemoveFabric(FabricIndex fabric) override;

    CHIP_ERROR MutateEndpointReferenceCount(EndpointId matterEndpoint, FabricIndex fabric, uint16_t endpointID,
                                            int8_t delta) override;

private:
    CHIP_ERROR GetEndpointId(FabricIndex fabric, uint16_t & id);

    Tls::TlsEndpointTable mProvisioned;
    PersistentStorageDelegate * mStorage = nullptr;
    EndpointId mEndpointId               = kRootEndpointId;
};

} // namespace Clusters
} // namespace app
} // namespace chip
