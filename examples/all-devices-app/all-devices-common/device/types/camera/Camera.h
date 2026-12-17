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
#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <app/clusters/camera-av-stream-management-server/CameraMediaController.h>
#include <app/clusters/camera-av-stream-management-server/DefaultCameraAVStreamManagementDelegate.h>
#include <app/clusters/webrtc-transport-provider-server/DefaultWebRTCTransportProviderDelegate.h>
#include <app/clusters/webrtc-transport-provider-server/WebRTCTransportProviderCluster.h>
#include <app/webrtc/PeerConnection.h>
#include <app/webrtc/WebRTCTransportRequestorClient.h>
#include <credentials/FabricTable.h>
#include <device/api/SingleEndpoint.h>
#include <device/capabilities/camera-av-stream-management/CameraMediaCapabilities.h>
#include <lib/support/BitFlags.h>
#include <lib/support/TimerDelegate.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace chip {
namespace app {

/**
 * @brief Matter Camera device type (0x0142).
 *
 * Registers the spec-mandated server clusters (Camera AV Stream Management and
 * WebRTC Transport Provider) and advertises the mandatory WebRTC Transport
 * Requestor client cluster.
 *
 * Most cameras construct with Camera::Context, which owns and connects
 * DefaultCameraAVStreamManagementDelegate, WebRTCTransportRequestorClient, and
 * DefaultWebRTCTransportProviderDelegate automatically. Callers needing custom
 * cluster delegates may use Camera::DelegateContext instead.
 */
class Camera : public SingleEndpoint
{
public:
    /// Standard camera context: supplies platform media and WebRTC backends; Camera owns
    /// and connects the default SDK AVSM and WebRTC provider delegates.
    struct Context
    {
        Clusters::CameraAvStreamManagement::CameraMediaController & mediaController;
        WebRTC::PeerConnectionFactory & peerConnectionFactory;
        FabricTable & fabricTable;
        CASESessionManager & caseSessionManager;
        TimerDelegate & timerDelegate;
        uint8_t maxConcurrentSessions     = 5;
        uint32_t connectionTimeoutSeconds = 30;
        bool deferredOffer                = false;
    };

    /// Advanced context for callers supplying custom cluster delegates directly.
    struct DelegateContext
    {
        Clusters::CameraAvStreamManagement::CameraAVStreamManagementDelegate & avsmDelegate;
        Clusters::WebRTCTransportProvider::Delegate & webrtcDelegate;
        FabricTable & fabricTable;
    };

    struct Config
    {
        BitFlags<Clusters::CameraAvStreamManagement::Feature> features{
            Clusters::CameraAvStreamManagement::Feature::kVideo,
            Clusters::CameraAvStreamManagement::Feature::kAudio,
            Clusters::CameraAvStreamManagement::Feature::kSnapshot,
        };
        BitFlags<Clusters::CameraAvStreamManagement::OptionalAttribute> optionalAttrs;
        uint8_t maxConcurrentEncoders                                                 = 1;
        uint32_t maxEncodedPixelRate                                                  = 0;
        Clusters::CameraAvStreamManagement::VideoSensorParamsStruct videoSensorParams = {};
        bool nightVisionUsesInfrared                                                  = false;
        Clusters::CameraAvStreamManagement::VideoResolutionStruct minViewPort         = {};
        std::vector<Clusters::CameraAvStreamManagement::RateDistortionTradeOffStruct> rateDistortionTradeOffPoints;
        uint32_t maxContentBufferSize = 0;
        /// Non-owning spans inside AudioCapabilitiesStruct must outlive the Camera instance.
        Clusters::CameraAvStreamManagement::AudioCapabilitiesStruct microphoneCapabilities = {};
        /// Non-owning spans inside AudioCapabilitiesStruct must outlive the Camera instance.
        Clusters::CameraAvStreamManagement::AudioCapabilitiesStruct speakerCapabilities = {};
        Clusters::CameraAvStreamManagement::TwoWayTalkSupportTypeEnum twoWayTalkSupport =
            Clusters::CameraAvStreamManagement::TwoWayTalkSupportTypeEnum::kNotSupported;
        std::vector<Clusters::CameraAvStreamManagement::SnapshotCapabilitiesStruct> snapshotCapabilities;
        uint32_t maxNetworkBandwidth = 0;
        std::vector<Clusters::Globals::StreamUsageEnum> supportedStreamUsages;
        std::vector<Clusters::Globals::StreamUsageEnum> streamUsagePriorities;
        Clusters::CameraAvStreamManagement::CameraAVStreamManagementCluster::DefaultAttributeValues defaultAttributeValues = {};

        // Stream capability templates used by DefaultCameraAVStreamManagementDelegate when
        // constructed with Camera::Context (ignored for DelegateContext).
        std::vector<Clusters::CameraAvStreamManagement::VideoStreamStruct> availableVideoStreams;
        std::vector<Clusters::CameraAvStreamManagement::AudioStreamStruct> availableAudioStreams;
        std::vector<Clusters::CameraAvStreamManagement::SnapshotStreamStruct> availableSnapshotStreams;
    };

    /// Builds a Camera::Config from a backend's static media capabilities.
    static Config ConfigFrom(const CameraMediaCapabilities & capabilities);

    Camera(const Context & context, const Config & config);
    Camera(const DelegateContext & context, const Config & config);
    ~Camera() override;

    CHIP_ERROR Register(chip::EndpointId endpoint, CodeDrivenDataModelProvider & provider,
                        EndpointComposition composition = {}) override;
    void Unregister(CodeDrivenDataModelProvider & provider) override;

    CHIP_ERROR ClientClusters(ReadOnlyBufferBuilder<ClusterId> & out) const override;

    Clusters::CameraAvStreamManagement::CameraAVStreamManagementCluster & CameraAVStreamManagementCluster();
    Clusters::WebRTCTransportProvider::WebRTCTransportProviderCluster & WebRTCTransportProviderCluster();

protected:
    virtual CHIP_ERROR RegisterOptionalClusters(chip::EndpointId endpoint, CodeDrivenDataModelProvider & provider)
    {
        return CHIP_NO_ERROR;
    }

    virtual void UnregisterOptionalClusters(CodeDrivenDataModelProvider & provider) {}

private:
    struct MediaPipelineConfig
    {
        Clusters::CameraAvStreamManagement::CameraMediaController * mediaController = nullptr;
        WebRTC::PeerConnectionFactory * peerConnectionFactory                       = nullptr;
        CASESessionManager * caseSessionManager                                     = nullptr;
        TimerDelegate * timerDelegate                                               = nullptr;
        uint8_t maxConcurrentSessions                                               = 5;
        uint32_t connectionTimeoutSeconds                                           = 30;
        bool deferredOffer                                                          = false;
    };

    void DetachDefaultDelegates();

    FabricTable & mFabricTable;
    std::optional<MediaPipelineConfig> mMediaPipelineConfig;
    Clusters::CameraAvStreamManagement::CameraAVStreamManagementDelegate * mCustomAvsmDelegate = nullptr;
    Clusters::WebRTCTransportProvider::Delegate * mCustomWebrtcDelegate                        = nullptr;
    const Config mConfig;

    // Default delegates outlive the clusters that reference them (destroyed in reverse declaration order).
    std::optional<WebRTC::WebRTCTransportRequestorClient> mRequestorClient;
    std::optional<Clusters::CameraAvStreamManagement::DefaultCameraAVStreamManagementDelegate> mDefaultAvsmDelegate;
    std::optional<Clusters::WebRTCTransportProvider::DefaultWebRTCTransportProviderDelegate> mDefaultWebRTCDelegate;

    LazyRegisteredServerCluster<Clusters::CameraAvStreamManagement::CameraAVStreamManagementCluster> mCameraAVStreamMgmtCluster;
    LazyRegisteredServerCluster<Clusters::WebRTCTransportProvider::WebRTCTransportProviderCluster> mWebRTCProviderCluster;
};

} // namespace app
} // namespace chip
