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

#include <device/types/root-node/WifiRootNode.h>

namespace chip::app {

std::unique_ptr<RootNode> CreateAppRootNode(const RootNode::Context & rootContext,
                                            DeviceLayer::NetworkCommissioning::WiFiDriver & wifiDriver,
                                            const std::string & /* activeDeviceType */)
{
    return std::make_unique<WifiRootNode>(rootContext, WifiFeature::Context{ .wifiDriver = wifiDriver });
}

} // namespace chip::app
