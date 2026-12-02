/*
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
#include <app/InteractionModelEngine.h>
#include <device/types/root-node/RootNode.h>
#include <lib/support/BitFlags.h>

#include <cstdint>
#include <memory>

namespace chip::app {

/// Application root node for POSIX (Linux and Darwin).
///
/// Platform-specific AppRootNode.cpp instantiates only the selected transport
/// driver and RootNodeWith composition so inactive root nodes are not allocated.
class AppRootNode
{
public:
    enum class EnabledFeatures : uint32_t
    {
        kNone           = 0,
        kWiFi           = 0x01,
        kEmulatedWiFi   = 0x02,
        kThread         = 0x04,
        kPowerSource    = 0x08,
        kTimeSync       = 0x10,
        kTls            = 0x20,
        kTimeSyncClient = 0x40,
    };

    struct FeatureContext
    {
        CASESessionManager & caseSessionManager;
        InteractionModelEngine & interactionModelEngine;
    };

    AppRootNode(const RootNode::Context & context, const FeatureContext & featureContext, BitFlags<EnabledFeatures> features = {});
    ~AppRootNode();

    AppRootNode(const AppRootNode &)             = delete;
    AppRootNode & operator=(const AppRootNode &) = delete;

    RootNode & RootDevice();
    RootNode & GetRootNode() { return RootDevice(); }

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace chip::app
