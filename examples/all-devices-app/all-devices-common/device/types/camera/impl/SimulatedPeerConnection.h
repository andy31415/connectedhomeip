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
#include <lib/support/TimerDelegate.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace chip {
namespace app {

/**
 * Signaling-only WebRTC PeerConnection for platforms without a native WebRTC transport stack.
 *
 * Asynchronously emits syntactically valid SDP offers and answers on the Matter thread using
 * TimerDelegate so WebRTCTransportProvider state machines work end-to-end without real SRTP media.
 */
class SimulatedPeerConnection : public WebRTC::PeerConnection, private TimerContext
{
public:
    SimulatedPeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config, WebRTC::PeerConnection::Events & events,
                            TimerDelegate & timerDelegate);
    ~SimulatedPeerConnection() override;

    CHIP_ERROR CreateOffer() override;
    CHIP_ERROR CreateAnswer() override;
    CHIP_ERROR SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp) override;
    CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate & candidate) override;
    void UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds) override;
    void Close() override;

private:
    struct RemoteMediaSection
    {
        std::string mediaType;
        std::string protocol;
        std::string firstFormat;
        std::string mid;
        bool rejectedByRemote = false;
    };

    void TimerFired() override;
    std::string BuildSdp(WebRTC::SdpType type);
    CHIP_ERROR ScheduleNextEvent();

    WebRTC::PeerConnection::Events & mEvents;
    TimerDelegate & mTimerDelegate;
    uint16_t mSessionId = 0;
    uint32_t mSdpVersion = 1;
    bool mHasVideo       = false;
    bool mHasAudio       = false;
    bool mClosed         = false;
    bool mConnected      = false;
    std::vector<RemoteMediaSection> mRemoteSections;
    std::optional<WebRTC::SdpType> mPendingSdpType;
    bool mPendingConnected = false;
};

class SimulatedPeerConnectionFactory : public WebRTC::PeerConnectionFactory
{
public:
    explicit SimulatedPeerConnectionFactory(TimerDelegate & timerDelegate) : mTimerDelegate(timerDelegate) {}
    ~SimulatedPeerConnectionFactory() override = default;

    CHIP_ERROR Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                      std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override;

private:
    TimerDelegate & mTimerDelegate;
};

} // namespace app
} // namespace chip
