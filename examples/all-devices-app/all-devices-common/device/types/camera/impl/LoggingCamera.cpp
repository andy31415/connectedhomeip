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

namespace chip {
namespace app {

Camera::Config LoggingCamera::DefaultConfig()
{
    CameraMediaCapabilities caps;
    caps.video = CameraMediaCapabilities::Video{
        .sensorWidth        = 640,
        .sensorHeight       = 480,
        .minWidth           = 320,
        .minHeight          = 240,
        .maxFps             = 30,
        .minBitRate         = 100000,
        .maxBitRate         = 4000000,
        .keyFrameIntervalMs = 1000,
    };
    caps.audio = CameraMediaCapabilities::Audio{
        .sampleRate = 48000,
        .bitRate    = 64000,
        .channels   = 1,
        .bitDepth   = 16,
    };
    caps.snapshot = CameraMediaCapabilities::Snapshot{
        .minWidth  = 320,
        .minHeight = 240,
        .maxWidth  = 640,
        .maxHeight = 480,
        .maxFps    = 30,
        .quality   = 90,
    };
    caps.supportsPrivacy        = false;
    caps.supportsRecordingUsage = true;
    return Camera::ConfigFrom(caps);
}

LoggingCamera::LoggingCamera(const Context & context, const Config & config) :
    LoggingCameraBackends(context.timerDelegate),
    Camera(Camera::Context{ .mediaController       = mediaController,
                            .peerConnectionFactory = peerFactory,
                            .fabricTable           = context.fabricTable,
                            .caseSessionManager    = context.caseSessionManager,
                            .timerDelegate         = context.timerDelegate },
           config)
{}

} // namespace app
} // namespace chip
