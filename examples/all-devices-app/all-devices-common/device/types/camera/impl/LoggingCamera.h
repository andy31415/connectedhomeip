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

#include <app/CASESessionManager.h>
#include <credentials/FabricTable.h>
#include <device/capabilities/camera-av-stream-management/impl/LoggingCameraMediaController.h>
#include <device/types/camera/Camera.h>
#include <device/types/camera/impl/SimulatedPeerConnection.h>
#include <lib/support/TimerDelegate.h>

namespace chip {
namespace app {

namespace LoggingCameraInternal {

struct LoggingCameraBackends
{
    explicit LoggingCameraBackends(TimerDelegate & timerDelegate) : peerFactory(timerDelegate) {}

    LoggingCameraMediaController mediaController{ "Camera", LoggingCameraMediaController::Mode::kFull };
    SimulatedPeerConnectionFactory peerFactory;
};

} // namespace LoggingCameraInternal

/**
 * @brief Logging/simulated implementation of Camera using the default SDK AVSM and WebRTC
 *        provider delegates with LoggingCameraMediaController (test-pattern snapshots) and
 *        SimulatedPeerConnectionFactory (signaling-functional fallback).
 */
class LoggingCamera : private LoggingCameraInternal::LoggingCameraBackends, public Camera
{
public:
    struct Context
    {
        FabricTable & fabricTable;
        CASESessionManager & caseSessionManager;
        TimerDelegate & timerDelegate;
    };

    static Config DefaultConfig();

    explicit LoggingCamera(const Context & context, const Config & config = DefaultConfig());
    ~LoggingCamera() override = default;
};

} // namespace app
} // namespace chip
