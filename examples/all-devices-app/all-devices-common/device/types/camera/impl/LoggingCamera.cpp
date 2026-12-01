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
#include <device/types/camera/impl/LoggingCamera.h>

#include <lib/support/logging/CHIPLogging.h>

#include <array>
#include <cstdint>

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

namespace {

constexpr uint16_t kDefaultWidth                = 640;
constexpr uint16_t kDefaultHeight               = 480;
constexpr uint16_t kDefaultFrameRate            = 30;
constexpr uint16_t kDefaultMinViewportWidth     = 320;
constexpr uint16_t kDefaultMinViewportHeight    = 240;
constexpr uint32_t kDefaultMinBitRate           = 100000;
constexpr uint32_t kDefaultMaxBitRate           = 4000000;
constexpr uint16_t kDefaultKeyFrameIntervalMs   = 1000;
constexpr uint32_t kDefaultMaxContentBufferSize = 4096;
constexpr uint32_t kDefaultMaxNetworkBandwidth  = 10000000;

constexpr std::array<AudioCodecEnum, 1> kSupportedAudioCodecs = { AudioCodecEnum::kOpus };
constexpr std::array<uint32_t, 1> kSupportedSampleRates       = { 48000 };
constexpr std::array<uint8_t, 1> kSupportedBitDepths          = { 16 };

} // namespace

namespace LoggingCameraInternal {

CHIP_ERROR NullPeerConnectionFactory::Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                                             std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection)
{
    ChipLogProgress(AppServer, "Camera: WebRTC peer creation not implemented (sessionId=%u)", config.sessionId);
    return CHIP_ERROR_NOT_IMPLEMENTED;
}

} // namespace LoggingCameraInternal

Camera::Config LoggingCamera::DefaultConfig()
{
    Config config;
    config.features                        = BitFlags<Feature>(Feature::kVideo, Feature::kAudio, Feature::kSnapshot);
    config.maxConcurrentEncoders           = 1;
    config.maxEncodedPixelRate             = static_cast<uint32_t>(kDefaultWidth) * kDefaultHeight * kDefaultFrameRate;
    config.videoSensorParams               = { kDefaultWidth, kDefaultHeight, kDefaultFrameRate, NullOptional };
    config.minViewPort                     = { kDefaultMinViewportWidth, kDefaultMinViewportHeight };
    config.defaultAttributeValues.viewport = { 0, 0, kDefaultWidth, kDefaultHeight };
    config.rateDistortionTradeOffPoints = { { VideoCodecEnum::kH264, { kDefaultWidth, kDefaultHeight }, kDefaultMinBitRate } };
    config.maxContentBufferSize         = kDefaultMaxContentBufferSize;
    config.microphoneCapabilities       = { 1, Span<const AudioCodecEnum>(kSupportedAudioCodecs),
                                            Span<const uint32_t>(kSupportedSampleRates), Span<const uint8_t>(kSupportedBitDepths) };
    config.snapshotCapabilities         = {
        { { kDefaultWidth, kDefaultHeight }, kDefaultFrameRate, ImageCodecEnum::kJpeg, false, MakeOptional(false) }
    };
    config.maxNetworkBandwidth   = kDefaultMaxNetworkBandwidth;
    config.supportedStreamUsages = { Globals::StreamUsageEnum::kLiveView, Globals::StreamUsageEnum::kRecording };
    config.streamUsagePriorities = { Globals::StreamUsageEnum::kLiveView, Globals::StreamUsageEnum::kRecording };

    config.availableVideoStreams = {
        { 1,
          Globals::StreamUsageEnum::kLiveView,
          VideoCodecEnum::kH264,
          1,
          kDefaultFrameRate,
          { kDefaultMinViewportWidth, kDefaultMinViewportHeight },
          { kDefaultWidth, kDefaultHeight },
          kDefaultMinBitRate,
          kDefaultMaxBitRate,
          kDefaultKeyFrameIntervalMs,
          MakeOptional(false),
          MakeOptional(false),
          0 },
    };
    config.availableAudioStreams = {
        { 1, Globals::StreamUsageEnum::kLiveView, AudioCodecEnum::kOpus, 1, 48000, 64000, 16, 0 },
    };
    config.availableSnapshotStreams = {
        { 1,
          ImageCodecEnum::kJpeg,
          kDefaultFrameRate,
          { kDefaultMinViewportWidth, kDefaultMinViewportHeight },
          { kDefaultWidth, kDefaultHeight },
          90,
          0,
          false,
          false,
          MakeOptional(false),
          MakeOptional(false) },
    };
    return config;
}

LoggingCamera::LoggingCamera(const Context & context, const Config & config) :
    Camera(Camera::Context{ .mediaController       = mediaController,
                            .peerConnectionFactory = peerFactory,
                            .fabricTable           = context.fabricTable,
                            .caseSessionManager    = context.caseSessionManager,
                            .timerDelegate         = context.timerDelegate },
           config)
{}

} // namespace app
} // namespace chip
