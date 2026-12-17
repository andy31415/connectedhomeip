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

#include <AppRootNode.h>
#include <device/types/root-node/features/PowerSourceFeature.h>
#include <device/types/root-node/features/TimeSynchronizationFeature.h>
#include <device/types/root-node/features/TlsFeature.h>
#include <lib/support/Span.h>

namespace chip::app::detail {

inline PowerSourceFeature::Context MakePowerSourceContext(BitFlags<AppRootNode::EnabledFeatures> features)
{
    return PowerSourceFeature::Context{
        .enabled          = features.Has(AppRootNode::EnabledFeatures::kPowerSource),
        .description      = "AC Mains"_span,
        .wiredCurrentType = Clusters::PowerSource::WiredCurrentTypeEnum::kAc,
        .order            = 0,
    };
}

inline TimeSynchronizationFeature::Context MakeTimeSyncContext(BitFlags<AppRootNode::EnabledFeatures> features,
                                                               const AppRootNode::FeatureContext & featureContext)
{
    BitFlags<Clusters::TimeSynchronization::Feature> tsFeatures;
    if (features.Has(AppRootNode::EnabledFeatures::kTimeSyncClient))
    {
        tsFeatures = TimeSynchronizationFeature::DefaultFeatures();
    }
    else
    {
        tsFeatures.Set(Clusters::TimeSynchronization::Feature::kTimeZone);
    }
    return TimeSynchronizationFeature::Context{
        .enabled                = features.Has(AppRootNode::EnabledFeatures::kTimeSync) ||
            features.Has(AppRootNode::EnabledFeatures::kTimeSyncClient),
        .caseSessionManager     = featureContext.caseSessionManager,
        .interactionModelEngine = featureContext.interactionModelEngine,
        .features               = tsFeatures,
    };
}

inline TlsFeature::Context MakeTlsContext(BitFlags<AppRootNode::EnabledFeatures> features)
{
    return TlsFeature::Context{
        .enabled = features.Has(AppRootNode::EnabledFeatures::kTls),
    };
}

} // namespace chip::app::detail
