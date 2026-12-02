/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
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

#include <array>

#include <app/AppConfig.h>
#include <app/CASESessionManager.h>
#include <app/InteractionModelEngine.h>
#include <app/clusters/time-synchronization-server/DefaultTimeSyncDelegate.h>
#include <app/clusters/time-synchronization-server/TimeSynchronizationCluster.h>
#include <app/clusters/time-synchronization-server/time-synchronization-delegate.h>
#include <app/server-cluster/ServerClusterInterfaceRegistry.h>
#include <clusters/TimeSynchronization/ClusterId.h>
#include <data-model-providers/codedriven/CodeDrivenDataModelProvider.h>
#include <device/types/root-node/RootNode.h>
#include <lib/core/CHIPError.h>
#include <lib/core/DataModelTypes.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/Span.h>

namespace chip {
namespace app {

/// Feature policy that adds the Time Synchronization cluster to the root endpoint.
///
/// Uses `Context::delegate` when non-null, falling back to an owned
/// `DefaultTimeSyncDelegate`. `Feature::kTimeSyncClient` is only honored when
/// `TIME_SYNC_ENABLE_TSC_FEATURE` is enabled, in which case the `TimeSynchronization`
/// client cluster (`0x0038`) is also advertised on Endpoint 0.
class TimeSynchronizationFeature
{
public:
    static constexpr bool kTscFeatureEnabled = (TIME_SYNC_ENABLE_TSC_FEATURE != 0);

    static BitFlags<Clusters::TimeSynchronization::Feature> DefaultFeatures()
    {
        BitFlags<Clusters::TimeSynchronization::Feature> features;
        features.Set(Clusters::TimeSynchronization::Feature::kTimeZone);
        features.Set(Clusters::TimeSynchronization::Feature::kNTPClient);
        if constexpr (kTscFeatureEnabled)
        {
            features.Set(Clusters::TimeSynchronization::Feature::kTimeSyncClient);
        }
        return features;
    }

    static Clusters::TimeSynchronizationCluster::OptionalAttributeSet DefaultOptionalAttributes()
    {
        Clusters::TimeSynchronizationCluster::OptionalAttributeSet attrs;
        attrs.Set<Clusters::TimeSynchronization::Attributes::TimeSource::Id>();
        return attrs;
    }

    struct Context
    {
        bool enabled = true;
        CASESessionManager & caseSessionManager;
        InteractionModelEngine & interactionModelEngine;
        Clusters::TimeSynchronization::Delegate * delegate                                     = nullptr;
        BitFlags<Clusters::TimeSynchronization::Feature> features                              = DefaultFeatures();
        Clusters::TimeSynchronizationCluster::OptionalAttributeSet optionalAttributes          = DefaultOptionalAttributes();
    };

    explicit TimeSynchronizationFeature(const Context & context) : mContext(context) {}

    static constexpr std::array<DataModel::DeviceTypeEntry, 0> kExtraDeviceTypes{};
    static constexpr auto kExtraClientClusters = []() {
        if constexpr (kTscFeatureEnabled)
        {
            return std::array<ClusterId, 1>{ Clusters::TimeSynchronization::Id };
        }
        else
        {
            return std::array<ClusterId, 0>{};
        }
    }();

    Span<const ClusterId> ExtraClientClusters() const
    {
        if constexpr (kTscFeatureEnabled)
        {
            if (mContext.features.Has(Clusters::TimeSynchronization::Feature::kTimeSyncClient))
            {
                return Span<const ClusterId>(kExtraClientClusters.data(), kExtraClientClusters.size());
            }
        }
        return {};
    }

    CHIP_ERROR RegisterFeatureClusters(EndpointId endpointId, CodeDrivenDataModelProvider & provider,
                                       RootNode::Context & rootContext,
                                       Clusters::GeneralCommissioningCluster & generalCommissioning);

    void UnregisterFeatureClusters(CodeDrivenDataModelProvider & provider);

    bool IsEnabled() const { return mContext.enabled; }
    Clusters::TimeSynchronizationCluster & Cluster()
    {
        VerifyOrDie(mTimeSyncCluster.IsConstructed());
        return mTimeSyncCluster.Cluster();
    }

private:
    Context mContext;
    Clusters::TimeSynchronization::DefaultTimeSyncDelegate mDefaultDelegate;
    LazyRegisteredServerCluster<Clusters::TimeSynchronizationCluster> mTimeSyncCluster;
};

} // namespace app
} // namespace chip
