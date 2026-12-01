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
#include <device/capabilities/camera-av-stream-management/impl/LoggingCameraMediaController.h>

#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <iterator>

using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

namespace {

// Minimal valid 1x1 JPEG image returned by CaptureSnapshot().
constexpr uint8_t kDummyJpegImage[] = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
    0xFF, 0xDB, 0x00, 0x43, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x01, 0x00, 0x01, 0x03, 0x01,
    0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
    0x0B, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xF2, 0x8A, 0x28, 0xFF, 0xD9,
};

} // namespace

LoggingCameraMediaController::LoggingCameraMediaController(const char * logTag, Mode mode) :
    mLogTag(logTag), mSnapshotOnly(mode == Mode::kSnapshotOnly)
{}

void LoggingCameraMediaController::UpdateActiveVideoFps()
{
    uint16_t maxFps = 0;
    for (const auto & active : mActiveVideoStreams)
    {
        maxFps = std::max(maxFps, active.maxFrameRate);
    }
    mActiveVideoFps = maxFps;
}

CHIP_ERROR LoggingCameraMediaController::StartVideoStream(const VideoStreamStruct & stream)
{
    if (mSnapshotOnly)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    auto it = std::find_if(mActiveVideoStreams.begin(), mActiveVideoStreams.end(),
                           [id = stream.videoStreamID](const ActiveVideoStream & entry) { return entry.streamId == id; });
    if (it != mActiveVideoStreams.end())
    {
        it->maxFrameRate = stream.maxFrameRate;
    }
    else
    {
        mActiveVideoStreams.push_back({ stream.videoStreamID, stream.maxFrameRate });
    }
    UpdateActiveVideoFps();

    ChipLogProgress(AppServer, "%s: Started video stream %u (%ux%u @ %ufps)", mLogTag, stream.videoStreamID,
                    stream.maxResolution.width, stream.maxResolution.height, stream.maxFrameRate);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::StopVideoStream(uint16_t streamId)
{
    if (mSnapshotOnly)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    mActiveVideoStreams.erase(std::remove_if(mActiveVideoStreams.begin(), mActiveVideoStreams.end(),
                                             [streamId](const ActiveVideoStream & entry) { return entry.streamId == streamId; }),
                              mActiveVideoStreams.end());
    UpdateActiveVideoFps();

    ChipLogProgress(AppServer, "%s: Stopped video stream %u", mLogTag, streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::StartAudioStream(const AudioStreamStruct & stream)
{
    if (mSnapshotOnly)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    ChipLogProgress(AppServer, "%s: Started audio stream %u (%lu Hz, %u ch)", mLogTag, stream.audioStreamID,
                    static_cast<unsigned long>(stream.sampleRate), stream.channelCount);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::StopAudioStream(uint16_t streamId)
{
    if (mSnapshotOnly)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    ChipLogProgress(AppServer, "%s: Stopped audio stream %u", mLogTag, streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::StartSnapshotStream(const SnapshotStreamStruct & stream)
{
    ChipLogProgress(AppServer, "%s: Started snapshot stream %u (%ux%u @ %ufps)", mLogTag, stream.snapshotStreamID,
                    stream.maxResolution.width, stream.maxResolution.height, stream.frameRate);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::StopSnapshotStream(uint16_t streamId)
{
    ChipLogProgress(AppServer, "%s: Stopped snapshot stream %u", mLogTag, streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                                                         ImageSnapshot & outSnapshot)
{
    outSnapshot.imageCodec = ImageCodecEnum::kJpeg;
    outSnapshot.imageRes   = { 1, 1 };
    outSnapshot.data.assign(std::begin(kDummyJpegImage), std::end(kDummyJpegImage));

    if (streamId.has_value())
    {
        ChipLogProgress(AppServer, "%s: Captured dummy JPEG snapshot for stream %u (%ux%u requested)", mLogTag, *streamId,
                        resolution.width, resolution.height);
    }
    else
    {
        ChipLogProgress(AppServer, "%s: Captured dummy JPEG snapshot (%ux%u requested)", mLogTag, resolution.width,
                        resolution.height);
    }
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::OnVideoStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                                               std::optional<bool> osdEnabled)
{
    if (mSnapshotOnly)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    ChipLogProgress(AppServer, "%s: Modified video stream %u", mLogTag, streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR LoggingCameraMediaController::OnSnapshotStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                                                  std::optional<bool> osdEnabled)
{
    ChipLogProgress(AppServer, "%s: Modified snapshot stream %u", mLogTag, streamId);
    return CHIP_NO_ERROR;
}

void LoggingCameraMediaController::OnPrivacyModeChanged(const PrivacyState & privacy)
{
    ChipLogDetail(AppServer, "%s: Privacy changed (hard=%d, softLive=%d, softRec=%d)", mLogTag, privacy.hardPrivacyModeOn,
                  privacy.softLivestreamPrivacyModeEnabled, privacy.softRecordingPrivacyModeEnabled);
}

std::optional<uint16_t> LoggingCameraMediaController::GetActiveVideoFrameRate() const
{
    if (mSnapshotOnly)
    {
        return std::nullopt;
    }
    return mActiveVideoFps;
}

} // namespace app
} // namespace chip
