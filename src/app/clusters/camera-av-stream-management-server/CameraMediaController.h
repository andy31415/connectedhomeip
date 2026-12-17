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

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementTypes.h>
#include <lib/core/CHIPError.h>
#include <lib/core/DataModelTypes.h>

#include <cstdint>
#include <optional>

namespace chip {
namespace app {
namespace Clusters {
namespace CameraAvStreamManagement {

/// Snapshot of AVSM privacy mode attributes pushed to CameraMediaController.
struct PrivacyState
{
    bool hardPrivacyModeOn                = false;
    bool softLivestreamPrivacyModeEnabled = false;
    bool softRecordingPrivacyModeEnabled  = false;
};

/**
 * Platform media controller interface invoked by DefaultCameraAVStreamManagementDelegate on the Matter thread.
 *
 * The SDK owns stream capability matching, allocation, ref-counting, and cluster attributes;
 * the platform starts/stops allocated streams, captures snapshots, and optionally reacts to
 * privacy mode, attribute, or stream option changes.
 */
class CameraMediaController
{
public:
    virtual ~CameraMediaController() = default;

    /// Starts encoding/capturing for the allocated video stream.
    /// `stream.keyFrameInterval` is in milliseconds (`0..65500`, where `0` disables
    /// periodic key-frames per Matter AVSM specification).
    virtual CHIP_ERROR StartVideoStream(const VideoStreamStruct & stream)       = 0;
    virtual CHIP_ERROR StopVideoStream(uint16_t streamId)                       = 0;
    virtual CHIP_ERROR StartAudioStream(const AudioStreamStruct & stream)       = 0;
    virtual CHIP_ERROR StopAudioStream(uint16_t streamId)                       = 0;
    virtual CHIP_ERROR StartSnapshotStream(const SnapshotStreamStruct & stream) = 0;
    virtual CHIP_ERROR StopSnapshotStream(uint16_t streamId)                    = 0;
    virtual CHIP_ERROR CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                                       ImageSnapshot & outSnapshot)             = 0;

    virtual CHIP_ERROR OnVideoStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                             std::optional<bool> osdEnabled)
    {
        return CHIP_NO_ERROR;
    }

    virtual CHIP_ERROR OnSnapshotStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                                std::optional<bool> osdEnabled)
    {
        return CHIP_NO_ERROR;
    }

    /// Notified on the Matter thread when AVSM privacy attributes are loaded or changed.
    virtual void OnPrivacyModeChanged(const PrivacyState & privacy) {}

    /// Returns the active video capture frame rate (Hz) if tracked by the controller.
    /// When present, DefaultCameraAVStreamManagementDelegate updates the cluster's
    /// CurrentFrameRate attribute after video stream start, modify, stop, and restore.
    virtual std::optional<uint16_t> GetActiveVideoFrameRate() const { return std::nullopt; }

    virtual void OnAttributeChanged(AttributeId attributeId) {}
};

} // namespace CameraAvStreamManagement
} // namespace Clusters
} // namespace app
} // namespace chip
