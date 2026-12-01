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

#include "CoreS3Camera.h"

#include <algorithm>

namespace chip::app {

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace {

constexpr uint16_t kVideoStreamId        = 1;
constexpr uint16_t kSnapshotStreamId     = 1;
constexpr uint32_t kMaxContentBufferSize = 4096;
constexpr uint32_t kMaxNetworkBandwidth  = 2000000;
constexpr uint16_t kKeyFrameIntervalMs   = 4000;
constexpr uint8_t kMaxConcurrentSessions = 2;

} // namespace

Camera::Config CoreS3Camera::DefaultConfig()
{
    const uint16_t width   = CoreS3MediaController::kVideoWidth;
    const uint16_t height  = CoreS3MediaController::kVideoHeight;
    const uint32_t bitrate = CoreS3MediaController::kTargetBitrate;
    const uint32_t minRate = bitrate >= 100000 ? 100000 : bitrate;
    // Account for a video stream up to sensor maxFPS plus headroom for concurrent snapshot capture.
    const uint32_t maxPixelRate = static_cast<uint32_t>(width) * height * CoreS3MediaController::kSensorFps * 2;

    Config config;
    config.features                        = BitFlags<Feature>(Feature::kVideo, Feature::kSnapshot, Feature::kPrivacy);
    config.maxConcurrentEncoders           = 1;
    config.maxEncodedPixelRate             = maxPixelRate;
    config.videoSensorParams               = { width, height, CoreS3MediaController::kSensorFps, NullOptional };
    config.minViewPort                     = { width, height };
    config.defaultAttributeValues.viewport = { 0, 0, width, height };
    config.rateDistortionTradeOffPoints    = { { VideoCodecEnum::kH264, { width, height }, minRate } };
    config.maxContentBufferSize            = kMaxContentBufferSize;
    config.snapshotCapabilities            = {
        { { width, height }, CoreS3MediaController::kSensorFps, ImageCodecEnum::kJpeg, false, MakeOptional(false) }
    };
    config.maxNetworkBandwidth   = kMaxNetworkBandwidth;
    config.supportedStreamUsages = { Globals::StreamUsageEnum::kLiveView };
    config.streamUsagePriorities = { Globals::StreamUsageEnum::kLiveView };

    VideoStreamStruct videoTemplate;
    videoTemplate.videoStreamID    = kVideoStreamId;
    videoTemplate.streamUsage      = Globals::StreamUsageEnum::kLiveView;
    videoTemplate.videoCodec       = VideoCodecEnum::kH264;
    videoTemplate.minFrameRate     = 1;
    videoTemplate.maxFrameRate     = CoreS3MediaController::kSensorFps;
    videoTemplate.minResolution    = { width, height };
    videoTemplate.maxResolution    = { width, height };
    videoTemplate.minBitRate       = std::min<uint32_t>(50000, bitrate);
    videoTemplate.maxBitRate       = std::max<uint32_t>(bitrate, 1000000);
    videoTemplate.keyFrameInterval = kKeyFrameIntervalMs;
    config.availableVideoStreams.push_back(videoTemplate);

    SnapshotStreamStruct snapshotTemplate;
    snapshotTemplate.snapshotStreamID = kSnapshotStreamId;
    snapshotTemplate.imageCodec       = ImageCodecEnum::kJpeg;
    snapshotTemplate.frameRate        = CoreS3MediaController::kSensorFps;
    snapshotTemplate.minResolution    = { width, height };
    snapshotTemplate.maxResolution    = { width, height };
    snapshotTemplate.quality          = CONFIG_ALL_DEVICES_CAMERA_JPEG_QUALITY;
    snapshotTemplate.encodedPixels    = false;
    snapshotTemplate.hardwareEncoder  = false;
    config.availableSnapshotStreams.push_back(snapshotTemplate);

    return config;
}

CoreS3Camera::CoreS3Camera(const Context & context) :
    Camera(Camera::Context{ .mediaController       = mediaController,
                            .peerConnectionFactory = peerFactory,
                            .fabricTable           = context.fabricTable,
                            .caseSessionManager    = context.caseSessionManager,
                            .timerDelegate         = context.timerDelegate,
                            .maxConcurrentSessions = kMaxConcurrentSessions },
           DefaultConfig())
{}

} // namespace chip::app
