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

#include <device/types/root-node/RootNode.h>
#include <platform/NetworkCommissioning.h>

#include <memory>
#include <string>

namespace chip::app {

/**
 * Constructs the ESP32 RootNode instance appropriate for the current build configuration.
 * Selected at CMake configure time between WifiRootNodeFactory.cpp and CameraRootNodeFactory.cpp.
 */
std::unique_ptr<RootNode> CreateAppRootNode(const RootNode::Context & rootContext,
                                            DeviceLayer::NetworkCommissioning::WiFiDriver & wifiDriver,
                                            const std::string & activeDeviceType);

} // namespace chip::app
