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

#include "CameraDeviceOverride.h"

#include "AppDeviceFactory.h"
#include "CoreS3Camera.h"
#include <app/server/Server.h>

namespace chip::app {

void RegisterCameraDeviceOverride(TimerDelegate & timerDelegate)
{
    AppDeviceFactory::GetInstance().RegisterCreator("camera", [&timerDelegate]() {
        return AppDeviceFactory::MakeDevice<CoreS3Camera>(CoreS3Camera::Context{
            .fabricTable        = Server::GetInstance().GetFabricTable(),
            .caseSessionManager = *Server::GetInstance().GetCASESessionManager(),
            .timerDelegate      = timerDelegate,
        });
    });
}

} // namespace chip::app
