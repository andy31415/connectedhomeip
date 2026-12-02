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

#include <cstdint>
#include <optional>

namespace chip::app {

/**
 * Static media capabilities exposed by a camera media controller.
 *
 * Camera device types convert this descriptor into AVSM cluster configuration
 * without coupling media backends to device-type headers.
 */
struct CameraMediaCapabilities
{
    struct Video
    {
        uint16_t sensorWidth        = 640;
        uint16_t sensorHeight       = 480;
        uint16_t minWidth           = 320;
        uint16_t minHeight          = 240;
        uint16_t maxFps             = 30;
        uint32_t minBitRate         = 100000;
        uint32_t maxBitRate         = 4000000;
        uint16_t keyFrameIntervalMs = 1000;
        /// Explicit rate-distortion trade-off bitrate; defaults to minBitRate when unset.
        std::optional<uint32_t> rateDistortionMinBitRate;
    };

    struct Audio
    {
        uint32_t sampleRate = 48000;
        uint32_t bitRate    = 32000;
        uint8_t channels    = 1;
        uint8_t bitDepth    = 16;
    };

    struct Snapshot
    {
        uint16_t minWidth         = 320;
        uint16_t minHeight        = 240;
        uint16_t maxWidth         = 640;
        uint16_t maxHeight        = 480;
        uint16_t maxFps           = 30;
        uint8_t quality           = 80;
        bool requiresEncodedPixels = false;
        /// Populates SnapshotCapabilitiesStruct::requiresHardwareEncoder when present.
        std::optional<bool> requiresHardwareEncoder;
    };

    std::optional<Video> video;
    std::optional<Audio> audio;
    std::optional<Snapshot> snapshot;
    uint8_t maxConcurrentEncoders = 1;
    /// Explicit pixel-rate budget; derived from video/snapshot max resolution * maxFps when unset.
    std::optional<uint32_t> maxEncodedPixelRate;
    bool supportsPrivacy          = true;
    bool supportsRecordingUsage   = false;
    uint32_t maxContentBufferSize = 4096;
    uint32_t maxNetworkBandwidth  = 10000000;
};

} // namespace chip::app
