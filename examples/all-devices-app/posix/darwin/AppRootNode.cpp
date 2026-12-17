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

#include <AppRootNode.h>
#include <AppRootNodeFeatureContexts.h>

#include <device/types/root-node/RootNodeWith.h>
#include <lib/support/CodeUtils.h>
#include <platform/CHIPDeviceConfig.h>
#include <platform/NetworkCommissioning.h>

#if CHIP_DEVICE_CONFIG_ENABLE_WIFI
#include <device/types/root-node/features/WifiFeature.h>
#include <platform/Darwin/WiFi/NetworkCommissioningWiFiDriver.h>
#endif // CHIP_DEVICE_CONFIG_ENABLE_WIFI

namespace chip::app {

struct AppRootNode::Impl
{
    // Driver must outlive rootNode because WifiFeature holds a reference to it.
    std::unique_ptr<DeviceLayer::NetworkCommissioning::WiFiDriver> wifiDriver;
    std::unique_ptr<RootNode> rootNode;
};

AppRootNode::AppRootNode(const RootNode::Context & context, const FeatureContext & featureContext,
                         BitFlags<EnabledFeatures> features) :
    mImpl(std::make_unique<Impl>())
{
    const auto powerSourceCtx = detail::MakePowerSourceContext(features);
    const auto timeSyncCtx    = detail::MakeTimeSyncContext(features, featureContext);
    const auto tlsCtx         = detail::MakeTlsContext(features);

#if CHIP_DEVICE_CONFIG_ENABLE_WIFI
    if (features.Has(EnabledFeatures::kWiFi))
    {
        mImpl->wifiDriver = std::make_unique<DeviceLayer::NetworkCommissioning::DarwinWiFiDriver>();
        mImpl->rootNode   = std::make_unique<RootNodeWith<WifiFeature, PowerSourceFeature, TimeSynchronizationFeature, TlsFeature>>(
            context, WifiFeature::Context{ .wifiDriver = *mImpl->wifiDriver }, powerSourceCtx, timeSyncCtx, tlsCtx);
        return;
    }
#endif // CHIP_DEVICE_CONFIG_ENABLE_WIFI

    mImpl->rootNode = std::make_unique<RootNodeWith<PowerSourceFeature, TimeSynchronizationFeature, TlsFeature>>(
        context, powerSourceCtx, timeSyncCtx, tlsCtx);
}

AppRootNode::~AppRootNode() = default;

RootNode & AppRootNode::RootDevice()
{
    VerifyOrDie(mImpl != nullptr && mImpl->rootNode != nullptr);
    return *mImpl->rootNode;
}

} // namespace chip::app
