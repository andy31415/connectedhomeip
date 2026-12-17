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

#include "AppRootNodeFactory.h"

#include <app/InteractionModelEngine.h>
#include <app/server/Server.h>
#include <device/types/root-node/RootNodeWith.h>
#include <device/types/root-node/features/PowerSourceFeature.h>
#include <device/types/root-node/features/TimeSynchronizationFeature.h>
#include <device/types/root-node/features/TlsFeature.h>
#include <device/types/root-node/features/WifiFeature.h>

namespace chip::app {

std::unique_ptr<RootNode> CreateAppRootNode(const RootNode::Context & rootContext,
                                            DeviceLayer::NetworkCommissioning::WiFiDriver & wifiDriver,
                                            const std::string & activeDeviceType)
{
    const bool enableCameraRootFeatures = (activeDeviceType == "camera" || activeDeviceType == "*" || activeDeviceType == "aggregator");
    using CameraRootNode                = RootNodeWith<WifiFeature, PowerSourceFeature, TimeSynchronizationFeature, TlsFeature>;
    return std::make_unique<CameraRootNode>(
        rootContext,
        WifiFeature::Context{
            .wifiDriver = wifiDriver,
        },
        PowerSourceFeature::Context{
            .enabled          = enableCameraRootFeatures,
            .description      = "USB-C Power"_span,
            .wiredCurrentType = Clusters::PowerSource::WiredCurrentTypeEnum::kDc,
            .order            = 0,
        },
        TimeSynchronizationFeature::Context{
            .enabled                = enableCameraRootFeatures,
            .caseSessionManager     = *Server::GetInstance().GetCASESessionManager(),
            .interactionModelEngine = *InteractionModelEngine::GetInstance(),
        },
        TlsFeature::Context{
            .enabled = enableCameraRootFeatures,
        });
}

} // namespace chip::app
