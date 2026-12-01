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

#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <array>
#include <cstdint>

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using namespace chip::app::Clusters::WebRTCTransportProvider;

namespace chip {
namespace app {

namespace {

constexpr uint16_t kDefaultWidth                = 640;
constexpr uint16_t kDefaultHeight               = 480;
constexpr uint16_t kDefaultFrameRate            = 30;
constexpr uint16_t kDefaultMinViewportWidth     = 320;
constexpr uint16_t kDefaultMinViewportHeight    = 240;
constexpr uint32_t kDefaultMinBitRate           = 500000;
constexpr uint32_t kDefaultMaxContentBufferSize = 4096;
constexpr uint32_t kDefaultMaxNetworkBandwidth  = 10000000;

constexpr uint16_t kSFrameAes128GcmCipherSuite = 1;
constexpr uint16_t kSFrameAes256GcmCipherSuite = 2;
constexpr size_t kSFrameAes128GcmKeyLength     = 16;
constexpr size_t kSFrameAes256GcmKeyLength     = 32;

constexpr std::array<AudioCodecEnum, 1> kSupportedAudioCodecs = { AudioCodecEnum::kOpus };
constexpr std::array<uint32_t, 1> kSupportedSampleRates       = { 48000 };
constexpr std::array<uint8_t, 1> kSupportedBitDepths          = { 16 };

} // namespace

Camera::Config LoggingCamera::DefaultConfig()
{
    Config config;
    config.features                     = BitFlags<CameraAvStreamManagement::Feature>(CameraAvStreamManagement::Feature::kVideo,
                                                                                      CameraAvStreamManagement::Feature::kAudio,
                                                                                      CameraAvStreamManagement::Feature::kSnapshot);
    config.maxConcurrentEncoders        = 1;
    config.maxEncodedPixelRate          = static_cast<uint32_t>(kDefaultWidth) * kDefaultHeight * kDefaultFrameRate;
    config.videoSensorParams            = { kDefaultWidth, kDefaultHeight, kDefaultFrameRate, MakeOptional(kDefaultFrameRate) };
    config.minViewPort                  = { kDefaultMinViewportWidth, kDefaultMinViewportHeight };
    config.rateDistortionTradeOffPoints = { { VideoCodecEnum::kH264, { kDefaultWidth, kDefaultHeight }, kDefaultMinBitRate } };
    config.maxContentBufferSize         = kDefaultMaxContentBufferSize;
    config.microphoneCapabilities       = { 1, Span<const AudioCodecEnum>(kSupportedAudioCodecs),
                                            Span<const uint32_t>(kSupportedSampleRates), Span<const uint8_t>(kSupportedBitDepths) };
    config.snapshotCapabilities         = {
        { { kDefaultWidth, kDefaultHeight }, kDefaultFrameRate, ImageCodecEnum::kJpeg, false, MakeOptional(false) }
    };
    config.maxNetworkBandwidth   = kDefaultMaxNetworkBandwidth;
    config.supportedStreamUsages = { Clusters::Globals::StreamUsageEnum::kLiveView,
                                     Clusters::Globals::StreamUsageEnum::kRecording };
    config.streamUsagePriorities = { Clusters::Globals::StreamUsageEnum::kLiveView,
                                     Clusters::Globals::StreamUsageEnum::kRecording };
    return config;
}

LoggingCamera::LoggingCamera(const Context & context, const Config & config) :
    LoggingAVStreamManagementDelegate("Camera", /* snapshotOnly = */ false),
    Camera(Camera::Context{ .avsmDelegate = *this, .webrtcDelegate = *this, .fabricTable = context.fabricTable }, config)
{}

CHIP_ERROR LoggingCamera::HandleSolicitOffer(const OfferRequestArgs & args, WebRTCSessionStruct & outSession,
                                             bool & outDeferredOffer)
{
    ChipLogProgress(AppServer, "Camera: HandleSolicitOffer stub (sessionId=%u)", args.sessionId);
    return CHIP_ERROR_NOT_IMPLEMENTED;
}

CHIP_ERROR LoggingCamera::HandleProvideOffer(const ProvideOfferRequestArgs & args, WebRTCSessionStruct & outSession)
{
    ChipLogProgress(AppServer, "Camera: HandleProvideOffer stub (sessionId=%u)", args.sessionId);
    return CHIP_ERROR_NOT_IMPLEMENTED;
}

CHIP_ERROR LoggingCamera::HandleProvideAnswer(uint16_t sessionId, const std::string & sdpAnswer)
{
    ChipLogProgress(AppServer, "Camera: HandleProvideAnswer stub (sessionId=%u)", sessionId);
    return CHIP_ERROR_NOT_IMPLEMENTED;
}

CHIP_ERROR LoggingCamera::HandleProvideICECandidates(uint16_t sessionId, const std::vector<ICECandidateStruct> & candidates)
{
    ChipLogProgress(AppServer, "Camera: HandleProvideICECandidates stub (sessionId=%u)", sessionId);
    return CHIP_ERROR_NOT_IMPLEMENTED;
}

CHIP_ERROR LoggingCamera::HandleEndSession(uint16_t sessionId, WebRTCEndReasonEnum reasonCode)
{
    ChipLogProgress(AppServer, "Camera: HandleEndSession stub (sessionId=%u)", sessionId);
    return CHIP_ERROR_NOT_FOUND;
}

CHIP_ERROR LoggingCamera::ValidateStreamUsage(Clusters::Globals::StreamUsageEnum streamUsage,
                                              Optional<std::vector<uint16_t>> & videoStreams,
                                              Optional<std::vector<uint16_t>> & audioStreams)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    const auto & supportedUsages = cluster->GetSupportedStreamUsages();
    if (std::find(supportedUsages.begin(), supportedUsages.end(), streamUsage) == supportedUsages.end())
    {
        return CHIP_ERROR_NOT_FOUND;
    }

    if (videoStreams.HasValue() && videoStreams.Value().empty())
    {
        const auto & allocated = cluster->GetAllocatedVideoStreams();
        auto exactIt           = std::find_if(allocated.begin(), allocated.end(),
                                              [streamUsage](const VideoStreamStruct & s) { return s.streamUsage == streamUsage; });
        if (exactIt != allocated.end())
        {
            videoStreams.Value().push_back(exactIt->videoStreamID);
        }
        else if (!allocated.empty())
        {
            videoStreams.Value().push_back(allocated.front().videoStreamID);
        }
    }

    if (audioStreams.HasValue() && audioStreams.Value().empty())
    {
        const auto & allocated = cluster->GetAllocatedAudioStreams();
        auto exactIt           = std::find_if(allocated.begin(), allocated.end(),
                                              [streamUsage](const AudioStreamStruct & s) { return s.streamUsage == streamUsage; });
        if (exactIt != allocated.end())
        {
            audioStreams.Value().push_back(exactIt->audioStreamID);
        }
        else if (!allocated.empty())
        {
            audioStreams.Value().push_back(allocated.front().audioStreamID);
        }
    }

    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCamera::ValidateVideoStreamID(uint16_t videoStreamId)
{
    const auto & streams = GetAllocatedVideoStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [videoStreamId](const VideoStreamStruct & s) { return s.videoStreamID == videoStreamId; });
    return found ? CHIP_NO_ERROR : CHIP_ERROR_NOT_FOUND;
}

CHIP_ERROR LoggingCamera::ValidateAudioStreamID(uint16_t audioStreamId)
{
    const auto & streams = GetAllocatedAudioStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [audioStreamId](const AudioStreamStruct & s) { return s.audioStreamID == audioStreamId; });
    return found ? CHIP_NO_ERROR : CHIP_ERROR_NOT_FOUND;
}

CHIP_ERROR LoggingCamera::ValidateVideoStreams(const std::vector<uint16_t> & videoStreams)
{
    for (uint16_t id : videoStreams)
    {
        ReturnErrorOnFailure(ValidateVideoStreamID(id));
    }
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCamera::ValidateAudioStreams(const std::vector<uint16_t> & audioStreams)
{
    for (uint16_t id : audioStreams)
    {
        ReturnErrorOnFailure(ValidateAudioStreamID(id));
    }
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCamera::IsStreamUsageSupported(Clusters::Globals::StreamUsageEnum streamUsage)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    const auto & priorities = cluster->GetStreamUsagePriorities();
    bool found              = std::find(priorities.begin(), priorities.end(), streamUsage) != priorities.end();
    return found ? CHIP_NO_ERROR : CHIP_ERROR_NOT_FOUND;
}

CHIP_ERROR LoggingCamera::IsHardPrivacyModeActive(bool & isActive)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = cluster->GetHardPrivacyModeOn();
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCamera::IsSoftRecordingPrivacyModeActive(bool & isActive)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = cluster->GetSoftRecordingPrivacyModeEnabled();
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCamera::IsSoftLivestreamPrivacyModeActive(bool & isActive)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = cluster->GetSoftLivestreamPrivacyModeEnabled();
    return CHIP_NO_ERROR;
}

bool LoggingCamera::HasAllocatedVideoStreams()
{
    return !GetAllocatedVideoStreams().empty();
}

bool LoggingCamera::HasAllocatedAudioStreams()
{
    return !GetAllocatedAudioStreams().empty();
}

CHIP_ERROR LoggingCamera::ValidateSFrameConfig(uint16_t cipherSuite, size_t baseKeyLength)
{
    if (cipherSuite == kSFrameAes128GcmCipherSuite && baseKeyLength == kSFrameAes128GcmKeyLength)
    {
        return CHIP_NO_ERROR;
    }
    if (cipherSuite == kSFrameAes256GcmCipherSuite && baseKeyLength == kSFrameAes256GcmKeyLength)
    {
        return CHIP_NO_ERROR;
    }
    return CHIP_ERROR_INVALID_ARGUMENT;
}

CHIP_ERROR LoggingCamera::IsUTCTimeNull(bool & isNull)
{
    isNull = true;
    return CHIP_NO_ERROR;
}

} // namespace app
} // namespace chip
