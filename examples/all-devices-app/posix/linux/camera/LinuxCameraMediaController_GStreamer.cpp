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

#include "GStreamerMediaController.h"
#include "LinuxCameraMediaController.h"

#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvMediaController.h>
#include <lib/support/logging/CHIPLogging.h>

namespace chip::app {

std::unique_ptr<StreamingCameraMediaController> CreateLinuxCameraMediaController(const LinuxCameraOptions & options)
{
    const bool requireAudio = (options.audioSource != "none");
    const bool useSimulated = (options.videoSource == "mock") ||
        (options.videoSource == "auto" && !GStreamerMediaController::HasRequiredPlugins(requireAudio));
    if (useSimulated)
    {
        if (options.videoSource == "auto")
        {
            ChipLogError(AppServer, "GStreamer plugins unavailable; falling back to SimulatedAvMediaController");
        }
        SimulatedAvMediaController::Options simOpts;
        simOpts.enableAudio = requireAudio;
        return std::make_unique<SimulatedAvMediaController>(simOpts);
    }

    GStreamerMediaController::Options gstOpts;
    gstOpts.videoSource = options.videoSource;
    gstOpts.audioSource = options.audioSource;
    return std::make_unique<GStreamerMediaController>(gstOpts);
}

} // namespace chip::app
