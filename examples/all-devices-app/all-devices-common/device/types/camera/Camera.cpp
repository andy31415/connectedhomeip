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

#include <device/capabilities/camera-av-stream-management/SnapshotCapabilityConfig.h>
#include <clusters/WebRTCTransportRequestor/ClusterId.h>
#include <devices/Types.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <array>
#include <limits>

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

namespace {

constexpr ClusterId kMandatoryClientClusters[] = { WebRTCTransportRequestor::Id };

constexpr std::array<AudioCodecEnum, 1> kOpusAudioCodecs = { AudioCodecEnum::kOpus };

uint32_t ComputePixelRate(uint16_t width, uint16_t height, uint16_t fps)
{
    const uint64_t rate = static_cast<uint64_t>(width) * height * fps;
    return static_cast<uint32_t>(std::min<uint64_t>(rate, std::numeric_limits<uint32_t>::max()));
}

Span<const uint32_t> StaticSampleRateSpan(uint32_t sampleRate)
{
    static constexpr std::array<uint32_t, 1> k48k = { 48000 };
    static constexpr std::array<uint32_t, 1> k24k = { 24000 };
    static constexpr std::array<uint32_t, 1> k16k = { 16000 };
    static constexpr std::array<uint32_t, 1> k12k = { 12000 };
    static constexpr std::array<uint32_t, 1> k8k  = { 8000 };
    switch (sampleRate)
    {
    case 24000:
        return Span<const uint32_t>(k24k);
    case 16000:
        return Span<const uint32_t>(k16k);
    case 12000:
        return Span<const uint32_t>(k12k);
    case 8000:
        return Span<const uint32_t>(k8k);
    case 48000:
        return Span<const uint32_t>(k48k);
    default:
        ChipLogError(AppServer, "Camera::ConfigFrom: unsupported audio sample rate %lu, falling back to 48000 Hz",
                     static_cast<unsigned long>(sampleRate));
        return Span<const uint32_t>(k48k);
    }
}

Span<const uint8_t> StaticBitDepthSpan(uint8_t bitDepth)
{
    static constexpr std::array<uint8_t, 1> k32Bit = { 32 };
    static constexpr std::array<uint8_t, 1> k24Bit = { 24 };
    static constexpr std::array<uint8_t, 1> k16Bit = { 16 };
    static constexpr std::array<uint8_t, 1> k8Bit  = { 8 };
    switch (bitDepth)
    {
    case 32:
        return Span<const uint8_t>(k32Bit);
    case 24:
        return Span<const uint8_t>(k24Bit);
    case 8:
        return Span<const uint8_t>(k8Bit);
    case 16:
        return Span<const uint8_t>(k16Bit);
    default:
        ChipLogError(AppServer, "Camera::ConfigFrom: unsupported audio bit depth %u, falling back to 16-bit", bitDepth);
        return Span<const uint8_t>(k16Bit);
    }
}

} // namespace

Camera::Config Camera::ConfigFrom(const CameraMediaCapabilities & capabilities)
{
    Config config;
    config.features.ClearAll();
    config.maxConcurrentEncoders = capabilities.maxConcurrentEncoders;
    config.maxContentBufferSize  = capabilities.maxContentBufferSize;
    config.maxNetworkBandwidth   = capabilities.maxNetworkBandwidth;

    if (capabilities.supportsPrivacy)
    {
        config.features.Set(Feature::kPrivacy);
    }

    config.supportedStreamUsages = { Globals::StreamUsageEnum::kLiveView };
    if (capabilities.supportsRecordingUsage)
    {
        config.supportedStreamUsages.push_back(Globals::StreamUsageEnum::kRecording);
    }
    config.streamUsagePriorities = config.supportedStreamUsages;

    if (capabilities.video.has_value())
    {
        const auto & v = *capabilities.video;
        config.features.Set(Feature::kVideo);
        config.maxEncodedPixelRate =
            capabilities.maxEncodedPixelRate.value_or(ComputePixelRate(v.sensorWidth, v.sensorHeight, v.maxFps));

        VideoSensorParamsStruct sensorParams;
        sensorParams.sensorWidth  = v.sensorWidth;
        sensorParams.sensorHeight = v.sensorHeight;
        sensorParams.maxFPS       = v.maxFps;
        config.videoSensorParams  = sensorParams;

        config.minViewPort                     = { v.minWidth, v.minHeight };
        config.defaultAttributeValues.viewport = { 0, 0, v.sensorWidth, v.sensorHeight };

        RateDistortionTradeOffStruct tradeOff;
        tradeOff.codec         = VideoCodecEnum::kH264;
        tradeOff.resolution    = { v.sensorWidth, v.sensorHeight };
        tradeOff.minBitRate    = v.rateDistortionMinBitRate.value_or(v.minBitRate);
        config.rateDistortionTradeOffPoints.push_back(tradeOff);

        for (uint16_t streamId = 1; streamId <= capabilities.maxConcurrentEncoders; ++streamId)
        {
            VideoStreamStruct videoStream;
            videoStream.videoStreamID    = streamId;
            videoStream.streamUsage      = Globals::StreamUsageEnum::kLiveView;
            videoStream.videoCodec       = VideoCodecEnum::kH264;
            videoStream.minFrameRate     = 1;
            videoStream.maxFrameRate     = v.maxFps;
            videoStream.minResolution    = { v.minWidth, v.minHeight };
            videoStream.maxResolution    = { v.sensorWidth, v.sensorHeight };
            videoStream.minBitRate       = v.minBitRate;
            videoStream.maxBitRate       = v.maxBitRate;
            videoStream.keyFrameInterval = v.keyFrameIntervalMs;
            config.availableVideoStreams.push_back(videoStream);
        }
    }

    if (capabilities.audio.has_value())
    {
        const auto & a                = *capabilities.audio;
        const auto sampleRates        = StaticSampleRateSpan(a.sampleRate);
        const auto bitDepths          = StaticBitDepthSpan(a.bitDepth);
        config.features.Set(Feature::kAudio);

        AudioCapabilitiesStruct micCaps;
        micCaps.maxNumberOfChannels   = a.channels;
        micCaps.supportedCodecs       = Span<const AudioCodecEnum>(kOpusAudioCodecs);
        micCaps.supportedSampleRates  = sampleRates;
        micCaps.supportedBitDepths    = bitDepths;
        config.microphoneCapabilities = micCaps;

        AudioStreamStruct audioStream;
        audioStream.audioStreamID = 1;
        audioStream.streamUsage   = Globals::StreamUsageEnum::kLiveView;
        audioStream.audioCodec    = AudioCodecEnum::kOpus;
        audioStream.channelCount  = a.channels;
        audioStream.sampleRate    = sampleRates[0];
        audioStream.bitRate       = a.bitRate;
        audioStream.bitDepth      = bitDepths[0];
        config.availableAudioStreams.push_back(audioStream);
    }

    if (capabilities.snapshot.has_value())
    {
        const auto & s = *capabilities.snapshot;
        config.features.Set(Feature::kSnapshot);
        if (config.maxEncodedPixelRate == 0 && capabilities.maxEncodedPixelRate.has_value())
        {
            config.maxEncodedPixelRate = *capabilities.maxEncodedPixelRate;
        }
        AppendSnapshotCapabilities(s, config.snapshotCapabilities, config.availableSnapshotStreams);
    }

    return config;
}

Camera::Camera(const Context & context, const Config & config) :
    SingleEndpoint(Span<const DataModel::DeviceTypeEntry>(&Device::Type::kCamera, 1)), mFabricTable(context.fabricTable),
    mMediaPipelineConfig(MediaPipelineConfig{
        .mediaController          = &context.mediaController,
        .peerConnectionFactory    = &context.peerConnectionFactory,
        .caseSessionManager       = &context.caseSessionManager,
        .timerDelegate            = &context.timerDelegate,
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

    // Connect cross-cluster links before AddEndpoint() so Startup() sees valid pointers if provider is already running.
    if (mDefaultWebRTCDelegate.has_value() && mDefaultAvsmDelegate.has_value())
    {
        mDefaultWebRTCDelegate->SetAvsmCluster(&mCameraAVStreamMgmtCluster.Cluster());
        mDefaultWebRTCDelegate->SetWebRTCTransportProvider(&mWebRTCProviderCluster.Cluster());
        mDefaultAvsmDelegate->SetPrivacyObserver(&*mDefaultWebRTCDelegate);
    }

    ReturnErrorOnFailure(provider.AddCluster(mCameraAVStreamMgmtCluster.Registration()));
    ReturnErrorOnFailure(provider.AddCluster(mWebRTCProviderCluster.Registration()));

    ReturnErrorOnFailure(RegisterOptionalClusters(endpoint, provider));

    ReturnErrorOnFailure(provider.AddEndpoint(mEndpointRegistration));
    transaction.Commit();
    return CHIP_NO_ERROR;
}

void Camera::Unregister(CodeDrivenDataModelProvider & provider)
{
    DetachDefaultDelegates();
    UnregisterDescriptor(provider);
    UnregisterOptionalClusters(provider);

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
