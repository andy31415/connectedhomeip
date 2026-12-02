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
#include <device/types/snapshot-camera/impl/LoggingSnapshotCamera.h>

namespace chip {
namespace app {

SnapshotCamera::Config LoggingSnapshotCamera::DefaultConfig()
{
    CameraMediaCapabilities caps;
    caps.maxConcurrentEncoders = 0;
    caps.supportsPrivacy       = false;
    caps.snapshot              = CameraMediaCapabilities::Snapshot{
                     .minWidth  = 320,
                     .minHeight = 240,
                     .maxWidth  = 640,
                     .maxHeight = 480,
                     .maxFps    = 30,
                     .quality   = 90,
    };
    return SnapshotCamera::ConfigFrom(caps);
}

LoggingSnapshotCamera::LoggingSnapshotCamera(const Config & config) :
    LoggingCameraMediaController("SnapshotCamera", LoggingCameraMediaController::Mode::kSnapshotOnly),
    SnapshotCamera(Context{ *this }, config)
{}

} // namespace app
} // namespace chip
