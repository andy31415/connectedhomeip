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
#include <device/types/snapshot-camera/SnapshotCamera.h>

#include <device/capabilities/camera-av-stream-management/SnapshotCapabilityConfig.h>
#include <devices/Types.h>
#include <lib/support/CodeUtils.h>

#include <algorithm>
#include <limits>

using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

SnapshotCamera::Config SnapshotCamera::ConfigFrom(const CameraMediaCapabilities & capabilities)
{
    Config config;
    config.features.ClearAll();
    config.maxConcurrentEncoders = capabilities.maxConcurrentEncoders;
    config.maxContentBufferSize  = capabilities.maxContentBufferSize;
    config.maxNetworkBandwidth   = capabilities.maxNetworkBandwidth;
    config.supportedStreamUsages = { Clusters::Globals::StreamUsageEnum::kLiveView };
    config.streamUsagePriorities = { Clusters::Globals::StreamUsageEnum::kLiveView };

    if (capabilities.supportsPrivacy)
    {
        config.features.Set(Feature::kPrivacy);
    }

    if (capabilities.snapshot.has_value())
    {
        const auto & s = *capabilities.snapshot;
        config.features.Set(Feature::kSnapshot);
        if (capabilities.maxEncodedPixelRate.has_value())
        {
            config.maxEncodedPixelRate = *capabilities.maxEncodedPixelRate;
        }
        else if (config.maxConcurrentEncoders > 0 || s.requiresEncodedPixels)
        {
            const uint64_t rate        = static_cast<uint64_t>(s.maxWidth) * s.maxHeight * s.maxFps;
            config.maxEncodedPixelRate = static_cast<uint32_t>(std::min<uint64_t>(rate, std::numeric_limits<uint32_t>::max()));
        }

        AppendSnapshotCapabilities(s, config.snapshotCapabilities, config.availableSnapshotStreams);
    }

    return config;
}

SnapshotCamera::SnapshotCamera(const Context & context, const Config & config) :
    SingleEndpoint(Span<const DataModel::DeviceTypeEntry>(&Device::Type::kSnapshotCamera, 1)),
    mMediaController(&context.mediaController), mConfig(config)
{}

SnapshotCamera::SnapshotCamera(const DelegateContext & context, const Config & config) :
    SingleEndpoint(Span<const DataModel::DeviceTypeEntry>(&Device::Type::kSnapshotCamera, 1)),
    mCustomAvsmDelegate(&context.avsmDelegate), mConfig(config)
{}

CHIP_ERROR SnapshotCamera::Register(chip::EndpointId endpoint, CodeDrivenDataModelProvider & provider,
                                    EndpointComposition composition)
{
    VerifyOrReturnError(mEndpointId == kInvalidEndpointId, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(mConfig.features.Has(Feature::kSnapshot) && !mConfig.features.HasAny(Feature::kVideo, Feature::kAudio),
                        CHIP_ERROR_INVALID_ARGUMENT);
    VerifyOrReturnError(!mConfig.snapshotCapabilities.empty() && !mConfig.supportedStreamUsages.empty() &&
                            !mConfig.streamUsagePriorities.empty(),
                        CHIP_ERROR_INVALID_ARGUMENT);

    DeviceRegistrationTransaction transaction(*this, provider);

    ReturnErrorOnFailure(RegisterDescriptor(endpoint, provider, composition));

    CameraAVStreamManagementDelegate * avsmDelegate = mCustomAvsmDelegate;
    if (mMediaController != nullptr)
    {
        mDefaultAvsmDelegate.emplace(*mMediaController,
                                     DefaultCameraAVStreamManagementDelegate::Config{
                                         .availableSnapshotStreams = mConfig.availableSnapshotStreams,
                                     });
        avsmDelegate = &*mDefaultAvsmDelegate;
    }

    VerifyOrDie(avsmDelegate != nullptr);

    mCameraAVStreamMgmtCluster.Create(CameraAVStreamManagementCluster::InitArguments{
        .delegate                = *avsmDelegate,
        .endpointId              = endpoint,
        .features                = mConfig.features,
        .optionalAttrs           = mConfig.optionalAttrs,
        .maxConcurrentEncoders   = mConfig.maxConcurrentEncoders,
        .maxEncodedPixelRate     = mConfig.maxEncodedPixelRate,
        .nightVisionUsesInfrared = mConfig.nightVisionUsesInfrared,
        .maxContentBufferSize    = mConfig.maxContentBufferSize,
        .snapshotCapabilities    = mConfig.snapshotCapabilities,
        .maxNetworkBandwidth     = mConfig.maxNetworkBandwidth,
        .supportedStreamUsages   = mConfig.supportedStreamUsages,
        .streamUsagePriorities   = mConfig.streamUsagePriorities,
        .defaultAttributeValues  = mConfig.defaultAttributeValues,
    });
    ReturnErrorOnFailure(provider.AddCluster(mCameraAVStreamMgmtCluster.Registration()));

    ReturnErrorOnFailure(RegisterOptionalClusters(endpoint, provider));

    ReturnErrorOnFailure(provider.AddEndpoint(mEndpointRegistration));
    transaction.Commit();
    return CHIP_NO_ERROR;
}

void SnapshotCamera::Unregister(CodeDrivenDataModelProvider & provider)
{
    if (mDefaultAvsmDelegate.has_value())
    {
        mDefaultAvsmDelegate->Shutdown();
    }

    UnregisterDescriptor(provider);
    UnregisterOptionalClusters(provider);

    if (mCameraAVStreamMgmtCluster.IsConstructed())
    {
        LogErrorOnFailure(provider.RemoveCluster(&mCameraAVStreamMgmtCluster.Cluster()));
        mCameraAVStreamMgmtCluster.Destroy();
    }
    mDefaultAvsmDelegate.reset();
}

Clusters::CameraAvStreamManagement::CameraAVStreamManagementCluster & SnapshotCamera::CameraAVStreamManagementCluster()
{
    VerifyOrDie(mCameraAVStreamMgmtCluster.IsConstructed());
    return mCameraAVStreamMgmtCluster.Cluster();
}

} // namespace app
} // namespace chip
