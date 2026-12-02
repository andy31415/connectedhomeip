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

#include <app/webrtc/PeerConnection.h>
#include <esp_peer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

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
 * @brief Sink receiving Annex-B H.264 video frames from an Esp32VideoSource.
 */
class Esp32VideoFrameSink
{
public:
    virtual ~Esp32VideoFrameSink()                                                                = default;
    virtual void OnVideoFrame(uint32_t ptsMs, const uint8_t * data, size_t size, bool isKeyframe) = 0;
};

/**
 * @brief Board-agnostic video source seam between an ESP32 camera controller and Esp32PeerConnection.
 */
class Esp32VideoSource
{
public:
    virtual ~Esp32VideoSource()                              = default;
    virtual void AddVideoSink(Esp32VideoFrameSink * sink)    = 0;
    virtual void RemoveVideoSink(Esp32VideoFrameSink * sink) = 0;
    virtual void RequestKeyframe()                           = 0;
    virtual uint16_t GetVideoWidth() const                   = 0;
    virtual uint16_t GetVideoHeight() const                  = 0;
    virtual uint16_t GetActiveVideoFps() const               = 0;
};

/**
 * @brief ESP32 PeerConnection backed by espressif/esp_peer.
 *
 * Lazily opens the underlying esp_peer session once the signaling role is known
 * (CONTROLLING on CreateOffer, CONTROLLED on CreateAnswer), serializes all
 * esp_peer_* operations on its dedicated loop task via bounded signaling and
 * video queues, and marshals all esp_peer callbacks onto the Matter thread via
 * ScheduleLambda.
 */
class Esp32PeerConnection : public WebRTC::PeerConnection, public Esp32VideoFrameSink
{
public:
    struct CallbackState
    {
        CallbackState(WebRTC::PeerConnection::Events & eventsRef, Esp32VideoSource & videoSourceRef) :
            events(eventsRef), videoSource(videoSourceRef)
        {}

        std::atomic<bool> closed{ false };
        esp_peer_role_t role       = ESP_PEER_ROLE_CONTROLLING;
        Esp32PeerConnection * self = nullptr; // Accessed strictly on the Matter thread.
        std::weak_ptr<CallbackState> weakSelf;
        std::deque<WebRTC::SdpType> expectedSdpTypes; // Accessed strictly on the Matter thread.
        WebRTC::PeerConnection::Events & events;
        Esp32VideoSource & videoSource;
    };

    Esp32PeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config, WebRTC::PeerConnection::Events & events,
                        Esp32VideoSource & videoSource);
    ~Esp32PeerConnection() override;

    // WebRTC::PeerConnection (called on the Matter thread)
    CHIP_ERROR CreateOffer() override;
    CHIP_ERROR CreateAnswer() override;
    CHIP_ERROR SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp) override;
    CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate & candidate) override;
    void Close() override;

    // Esp32VideoFrameSink (called on the capture task thread)
    void OnVideoFrame(uint32_t ptsMs, const uint8_t * data, size_t size, bool isKeyframe) override;

    void OnPeerConnectedOnMatterThread();
    void OnPeerClosedOnMatterThread();

private:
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

    struct QueuedVideoFrame
    {
        uint32_t ptsMs  = 0;
        bool isKeyframe = false;
        std::vector<uint8_t> data;
    };

    CHIP_ERROR OpenPeer(esp_peer_role_t role);
    void EnqueueSignalingOp(SignalingOp op);
    void FlushPendingCandidatesToQueue();
    void ClearQueues();

    static int HandlePeerState(esp_peer_state_t state, void * ctx);
    static int HandlePeerMsg(esp_peer_msg_t * msg, void * ctx);
    static void LoopTaskEntry(void * arg);
    void RunPeerLoop();

    Esp32VideoSource & mVideoSource;
    std::shared_ptr<CallbackState> mState;

    // Deep-copied session configuration
    uint16_t mSessionId                            = 0;
    WebRTC::IceTransportPolicy mIceTransportPolicy = WebRTC::IceTransportPolicy::kAll;
    bool mSendVideo                                = false;
    std::vector<IceServerStorage> mIceServerStorage;
    std::vector<esp_peer_ice_server_cfg_t> mIceServerCfgs;

    // Matter-thread staging before OpenPeer / CreateAnswer
    std::string mPendingRemoteOfferSdp;
    std::vector<std::string> mPendingCandidates;

    // Thread-safe queues drained exclusively by RunPeerLoop() so esp_peer is never called concurrently.
    std::mutex mSignalingQueueMutex;
    std::vector<SignalingOp> mSignalingQueue;

    std::mutex mVideoQueueMutex;
    std::deque<QueuedVideoFrame> mVideoQueue;

    // Owned by Matter thread before task start and after task teardown; owned exclusively by RunPeerLoop while running.
    esp_peer_handle_t mPeer = nullptr;

    std::atomic<bool> mLoopRunning{ false };
    std::atomic<bool> mPeerConnected{ false };
    TaskHandle_t mLoopTaskHandle   = nullptr;
    StackType_t * mLoopTaskStack   = nullptr;
    StaticTask_t * mLoopTaskTcb    = nullptr;
    SemaphoreHandle_t mLoopDoneSem = nullptr;
};

/**
 * @brief PeerConnectionFactory creating Esp32PeerConnection instances bound to an Esp32VideoSource.
 */
class Esp32PeerConnectionFactory : public WebRTC::PeerConnectionFactory
{
public:
    explicit Esp32PeerConnectionFactory(Esp32VideoSource & videoSource);
    ~Esp32PeerConnectionFactory() override = default;

    CHIP_ERROR Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                      std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override;

private:
    Esp32VideoSource & mVideoSource;
    bool mCertPreGenerated = false;
};

} // namespace chip::app
