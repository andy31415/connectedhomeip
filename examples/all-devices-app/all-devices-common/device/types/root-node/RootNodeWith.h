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
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

#include <device/types/root-node/RootNode.h>
#include <device/types/root-node/RootNodeFeatures.h>
#include <lib/core/DataModelTypes.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/Span.h>

namespace chip {
namespace app {

namespace detail {

template <typename Feature, typename = void>
struct FeatureEnabledTraits
{
    static bool IsEnabled(const Feature &) { return true; }
};

template <typename Feature>
struct FeatureEnabledTraits<Feature, std::void_t<decltype(std::declval<const Feature &>().IsEnabled())>>
{
    static bool IsEnabled(const Feature & feature) { return feature.IsEnabled(); }
};

template <typename Feature, typename = void>
struct FeatureExtraDeviceTypesTraits
{
    static Span<const DataModel::DeviceTypeEntry> Get(const Feature & feature)
    {
        if (!FeatureEnabledTraits<Feature>::IsEnabled(feature))
        {
            return {};
        }
        return Span<const DataModel::DeviceTypeEntry>(Feature::kExtraDeviceTypes.data(), Feature::kExtraDeviceTypes.size());
    }
};

template <typename Feature>
struct FeatureExtraDeviceTypesTraits<Feature, std::void_t<decltype(std::declval<const Feature &>().ExtraDeviceTypes())>>
{
    static Span<const DataModel::DeviceTypeEntry> Get(const Feature & feature)
    {
        if (!FeatureEnabledTraits<Feature>::IsEnabled(feature))
        {
            return {};
        }
        return feature.ExtraDeviceTypes();
    }
};

template <typename Feature, typename = void>
struct FeatureExtraClientClustersTraits
{
    static Span<const ClusterId> Get(const Feature & feature)
    {
        if (!FeatureEnabledTraits<Feature>::IsEnabled(feature))
        {
            return {};
        }
        return Span<const ClusterId>(Feature::kExtraClientClusters.data(), Feature::kExtraClientClusters.size());
    }
};

template <typename Feature>
struct FeatureExtraClientClustersTraits<Feature, std::void_t<decltype(std::declval<const Feature &>().ExtraClientClusters())>>
{
    static Span<const ClusterId> Get(const Feature & feature)
    {
        if (!FeatureEnabledTraits<Feature>::IsEnabled(feature))
        {
            return {};
        }
        return feature.ExtraClientClusters();
    }
};

} // namespace detail

/// Root Node endpoint with a compile-time-selectable set of optional features.
///
/// Each `Feature` type must satisfy the policy contract described in
/// `RootNodeFeatures.h`. Capacity for extra device types and client clusters is
/// bounded at compile time so no heap allocation is needed, while features that
/// expose `IsEnabled()` or `ExtraDeviceTypes()` / `ExtraClientClusters()` only
/// advertise their entries when enabled at runtime.
///
/// Feature registration runs in declaration order after the base clusters have
/// been registered but before the endpoint is added to the provider, so
/// AddCluster never targets an already-registered endpoint. Unregistration
/// removes the endpoint/descriptor first, then unregisters features in reverse
/// declaration order, and finally tears down the base root clusters.
///
/// Example:
/// @code
///   using WifiRootNode = RootNodeWith<WifiFeature>;
///   using WifiOtaRootNode = RootNodeWith<WifiFeature, OtaFeature>;
/// @endcode
template <typename... Features>
class RootNodeWith : public RootNode
{
public:
    RootNodeWith(const Context & context, const typename Features::Context &... featureContexts) :
        RootNode(context), mFeatures(featureContexts...)
    {
        BuildEndpointMetadata(std::index_sequence_for<Features...>{});
    }
    ~RootNodeWith() override = default;

    template <typename Feature>
    Feature & GetFeature()
    {
        return std::get<Feature>(mFeatures);
    }

    template <typename Feature>
    const Feature & GetFeature() const
    {
        return std::get<Feature>(mFeatures);
    }

    using RootNode::Register;
    CHIP_ERROR Register(EndpointId endpoint, CodeDrivenDataModelProvider & provider, EndpointComposition composition = {}) override
    {
        VerifyOrReturnError(mEndpointId == kInvalidEndpointId, CHIP_ERROR_INCORRECT_STATE);
        DeviceRegistrationTransaction transaction(*this, provider);
        ReturnErrorOnFailure(RootNode::RegisterRootClusters(endpoint, provider, composition));
        ReturnErrorOnFailure(RegisterFeaturesImpl(endpoint, provider, std::index_sequence_for<Features...>{}));
        ReturnErrorOnFailure(provider.AddEndpoint(mEndpointRegistration));
        transaction.Commit();
        return CHIP_NO_ERROR;
    }

    void Unregister(CodeDrivenDataModelProvider & provider) override
    {
        UnregisterDescriptor(provider);
        UnregisterFeaturesImpl(provider, std::index_sequence_for<Features...>{});
        RootNode::UnregisterRootClusters(provider);
    }

    CHIP_ERROR ClientClusters(ReadOnlyBufferBuilder<ClusterId> & out) const override
    {
        if (mClientClustersCount == 0)
        {
            return CHIP_NO_ERROR;
        }
        return out.ReferenceExisting(Span<const ClusterId>(mClientClustersStorage.data(), mClientClustersCount));
    }

private:
    static constexpr std::size_t kMaxDeviceTypes    = (1u + ... + Features::kExtraDeviceTypes.size());
    static constexpr std::size_t kMaxClientClusters = (0u + ... + Features::kExtraClientClusters.size());

    template <std::size_t... I>
    void BuildEndpointMetadata(std::index_sequence<I...>)
    {
        mDeviceTypesStorage[0] = Device::Type::kRootNode;
        mDeviceTypesCount      = 1;
        mClientClustersCount   = 0;

        auto appendForFeature = [&](const auto & feature) {
            using FeatureType = std::decay_t<decltype(feature)>;
            for (const auto & dt : detail::FeatureExtraDeviceTypesTraits<FeatureType>::Get(feature))
            {
                VerifyOrDie(mDeviceTypesCount < kMaxDeviceTypes);
                mDeviceTypesStorage[mDeviceTypesCount++] = dt;
            }
            for (const ClusterId cid : detail::FeatureExtraClientClustersTraits<FeatureType>::Get(feature))
            {
                VerifyOrDie(mClientClustersCount < kMaxClientClusters);
                mClientClustersStorage[mClientClustersCount++] = cid;
            }
        };
        (appendForFeature(std::get<I>(mFeatures)), ...);

        mDeviceTypes = Span<const DataModel::DeviceTypeEntry>(mDeviceTypesStorage.data(), mDeviceTypesCount);
    }

    template <std::size_t... I>
    CHIP_ERROR RegisterFeaturesImpl(EndpointId endpoint, CodeDrivenDataModelProvider & provider, std::index_sequence<I...>)
    {
        CHIP_ERROR err = CHIP_NO_ERROR;
        auto attempt   = [&](auto & feature) {
            if (err == CHIP_NO_ERROR)
            {
                err = feature.RegisterFeatureClusters(endpoint, provider, mContext, GeneralCommissioning());
            }
        };
        (attempt(std::get<I>(mFeatures)), ...);
        return err;
    }

    template <std::size_t... I>
    void UnregisterFeaturesImpl(CodeDrivenDataModelProvider & provider, std::index_sequence<I...>)
    {
        (std::get<sizeof...(Features) - 1 - I>(mFeatures).UnregisterFeatureClusters(provider), ...);
    }

    std::tuple<Features...> mFeatures;
    std::array<DataModel::DeviceTypeEntry, kMaxDeviceTypes> mDeviceTypesStorage{};
    std::size_t mDeviceTypesCount = 0;
    std::array<ClusterId, kMaxClientClusters> mClientClustersStorage{};
    std::size_t mClientClustersCount = 0;
};

} // namespace app
} // namespace chip
