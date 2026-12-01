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
#include <device/types/camera/Camera.h>

#include <clusters/WebRTCTransportRequestor/ClusterId.h>
#include <devices/Types.h>
#include <lib/support/CodeUtils.h>

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

namespace {
constexpr ClusterId kMandatoryClientClusters[] = { WebRTCTransportRequestor::Id };
} // namespace

Camera::Camera(const Context & context, const Config & config) :
    SingleEndpoint(Span<const DataModel::DeviceTypeEntry>(&Device::Type::kCamera, 1)), mFabricTable(context.fabricTable),
    mMediaPipelineConfig(MediaPipelineConfig{
        .mediaController          = &context.mediaController,
        .peerConnectionFactory    = &context.peerConnectionFactory,
        .caseSessionManager       = &context.caseSessionManager,
        .timerDelegate            = &context.timerDelegate,
        .isUtcTimeNull            = context.isUtcTimeNull,
        .maxConcurrentSessions    = context.maxConcurrentSessions,
        .connectionTimeoutSeconds = context.connectionTimeoutSeconds,
        .deferredOffer            = context.deferredOffer,
    }),
    mConfig(config)
{}

Camera::Camera(const DelegateContext & context, const Config & config) :
    SingleEndpoint(Span<const DataModel::DeviceTypeEntry>(&Device::Type::kCamera, 1)), mFabricTable(context.fabricTable),
    mCustomAvsmDelegate(&context.avsmDelegate), mCustomWebrtcDelegate(&context.webrtcDelegate), mConfig(config)
{}

Camera::~Camera()
{
    DetachDefaultDelegates();
}

void Camera::DetachDefaultDelegates()
{
    if (mDefaultAvsmDelegate.has_value())
    {
        mDefaultAvsmDelegate->SetPrivacyObserver(nullptr);
    }
    if (mDefaultWebRTCDelegate.has_value())
    {
        // Clear cluster pointers before Shutdown() so teardown after provider.Shutdown()
        // cannot dereference a cleared cluster ServerClusterContext.
        mDefaultWebRTCDelegate->SetWebRTCTransportProvider(nullptr);
        mDefaultWebRTCDelegate->SetAvsmCluster(nullptr);
        mDefaultWebRTCDelegate->Shutdown();
    }
    if (mDefaultAvsmDelegate.has_value())
    {
        mDefaultAvsmDelegate->Shutdown();
    }
    if (mRequestorClient.has_value())
    {
        mRequestorClient->CancelAll();
    }
}

CHIP_ERROR Camera::Register(chip::EndpointId endpoint, CodeDrivenDataModelProvider & provider, EndpointComposition composition)
{
    VerifyOrReturnError(mEndpointId == kInvalidEndpointId, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(mConfig.features.HasAll(Feature::kVideo, Feature::kSnapshot), CHIP_ERROR_INVALID_ARGUMENT);
    VerifyOrReturnError(mConfig.maxConcurrentEncoders > 0 && mConfig.maxEncodedPixelRate > 0 &&
                            mConfig.videoSensorParams.sensorWidth > 0 && mConfig.videoSensorParams.sensorHeight > 0 &&
                            !mConfig.snapshotCapabilities.empty() && !mConfig.supportedStreamUsages.empty() &&
                            !mConfig.streamUsagePriorities.empty(),
                        CHIP_ERROR_INVALID_ARGUMENT);
    DeviceRegistrationTransaction transaction(*this, provider);

    ReturnErrorOnFailure(RegisterDescriptor(endpoint, provider, composition));

    CameraAVStreamManagementDelegate * avsmDelegate    = mCustomAvsmDelegate;
    WebRTCTransportProvider::Delegate * webrtcDelegate = mCustomWebrtcDelegate;

    if (mMediaPipelineConfig.has_value())
    {
        mRequestorClient.emplace(*mMediaPipelineConfig->caseSessionManager);
        mDefaultAvsmDelegate.emplace(*mMediaPipelineConfig->mediaController,
                                     DefaultCameraAVStreamManagementDelegate::Config{
                                         .availableVideoStreams    = mConfig.availableVideoStreams,
                                         .availableAudioStreams    = mConfig.availableAudioStreams,
                                         .availableSnapshotStreams = mConfig.availableSnapshotStreams,
                                     });
        mDefaultWebRTCDelegate.emplace(WebRTCTransportProvider::DefaultWebRTCTransportProviderDelegate::Context{
            .peerFactory              = *mMediaPipelineConfig->peerConnectionFactory,
            .requestorClient          = *mRequestorClient,
            .timerDelegate            = *mMediaPipelineConfig->timerDelegate,
            .avsmCluster              = nullptr,
            .isUtcTimeNull            = mMediaPipelineConfig->isUtcTimeNull,
            .maxConcurrentSessions    = mMediaPipelineConfig->maxConcurrentSessions,
            .connectionTimeoutSeconds = mMediaPipelineConfig->connectionTimeoutSeconds,
            .deferredOffer            = mMediaPipelineConfig->deferredOffer,
        });

        avsmDelegate   = &*mDefaultAvsmDelegate;
        webrtcDelegate = &*mDefaultWebRTCDelegate;
    }

    VerifyOrDie(avsmDelegate != nullptr && webrtcDelegate != nullptr);

    mCameraAVStreamMgmtCluster.Create(CameraAVStreamManagementCluster::InitArguments{
        .delegate                     = *avsmDelegate,
        .endpointId                   = endpoint,
        .features                     = mConfig.features,
        .optionalAttrs                = mConfig.optionalAttrs,
        .maxConcurrentEncoders        = mConfig.maxConcurrentEncoders,
        .maxEncodedPixelRate          = mConfig.maxEncodedPixelRate,
        .videoSensorParams            = mConfig.videoSensorParams,
        .nightVisionUsesInfrared      = mConfig.nightVisionUsesInfrared,
        .minViewPort                  = mConfig.minViewPort,
        .rateDistortionTradeOffPoints = mConfig.rateDistortionTradeOffPoints,
        .maxContentBufferSize         = mConfig.maxContentBufferSize,
        .microphoneCapabilities       = mConfig.microphoneCapabilities,
        .spkrCapabilities             = mConfig.speakerCapabilities,
        .twoWayTalkSupport            = mConfig.twoWayTalkSupport,
        .snapshotCapabilities         = mConfig.snapshotCapabilities,
        .maxNetworkBandwidth          = mConfig.maxNetworkBandwidth,
        .supportedStreamUsages        = mConfig.supportedStreamUsages,
        .streamUsagePriorities        = mConfig.streamUsagePriorities,
        .defaultAttributeValues       = mConfig.defaultAttributeValues,
    });
    mWebRTCProviderCluster.Create(endpoint, *webrtcDelegate, mFabricTable);

    // Wire cross-cluster links before AddEndpoint() so Startup() sees valid pointers if provider is already running.
    if (mDefaultWebRTCDelegate.has_value() && mDefaultAvsmDelegate.has_value())
    {
        mDefaultWebRTCDelegate->SetAvsmCluster(&mCameraAVStreamMgmtCluster.Cluster());
        mDefaultWebRTCDelegate->SetWebRTCTransportProvider(&mWebRTCProviderCluster.Cluster());
        mDefaultAvsmDelegate->SetPrivacyObserver(&*mDefaultWebRTCDelegate);
    }

    ReturnErrorOnFailure(provider.AddCluster(mCameraAVStreamMgmtCluster.Registration()));
    ReturnErrorOnFailure(provider.AddCluster(mWebRTCProviderCluster.Registration()));

    ReturnErrorOnFailure(RegisterAdditionalClusters(endpoint, provider));

    ReturnErrorOnFailure(provider.AddEndpoint(mEndpointRegistration));
    transaction.Commit();
    return CHIP_NO_ERROR;
}

void Camera::Unregister(CodeDrivenDataModelProvider & provider)
{
    DetachDefaultDelegates();
    UnregisterDescriptor(provider);
    UnregisterAdditionalClusters(provider);

    if (mWebRTCProviderCluster.IsConstructed())
    {
        LogErrorOnFailure(provider.RemoveCluster(&mWebRTCProviderCluster.Cluster()));
        mWebRTCProviderCluster.Destroy();
    }
    if (mCameraAVStreamMgmtCluster.IsConstructed())
    {
        LogErrorOnFailure(provider.RemoveCluster(&mCameraAVStreamMgmtCluster.Cluster()));
        mCameraAVStreamMgmtCluster.Destroy();
    }

    mDefaultWebRTCDelegate.reset();
    mDefaultAvsmDelegate.reset();
    mRequestorClient.reset();
}

CHIP_ERROR Camera::ClientClusters(ReadOnlyBufferBuilder<ClusterId> & out) const
{
    return out.ReferenceExisting(Span<const ClusterId>(kMandatoryClientClusters));
}

CameraAVStreamManagementCluster & Camera::CameraAVStreamManagementCluster()
{
    VerifyOrDie(mCameraAVStreamMgmtCluster.IsConstructed());
    return mCameraAVStreamMgmtCluster.Cluster();
}

WebRTCTransportProvider::WebRTCTransportProviderCluster & Camera::WebRTCTransportProviderCluster()
{
    VerifyOrDie(mWebRTCProviderCluster.IsConstructed());
    return mWebRTCProviderCluster.Cluster();
}

} // namespace app
} // namespace chip
