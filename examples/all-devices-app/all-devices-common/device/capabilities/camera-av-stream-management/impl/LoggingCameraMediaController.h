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
#pragma once

#include <app/clusters/camera-av-stream-management-server/CameraMediaController.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace chip {
namespace app {

/**
 * @brief Logging CameraMediaController for example/simulated cameras.
 *
 * Logs stream lifecycle events and generates a visible baseline test-pattern JPEG
 * on CaptureSnapshot(). Used with DefaultCameraAVStreamManagementDelegate so
 * logging cameras exercise the full SDK stream allocator and validation logic.
 */
class LoggingCameraMediaController : public Clusters::CameraAvStreamManagement::CameraMediaController
{
public:
    enum class Mode : uint8_t
    {
        kFull,
        kSnapshotOnly,
    };

    /// `logTag` must remain valid for the lifetime of this LoggingCameraMediaController instance.
    explicit LoggingCameraMediaController(const char * logTag, Mode mode = Mode::kFull);
    ~LoggingCameraMediaController() override = default;

    CHIP_ERROR StartVideoStream(const Clusters::CameraAvStreamManagement::VideoStreamStruct & stream) override;
    CHIP_ERROR StopVideoStream(uint16_t streamId) override;
    CHIP_ERROR StartAudioStream(const Clusters::CameraAvStreamManagement::AudioStreamStruct & stream) override;
    CHIP_ERROR StopAudioStream(uint16_t streamId) override;
    CHIP_ERROR StartSnapshotStream(const Clusters::CameraAvStreamManagement::SnapshotStreamStruct & stream) override;
    CHIP_ERROR StopSnapshotStream(uint16_t streamId) override;
    CHIP_ERROR CaptureSnapshot(std::optional<uint16_t> streamId,
                               const Clusters::CameraAvStreamManagement::VideoResolutionStruct & resolution,
                               Clusters::CameraAvStreamManagement::ImageSnapshot & outSnapshot) override;

    CHIP_ERROR OnVideoStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                     std::optional<bool> osdEnabled) override;
    CHIP_ERROR OnSnapshotStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                        std::optional<bool> osdEnabled) override;
    void OnPrivacyModeChanged(const Clusters::CameraAvStreamManagement::PrivacyState & privacy) override;
    std::optional<uint16_t> GetActiveVideoFrameRate() const override;

private:
    struct ActiveVideoStream
    {
        uint16_t streamId;
        uint16_t maxFrameRate;
    };

    void UpdateActiveVideoFps();

    const char * mLogTag;
    const bool mSnapshotOnly;
    std::vector<ActiveVideoStream> mActiveVideoStreams;
    uint16_t mActiveVideoFps = 0;
    uint32_t mCaptureCount   = 0;
    bool mPrivacyActive      = false;
};

} // namespace app
} // namespace chip
