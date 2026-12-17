/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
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

#include "LinuxCameraRegistration.h"

#include "LinuxCamera.h"
#include "LinuxCameraOptions.h"

namespace chip::app::detail {

void RegisterLinuxCameraOverride(PosixDeviceFactory & factory, TimerDelegate & timerDelegate, FabricTable & fabricTable,
                                 CASESessionManager & caseSessionManager)
{
    factory.RegisterCreator("camera", [&timerDelegate, &fabricTable, &caseSessionManager]() {
        return PosixDeviceFactory::MakeDevice<LinuxCamera>(LinuxCamera::Context{
            .fabricTable        = fabricTable,
            .caseSessionManager = caseSessionManager,
            .timerDelegate      = timerDelegate,
            .options            = GetLinuxCameraOptions(),
        });
    });
}

} // namespace chip::app::detail
