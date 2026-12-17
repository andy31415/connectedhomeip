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

#include "LinuxCameraMediaController.h"
#include "LinuxCameraOptions.h"

#include <app/CASESessionManager.h>
#include <app/webrtc/PeerConnection.h>
#include <credentials/FabricTable.h>
#include <device/types/camera/Camera.h>
#include <lib/support/TimerDelegate.h>

#include <memory>

namespace chip::app {

/// Creates a LibDataChannelPeerConnectionFactory when libdatachannel is available,
/// otherwise falls back to SimulatedPeerConnectionFactory.
std::unique_ptr<WebRTC::PeerConnectionFactory> CreateLinuxPeerConnectionFactory(MediaFrameSource & mediaSource,
                                                                                TimerDelegate & timerDelegate);

namespace LinuxCameraInternal {

struct LinuxCameraBackends
{
    LinuxCameraBackends(const LinuxCameraOptions & options, TimerDelegate & timerDelegate) :
        mediaController(CreateLinuxCameraMediaController(options)),
        peerFactory(CreateLinuxPeerConnectionFactory(*mediaController, timerDelegate))
    {}

    std::unique_ptr<StreamingCameraMediaController> mediaController;
    std::unique_ptr<WebRTC::PeerConnectionFactory> peerFactory;
};

} // namespace LinuxCameraInternal

/**
 * Linux Matter Camera composing StreamingCameraMediaController (GStreamer V4L2/test or pure-C++
 * simulated AV) and LibDataChannelPeerConnectionFactory onto the standard Camera device type.
 */
class LinuxCamera : private LinuxCameraInternal::LinuxCameraBackends, public Camera
{
public:
    struct Context
    {
        FabricTable & fabricTable;
        CASESessionManager & caseSessionManager;
        TimerDelegate & timerDelegate;
        LinuxCameraOptions options;
    };

    explicit LinuxCamera(const Context & context);
    ~LinuxCamera() override = default;
};

} // namespace chip::app
