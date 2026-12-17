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
#include <device/capabilities/camera-av-stream-management/MediaFrameSource.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rtc {
class PeerConnection;
class Track;
} // namespace rtc

namespace chip::app {

/**
 * WebRTC::PeerConnection backed by third_party/libdatachannel.
 *
 * Marshals all libdatachannel thread callbacks onto the Matter thread via SystemLayer::ScheduleLambda
 * and receives Annex-B H.264 video and Opus audio frames as a MediaFrameSink.
 */
class LibDataChannelPeerConnection : public WebRTC::PeerConnection, public MediaFrameSink
{
public:
    LibDataChannelPeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config,
                                 WebRTC::PeerConnection::Events & events, MediaFrameSource & mediaSource);
    ~LibDataChannelPeerConnection() override;

    LibDataChannelPeerConnection(const LibDataChannelPeerConnection &)             = delete;
    LibDataChannelPeerConnection & operator=(const LibDataChannelPeerConnection &) = delete;

    // WebRTC::PeerConnection (Matter thread)
    CHIP_ERROR CreateOffer() override;
    CHIP_ERROR CreateAnswer() override;
    CHIP_ERROR SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp) override;
    CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate & candidate) override;
    void UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds) override;
    void Close() override;

    // MediaFrameSink (media capture/pacer thread)
    void OnVideoFrame(const EncodedVideoFrame & frame) override;
    void OnAudioFrame(const EncodedAudioFrame & frame) override;

private:
    static constexpr int32_t kUnboundStreamId = -1;

    struct CallbackState
    {
        CallbackState(WebRTC::PeerConnection::Events & eventsRef, MediaFrameSource & mediaSourceRef, uint16_t sid,
                      int32_t videoId) :
            events(eventsRef),
            mediaSource(mediaSourceRef), sessionId(sid), boundVideoStreamId(videoId)
        {}

        // Serializes Close() against background libdatachannel threads calling SystemLayer().ScheduleLambda().
        std::mutex scheduleMutex;
        std::atomic<bool> closed{ false };
        std::atomic<bool> closedReported{ false };
        WebRTC::PeerConnection::Events & events;
        MediaFrameSource & mediaSource;
        const uint16_t sessionId;
        std::atomic<int32_t> boundVideoStreamId{ kUnboundStreamId };
    };

    void ConfigurePeerCallbacks();
    void AttachVideoTrack(const std::string & mid, int payloadType);
    void AttachAudioTrack(const std::string & mid, int payloadType);
    void DetachTracks();
    bool MatchesVideoStream(std::optional<uint16_t> streamId) const;
    bool MatchesAudioStream(std::optional<uint16_t> streamId) const;

    MediaFrameSource & mMediaSource;
    std::shared_ptr<CallbackState> mState;
    std::shared_ptr<rtc::PeerConnection> mPeer;
    std::atomic<bool> mSendVideo{ false };
    std::atomic<bool> mSendAudio{ false };
    std::atomic<int32_t> mBoundAudioStreamId{ kUnboundStreamId };
    bool mTracksAdded    = false;
    bool mSinkRegistered = false;

    std::mutex mTrackMutex;
    std::shared_ptr<rtc::Track> mVideoTrack;
    std::shared_ptr<rtc::Track> mAudioTrack;
    std::mutex mVideoSendMutex;
    std::mutex mAudioSendMutex;
};

class LibDataChannelPeerConnectionFactory : public WebRTC::PeerConnectionFactory
{
public:
    explicit LibDataChannelPeerConnectionFactory(MediaFrameSource & mediaSource) : mMediaSource(mediaSource) {}
    ~LibDataChannelPeerConnectionFactory() override = default;

    CHIP_ERROR Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                      std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override;

private:
    MediaFrameSource & mMediaSource;
};

} // namespace chip::app
