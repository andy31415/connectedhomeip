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

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <app/clusters/camera-av-stream-management-server/PrivacyObserver.h>
#include <app/clusters/webrtc-transport-provider-server/WebRTCTransportProviderCluster.h>
#include <app/webrtc/PeerConnection.h>
#include <app/webrtc/WebRTCTransportRequestorClient.h>
#include <lib/core/CHIPError.h>
#include <lib/core/ScopedNodeId.h>
#include <lib/support/TimerDelegate.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace chip {
namespace app {
namespace Clusters {
namespace WebRTCTransportProvider {

/**
 * Default SDK implementation of WebRTCTransportProvider::Delegate owning session state,
 * connection timeout timers, SFrame validation, AVSM stream validation/ref-counting,
 * privacy-mode enforcement, and outbound WebRTCTransportRequestor signaling.
 *
 * Lifetime: Call Shutdown() and detach cluster pointers via SetWebRTCTransportProvider(nullptr)
 * and SetAvsmCluster(nullptr) before destroying either cluster instance.
 */
class DefaultWebRTCTransportProviderDelegate : public Delegate,
                                               public CameraAvStreamManagement::PrivacyObserver,
                                               public WebRTC::WebRTCTransportRequestorClient::Callback
{
public:
    struct Context
    {
        WebRTC::PeerConnectionFactory & peerFactory;
        WebRTC::WebRTCTransportRequestorClient & requestorClient;
        TimerDelegate & timerDelegate;
        CameraAvStreamManagement::CameraAVStreamManagementCluster * avsmCluster = nullptr;
        /// Optional override for UTC clock availability check. When null, queries
        /// System::SystemClock().GetClock_RealTime().
        std::function<bool()> isUtcTimeNull = nullptr;
        uint8_t maxConcurrentSessions       = 5;
        uint32_t connectionTimeoutSeconds   = 30;
        bool deferredOffer                  = false;
    };

    explicit DefaultWebRTCTransportProviderDelegate(Context context);
    ~DefaultWebRTCTransportProviderDelegate() override;

    DefaultWebRTCTransportProviderDelegate(const DefaultWebRTCTransportProviderDelegate &)             = delete;
    DefaultWebRTCTransportProviderDelegate & operator=(const DefaultWebRTCTransportProviderDelegate &) = delete;

    void SetAvsmCluster(CameraAvStreamManagement::CameraAVStreamManagementCluster * avsmCluster)
    {
        mContext.avsmCluster = avsmCluster;
    }
    void SetWebRTCTransportProvider(WebRTCTransportProviderCluster * providerCluster) { mProviderCluster = providerCluster; }
    void Shutdown();

    size_t SessionCount() const { return mSessions.size(); }
    bool HasSession(uint16_t sessionId) const;

    // WebRTCTransportProvider::Delegate
    CHIP_ERROR HandleSolicitOffer(const OfferRequestArgs & args, WebRTCSessionStruct & outSession,
                                  bool & outDeferredOffer) override;
    CHIP_ERROR HandleProvideOffer(const ProvideOfferRequestArgs & args, WebRTCSessionStruct & outSession) override;
    CHIP_ERROR HandleProvideAnswer(uint16_t sessionId, const std::string & sdpAnswer) override;
    CHIP_ERROR HandleProvideICECandidates(uint16_t sessionId, const std::vector<ICECandidateStruct> & candidates) override;
    CHIP_ERROR HandleEndSession(uint16_t sessionId, WebRTCEndReasonEnum reasonCode) override;

    CHIP_ERROR ValidateStreamUsage(StreamUsageEnum streamUsage, Optional<std::vector<uint16_t>> & videoStreams,
                                   Optional<std::vector<uint16_t>> & audioStreams) override;
    CHIP_ERROR ValidateVideoStreamID(uint16_t videoStreamId) override;
    CHIP_ERROR ValidateAudioStreamID(uint16_t audioStreamId) override;
    CHIP_ERROR ValidateVideoStreams(const std::vector<uint16_t> & videoStreams) override;
    CHIP_ERROR ValidateAudioStreams(const std::vector<uint16_t> & audioStreams) override;
    CHIP_ERROR IsStreamUsageSupported(StreamUsageEnum streamUsage) override;
    CHIP_ERROR IsHardPrivacyModeActive(bool & isActive) override;
    CHIP_ERROR IsSoftRecordingPrivacyModeActive(bool & isActive) override;
    CHIP_ERROR IsSoftLivestreamPrivacyModeActive(bool & isActive) override;
    bool HasAllocatedVideoStreams() override;
    bool HasAllocatedAudioStreams() override;
    CHIP_ERROR ValidateSFrameConfig(uint16_t cipherSuite, size_t baseKeyLength) override;
    CHIP_ERROR IsUTCTimeNull(bool & isNull) override;

    // CameraAvStreamManagement::PrivacyObserver
    void OnSoftLivestreamPrivacyModeChanged(bool enabled) override;
    void OnSoftRecordingPrivacyModeChanged(bool enabled) override;
    void OnHardPrivacyModeChanged(bool enabled) override;

    // WebRTC::WebRTCTransportRequestorClient::Callback
    void OnCommandResult(uint16_t sessionId, CHIP_ERROR err, Protocols::InteractionModel::Status status) override;

private:
    static constexpr size_t kMaxBufferedRemoteCandidates = 64;
    static constexpr size_t kMaxBufferedLocalCandidates  = 64;
    static constexpr size_t kMaxPendingEndSessions       = 16;

    enum class SessionState : uint8_t
    {
        kDeferredOffer,
        kWaitingLocalOffer,
        kWaitingRemoteAnswer,
        kWaitingLocalAnswer,
        kActive,
        kPendingEnd,
    };

    struct BufferedCandidate
    {
        std::string candidate;
        std::optional<std::string> sdpMid;
        std::optional<uint16_t> sdpMLineIndex;
    };

    struct PendingLocalDescription
    {
        WebRTC::SdpType type = WebRTC::SdpType::kOffer;
        std::string sdp;
    };

    struct DeferredOfferParams
    {
        struct OwnedIceServer
        {
            std::vector<std::string> urls;
            std::string username;
            std::string credential;
        };

        std::vector<OwnedIceServer> iceServers;
        std::optional<WebRTC::IceTransportPolicy> iceTransportPolicy;
        std::optional<uint16_t> sFrameCipherSuite;
        std::vector<uint8_t> sFrameBaseKey;
        std::vector<uint8_t> sFrameKid;
    };

    struct Session
    {
        class EventsAdapter : public WebRTC::PeerConnection::Events
        {
        public:
            EventsAdapter(DefaultWebRTCTransportProviderDelegate & ownerRef, uint16_t id) : owner(ownerRef), sessionId(id) {}
            void OnLocalDescription(WebRTC::SdpType type, CharSpan sdp) override
            {
                if (active)
                {
                    owner.OnPeerLocalDescription(sessionId, type, sdp);
                }
            }
            void OnLocalCandidate(const WebRTC::IceCandidate & candidate) override
            {
                if (active)
                {
                    owner.OnPeerLocalCandidate(sessionId, candidate);
                }
            }
            void OnConnected() override
            {
                if (active)
                {
                    owner.OnPeerConnected(sessionId);
                }
            }
            void OnClosed() override
            {
                if (active)
                {
                    owner.OnPeerClosed(sessionId);
                }
            }

            DefaultWebRTCTransportProviderDelegate & owner;
            uint16_t sessionId;
            bool active = true;
        };

        class TimeoutTimer : public TimerContext
        {
        public:
            TimeoutTimer(DefaultWebRTCTransportProviderDelegate & ownerRef, uint16_t id) : owner(ownerRef), sessionId(id) {}
            void TimerFired() override { owner.OnSessionTimeout(sessionId); }

            DefaultWebRTCTransportProviderDelegate & owner;
            uint16_t sessionId;
        };

        class PendingEndTimer : public TimerContext
        {
        public:
            PendingEndTimer(DefaultWebRTCTransportProviderDelegate & ownerRef, uint16_t id) : owner(ownerRef), sessionId(id) {}
            void TimerFired() override { owner.OnPendingEndTimerFired(sessionId); }

            DefaultWebRTCTransportProviderDelegate & owner;
            uint16_t sessionId;
        };

        class SignalTimer : public TimerContext
        {
        public:
            SignalTimer(DefaultWebRTCTransportProviderDelegate & ownerRef, uint16_t id) : owner(ownerRef), sessionId(id) {}
            void TimerFired() override { owner.OnSignalTimerFired(sessionId); }

            DefaultWebRTCTransportProviderDelegate & owner;
            uint16_t sessionId;
        };

        Session(DefaultWebRTCTransportProviderDelegate & owner, uint16_t id) :
            sessionId(id), events(owner, id), timeoutTimer(owner, id), pendingEndTimer(owner, id), signalTimer(owner, id)
        {}

        uint16_t sessionId = 0;
        ScopedNodeId peer;
        EndpointId originatingEndpointId = kInvalidEndpointId;
        StreamUsageEnum streamUsage      = StreamUsageEnum::kUnknownEnumValue;
        std::vector<uint16_t> videoStreams;
        std::vector<uint16_t> audioStreams;
        SessionState state = SessionState::kWaitingLocalOffer;

        bool localDescriptionSent            = false;
        bool hasRemoteDescription            = false;
        bool receivedRemoteAnswer            = false;
        bool streamsAcquired                 = false;
        bool deferSignalDispatch             = false;
        WebRTCEndReasonEnum pendingEndReason = WebRTCEndReasonEnum::kOutOfResources;

        std::optional<PendingLocalDescription> pendingLocalDescription;
        std::optional<DeferredOfferParams> deferredOfferParams;
        std::vector<BufferedCandidate> pendingLocalCandidates;
        std::vector<BufferedCandidate> pendingRemoteCandidates;
        std::unique_ptr<WebRTC::PeerConnection> peerConnection;

        EventsAdapter events;
        TimeoutTimer timeoutTimer;
        PendingEndTimer pendingEndTimer;
        SignalTimer signalTimer;
    };

    class RetireTimer : public TimerContext
    {
    public:
        explicit RetireTimer(DefaultWebRTCTransportProviderDelegate & ownerRef) : owner(ownerRef) {}
        void TimerFired() override { owner.OnRetireTimerFired(); }

        DefaultWebRTCTransportProviderDelegate & owner;
    };

    void OnPeerLocalDescription(uint16_t sessionId, WebRTC::SdpType type, CharSpan sdp);
    void OnPeerLocalCandidate(uint16_t sessionId, const WebRTC::IceCandidate & candidate);
    void OnPeerConnected(uint16_t sessionId);
    void OnPeerClosed(uint16_t sessionId);
    void OnSessionTimeout(uint16_t sessionId);
    void OnPendingEndTimerFired(uint16_t sessionId);
    void OnSignalTimerFired(uint16_t sessionId);
    void OnRetireTimerFired();
    void DrainRetiredSessions();
    void StartDeferredOffer(uint16_t sessionId);

    void SendLocalDescription(uint16_t sessionId, WebRTC::SdpType type, CharSpan sdp);
    void FlushPendingCandidates(uint16_t sessionId);
    CHIP_ERROR FlushPendingRemoteCandidates(uint16_t sessionId);
    void SendSingleCandidate(const Session & session, const WebRTC::IceCandidate & candidate);
    void CleanupSession(uint16_t sessionId);

    size_t ActiveSessionCount() const;
    size_t PendingEndSessionCount() const;

    template <typename Predicate>
    void EndSessionsMatching(Predicate && predicate, WebRTCEndReasonEnum reason);

    CHIP_ERROR AcquireStreams(const std::vector<uint16_t> & audioStreams, const std::vector<uint16_t> & videoStreams);
    void ReleaseStreams(const std::vector<uint16_t> & audioStreams, const std::vector<uint16_t> & videoStreams);

    Session * InsertSession(std::unique_ptr<Session> session);
    Session * FindSession(uint16_t sessionId);
    static void PopulateOutSession(const Session & session, WebRTCSessionStruct & outSession);

    Context mContext;
    WebRTCTransportProviderCluster * mProviderCluster = nullptr;
    std::vector<std::unique_ptr<Session>> mSessions;
    std::vector<std::unique_ptr<Session>> mRetiredSessions;
    RetireTimer mRetireTimer;
    uint32_t mPeerEventDepth   = 0;
    bool mRetireTimerScheduled = false;
};

} // namespace WebRTCTransportProvider
} // namespace Clusters
} // namespace app
} // namespace chip
