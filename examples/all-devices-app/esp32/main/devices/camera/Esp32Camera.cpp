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

#include "Esp32Camera.h"

#include <lib/support/CodeUtils.h>
#include <system/SystemClock.h>

#include <algorithm>

namespace chip::app {

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using namespace chip::app::Clusters::WebRTCTransportProvider;

namespace {

constexpr uint16_t kVideoStreamId        = 1;
constexpr uint16_t kSnapshotStreamId     = 1;
constexpr uint32_t kMaxContentBufferSize = 4096;
constexpr uint32_t kMaxNetworkBandwidth  = 2000000;
constexpr uint16_t kKeyFrameIntervalMs   = 4000;

} // namespace

Camera::Config Esp32Camera::DefaultConfig()
{
    const uint16_t width   = Esp32MediaControl::kVideoWidth;
    const uint16_t height  = Esp32MediaControl::kVideoHeight;
    const uint16_t fps     = Esp32MediaControl::kTargetFps;
    const uint32_t bitrate = Esp32MediaControl::kTargetBitrate;
    const uint32_t minRate = bitrate >= 100000 ? 100000 : bitrate;
    // Account for a video stream up to sensor maxFPS plus a concurrent encoded snapshot stream.
    const uint32_t maxPixelRate = static_cast<uint32_t>(width) * height * Esp32MediaControl::kSensorFps * 2;

    Config config;
    config.features = BitFlags<CameraAvStreamManagement::Feature>(
        CameraAvStreamManagement::Feature::kVideo, CameraAvStreamManagement::Feature::kSnapshot,
        CameraAvStreamManagement::Feature::kPrivacy);
    config.maxConcurrentEncoders        = 1;
    config.maxEncodedPixelRate          = maxPixelRate;
    config.videoSensorParams            = { width, height, Esp32MediaControl::kSensorFps, MakeOptional(fps) };
    config.minViewPort                  = { width, height };
    config.rateDistortionTradeOffPoints = { { VideoCodecEnum::kH264, { width, height }, minRate } };
    config.maxContentBufferSize         = kMaxContentBufferSize;
    config.snapshotCapabilities         = {
        { { width, height }, Esp32MediaControl::kSensorFps, ImageCodecEnum::kJpeg, false, MakeOptional(false) }
    };
    config.maxNetworkBandwidth   = kMaxNetworkBandwidth;
    config.supportedStreamUsages = { Globals::StreamUsageEnum::kLiveView };
    config.streamUsagePriorities = { Globals::StreamUsageEnum::kLiveView };
    return config;
}

StreamAllocator::Config Esp32Camera::DefaultAllocatorConfig()
{
    const uint16_t width   = Esp32MediaControl::kVideoWidth;
    const uint16_t height  = Esp32MediaControl::kVideoHeight;
    const uint32_t bitrate = Esp32MediaControl::kTargetBitrate;

    StreamAllocator::Config config;
    VideoStreamStruct videoTemplate;
    videoTemplate.videoStreamID    = kVideoStreamId;
    videoTemplate.streamUsage      = Globals::StreamUsageEnum::kLiveView;
    videoTemplate.videoCodec       = VideoCodecEnum::kH264;
    videoTemplate.minFrameRate     = 1;
    videoTemplate.maxFrameRate     = Esp32MediaControl::kSensorFps;
    videoTemplate.minResolution    = { width, height };
    videoTemplate.maxResolution    = { width, height };
    videoTemplate.minBitRate       = std::min<uint32_t>(50000, bitrate);
    videoTemplate.maxBitRate       = std::max<uint32_t>(bitrate, 1000000);
    videoTemplate.keyFrameInterval = kKeyFrameIntervalMs;
    config.availableVideoStreams.push_back(videoTemplate);

    SnapshotStreamStruct snapshotTemplate;
    snapshotTemplate.snapshotStreamID = kSnapshotStreamId;
    snapshotTemplate.imageCodec       = ImageCodecEnum::kJpeg;
    snapshotTemplate.frameRate        = Esp32MediaControl::kSensorFps;
    snapshotTemplate.minResolution    = { width, height };
    snapshotTemplate.maxResolution    = { width, height };
    snapshotTemplate.quality          = CONFIG_ALL_DEVICES_CAMERA_JPEG_QUALITY;
    snapshotTemplate.encodedPixels    = true;
    snapshotTemplate.hardwareEncoder  = false;
    config.availableSnapshotStreams.push_back(snapshotTemplate);

    return config;
}

Esp32Camera::Esp32Camera(const Context & context) :
    Camera(Camera::Context{ .avsmDelegate = mStreamAllocator, .webrtcDelegate = mSessionDelegate, .fabricTable = context.fabricTable },
           DefaultConfig()),
    mStreamAllocator(mMediaControl, DefaultAllocatorConfig()), mPeerFactory(mMediaControl),
    mRequestorClient(context.caseSessionManager),
    mSessionDelegate(WebRTCProviderSessionDelegate::Context{
        .peerFactory     = mPeerFactory,
        .requestorClient = mRequestorClient,
        .timerDelegate   = context.timerDelegate,
        .isUtcTimeNull =
            []() {
                System::Clock::Microseconds64 utcTime;
                return System::SystemClock().GetClock_RealTime(utcTime) != CHIP_NO_ERROR;
            },
        .maxConcurrentSessions = 2,
    })
{}

Esp32Camera::~Esp32Camera()
{
    mStreamAllocator.SetPrivacyObserver(nullptr);
    mMediaControl.SetAvsmCluster(nullptr);
    mSessionDelegate.Shutdown();
    mSessionDelegate.SetWebRTCTransportProvider(nullptr);
    mSessionDelegate.SetAvsmCluster(nullptr);
}

CHIP_ERROR Esp32Camera::RegisterAdditionalClusters(EndpointId endpoint, CodeDrivenDataModelProvider & provider)
{
    mMediaControl.SetAvsmCluster(&CameraAVStreamManagementCluster());
    mSessionDelegate.SetAvsmCluster(&CameraAVStreamManagementCluster());
    mSessionDelegate.SetWebRTCTransportProvider(&WebRTCTransportProviderCluster());
    mStreamAllocator.SetPrivacyObserver(&mSessionDelegate);
    return CHIP_NO_ERROR;
}

void Esp32Camera::UnregisterAdditionalClusters(CodeDrivenDataModelProvider & provider)
{
    mStreamAllocator.SetPrivacyObserver(nullptr);
    mMediaControl.SetAvsmCluster(nullptr);
    mSessionDelegate.Shutdown();
    mSessionDelegate.SetWebRTCTransportProvider(nullptr);
    mSessionDelegate.SetAvsmCluster(nullptr);
}

} // namespace chip::app
