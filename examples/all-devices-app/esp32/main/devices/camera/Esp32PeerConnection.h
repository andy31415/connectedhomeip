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

#include "PsramStaticTask.h"

#include <app/webrtc/PeerConnection.h>
#include <device/capabilities/camera-av-stream-management/MediaFrameSource.h>
#include <esp_peer.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace chip::app {

/**
 * @brief ESP32 PeerConnection backed by espressif/esp_peer.
 *
 * Lazily opens the underlying esp_peer session once the signaling role is known
 * (CONTROLLING on CreateOffer, CONTROLLED on CreateAnswer), serializes all
 * esp_peer_* operations on its dedicated loop task via bounded signaling and
 * video queues, and marshals all esp_peer callbacks onto the Matter thread via
 * ScheduleLambda.
 */
class Esp32PeerConnection : public WebRTC::PeerConnection, public MediaFrameSink
{
public:
    Esp32PeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config, WebRTC::PeerConnection::Events & events,
                        MediaFrameSource & mediaSource);
    ~Esp32PeerConnection() override;

    Esp32PeerConnection(const Esp32PeerConnection &)             = delete;
    Esp32PeerConnection & operator=(const Esp32PeerConnection &) = delete;

    // WebRTC::PeerConnection (called on the Matter thread)
    CHIP_ERROR CreateOffer() override;
    CHIP_ERROR CreateAnswer() override;
    CHIP_ERROR SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp) override;
    CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate & candidate) override;
    void UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds) override;
    void Close() override;

    // MediaFrameSink (called on the capture task thread)
    void OnVideoFrame(const EncodedVideoFrame & frame) override;

private:
    struct CallbackState
    {
        CallbackState(WebRTC::PeerConnection::Events & eventsRef, MediaFrameSource & mediaSourceRef,
                      Span<const uint16_t> videoIds) :
            sendVideo(!videoIds.empty()),
            videoStreamIds(videoIds.begin(), videoIds.end()), events(eventsRef), mediaSource(mediaSourceRef)
        {}

        void RequestKeyframes() const
        {
            std::vector<uint16_t> ids;
            {
                std::lock_guard<std::mutex> lock(streamMutex);
                if (!sendVideo)
                {
                    return;
                }
                ids = videoStreamIds;
            }
            if (ids.empty())
            {
                mediaSource.RequestKeyframe(std::nullopt);
                return;
            }
            for (uint16_t id : ids)
            {
                mediaSource.RequestKeyframe(id);
            }
        }

        std::atomic<bool> closed{ false };
        std::atomic<uint32_t> generation{ 0 };
        esp_peer_role_t role = ESP_PEER_ROLE_CONTROLLING;
        // Leaf mutex synchronizing stream filtering across Matter thread, capture task, and esp_peer loop task.
        mutable std::mutex streamMutex;
        bool sendVideo = false;
        std::vector<uint16_t> videoStreamIds;
        Esp32PeerConnection * self = nullptr; // Accessed strictly on the Matter thread.
        std::weak_ptr<CallbackState> weakSelf;
        std::deque<WebRTC::SdpType> expectedSdpTypes; // Accessed strictly on the Matter thread.
        WebRTC::PeerConnection::Events & events;
        MediaFrameSource & mediaSource;
    };

    struct PendingPeerEvent;

    struct IceServerStorage
    {
        std::string url;
        std::string username;
        std::string credential;
    };

    struct SignalingOp
    {
        enum class Kind : uint8_t
        {
            kNewConnection,
            kSdp,
            kCandidate,
        };

        Kind kind = Kind::kSdp;
        std::string payload;
    };

    struct HeapCapsDeleter
    {
        void operator()(uint8_t * ptr) const;
    };

    struct QueuedVideoFrame
    {
        uint32_t ptsMs = 0;
        size_t size    = 0;
        std::unique_ptr<uint8_t, HeapCapsDeleter> data;
    };

    static constexpr size_t kMaxQueuedVideoFrames = 3;

    struct VideoFrameQueue
    {
        std::array<QueuedVideoFrame, kMaxQueuedVideoFrames> frames;
        size_t count = 0;

        void Clear()
        {
            for (size_t i = 0; i < count; ++i)
            {
                frames[i] = QueuedVideoFrame{};
            }
            count = 0;
        }
    };

    CHIP_ERROR OpenPeer(esp_peer_role_t role);
    void EnqueueSignalingOp(SignalingOp op);
    void FlushPendingCandidatesToQueue();
    void ClearQueues();

    void OnPeerConnectedOnMatterThread();
    void OnPeerClosedOnMatterThread();
    bool MatchesVideoStream(std::optional<uint16_t> streamId) const;

    static void DispatchPendingEvent(PendingPeerEvent * evt);
    static void SchedulePendingEvent(PendingPeerEvent * evt);
    static void ScheduleStateFailure(const std::shared_ptr<CallbackState> & state);
    static int HandlePeerState(esp_peer_state_t state, void * ctx);
    static int HandlePeerMsg(esp_peer_msg_t * msg, void * ctx);
    static void LoopTaskEntry(void * arg);
    void RunPeerLoop();

    MediaFrameSource & mMediaSource;
    std::shared_ptr<CallbackState> mState;

    // Deep-copied session configuration
    uint16_t mSessionId                            = 0;
    WebRTC::IceTransportPolicy mIceTransportPolicy = WebRTC::IceTransportPolicy::kAll;
    bool mSinkRegistered                           = false; // Matter thread only.
    bool mClosedNotified                           = false; // Matter thread only.
    std::vector<IceServerStorage> mIceServerStorage;
    std::vector<esp_peer_ice_server_cfg_t> mIceServerCfgs;

    // Matter-thread staging before OpenPeer / CreateAnswer
    std::string mPendingRemoteOfferSdp;
    std::vector<std::string> mPendingCandidates;

    // Thread-safe queues drained exclusively by RunPeerLoop() so esp_peer is never called concurrently.
    std::mutex mSignalingQueueMutex;
    std::vector<SignalingOp> mSignalingQueue;

    std::mutex mVideoQueueMutex;
    VideoFrameQueue mVideoQueue;

    // Owned by Matter thread before task start and after task teardown; owned exclusively by RunPeerLoop while running.
    esp_peer_handle_t mPeer = nullptr;

    std::atomic<bool> mLoopRunning{ false };
    std::atomic<bool> mPeerConnected{ false };
    PsramStaticTask mLoopTask;
};

/**
 * @brief PeerConnectionFactory creating Esp32PeerConnection instances bound to a MediaFrameSource.
 */
class Esp32PeerConnectionFactory : public WebRTC::PeerConnectionFactory
{
public:
    explicit Esp32PeerConnectionFactory(MediaFrameSource & mediaSource);
    ~Esp32PeerConnectionFactory() override = default;

    CHIP_ERROR Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                      std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override;

private:
    MediaFrameSource & mMediaSource;
    bool mCertPreGenerated = false;
};

} // namespace chip::app
