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

#include "Esp32MediaControl.h"
#include "Esp32PeerConnection.h"

#include <app/CASESessionManager.h>
#include <app/clusters/camera-av-stream-management-server/StreamAllocator.h>
#include <app/clusters/webrtc-transport-provider-server/WebRTCProviderSessionDelegate.h>
#include <app/webrtc/WebRTCTransportRequestorClient.h>
#include <credentials/FabricTable.h>
#include <device/types/camera/Camera.h>
#include <lib/support/TimerDelegate.h>

namespace chip::app {

/**
 * @brief M5Stack CoreS3 Matter Camera device combining AVSM StreamAllocator,
 *        WebRTCProviderSessionDelegate, Esp32MediaControl, and Esp32PeerConnectionFactory.
 */
class Esp32Camera : public Camera
{
public:
    struct Context
    {
        FabricTable & fabricTable;
        CASESessionManager & caseSessionManager;
        TimerDelegate & timerDelegate;
    };

    explicit Esp32Camera(const Context & context);
    ~Esp32Camera() override;

protected:
    CHIP_ERROR RegisterAdditionalClusters(EndpointId endpoint, CodeDrivenDataModelProvider & provider) override;
    void UnregisterAdditionalClusters(CodeDrivenDataModelProvider & provider) override;

private:
    static Camera::Config DefaultConfig();
    static Clusters::CameraAvStreamManagement::StreamAllocator::Config DefaultAllocatorConfig();

    Esp32MediaControl mMediaControl;
    Clusters::CameraAvStreamManagement::StreamAllocator mStreamAllocator;
    Esp32PeerConnectionFactory mPeerFactory;
    webrtc::WebRTCTransportRequestorClient mRequestorClient;
    Clusters::WebRTCTransportProvider::WebRTCProviderSessionDelegate mSessionDelegate;
};

} // namespace chip::app
