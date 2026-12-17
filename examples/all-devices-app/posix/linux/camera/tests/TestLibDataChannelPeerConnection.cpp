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

#include "CameraTestHelpers.h"
#include "WebRtcLoopbackTestHelper.h"

#include <LibDataChannelPeerConnection.h>
#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvMediaController.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <platform/CHIPDeviceLayer.h>
#include <protocols/interaction_model/StatusCode.h>
#include <pw_unit_test/framework.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

namespace {

using namespace chip;
using namespace chip::app;
using chip::app::Testing::LinuxCameraTestFixture;
using chip::app::Testing::PlatformLoopGuard;
using chip::app::Testing::RunWebRtcLoopbackTest;
using chip::app::Testing::WebRtcInitiator;

using TestLibDataChannelPeerConnection = LinuxCameraTestFixture;

TEST_F(TestLibDataChannelPeerConnection, RejectsSFrameConfig)
{
    class NoOpEvents : public WebRTC::PeerConnection::Events
    {
    public:
        void OnLocalDescription(WebRTC::SdpType, CharSpan) override {}
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override {}
        void OnClosed() override {}
    };

    SimulatedAvMediaController controller;
    LibDataChannelPeerConnectionFactory factory(controller);
    NoOpEvents events;
    std::unique_ptr<WebRTC::PeerConnection> peer;

    const uint8_t kKey[] = { 1, 2, 3, 4 };
    const uint8_t kKid[] = { 9 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId    = 42;
    cfg.sFrameConfig = WebRTC::SFrameConfig{
        .cipherSuite = 1,
        .baseKey     = ByteSpan(kKey),
        .kid         = ByteSpan(kKid),
    };

    EXPECT_EQ(factory.Create(cfg, events, peer), CHIP_IM_GLOBAL_STATUS(DynamicConstraintError));
    EXPECT_EQ(peer, nullptr);
}

TEST_F(TestLibDataChannelPeerConnection, HandlesStaticPayloadTypesSdpMLineIndexAndRejectsUnsupportedOffers)
{
    PlatformLoopGuard platformGuard;
    ASSERT_SUCCESS(platformGuard.Init());

    SimulatedAvMediaController controller;
    LibDataChannelPeerConnectionFactory factory(controller);

    std::mutex mutex;
    std::condition_variable cv;
    std::string answerSdp;

    class CaptureEvents : public WebRTC::PeerConnection::Events
    {
    public:
        CaptureEvents(std::mutex & m, std::condition_variable & c, std::string & sdp) : mMutex(m), mCv(c), mSdp(sdp) {}
        void OnLocalDescription(WebRTC::SdpType type, CharSpan sdp) override
        {
            if (type == WebRTC::SdpType::kAnswer)
            {
                std::lock_guard<std::mutex> lock(mMutex);
                mSdp.assign(sdp.data(), sdp.size());
                mCv.notify_all();
            }
        }
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override {}
        void OnClosed() override {}

    private:
        std::mutex & mMutex;
        std::condition_variable & mCv;
        std::string & mSdp;
    };

    CaptureEvents events(mutex, cv, answerSdp);
    std::unique_ptr<WebRTC::PeerConnection> peer;
    struct PeerGuard
    {
        std::unique_ptr<WebRTC::PeerConnection> & p;
        ~PeerGuard()
        {
            if (p)
            {
                DeviceLayer::StackLock lock;
                p->Close();
                p.reset();
            }
        }
    } peerGuard{ peer };

    const uint16_t videoIds[] = { 1 };
    const uint16_t audioIds[] = { 1 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId      = 77;
    cfg.videoStreamIds = Span<const uint16_t>(videoIds);
    cfg.audioStreamIds = Span<const uint16_t>(audioIds);

    // An offer with only static PCMU/PCMA audio payload types (no H.264, no Opus) must be rejected cleanly.
    constexpr CharSpan kUnsupportedOffer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 0 8\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:0\r\n"
        "a=ice-ufrag:abcd\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx\r\n"
        "a=fingerprint:sha-256 00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13:14:15:16:17:18:19:1A:1B:1C:1D:1E:1F\r\n"
        "a=setup:actpass\r\n"
        "a=recvonly\r\n"_span;

    {
        DeviceLayer::StackLock lock;
        ASSERT_SUCCESS(factory.Create(cfg, events, peer));
        EXPECT_EQ(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kUnsupportedOffer), CHIP_ERROR_INVALID_ARGUMENT);
        peer->Close();
        peer.reset();
    }

    // An offer containing static payload types (0=PCMU, 8=PCMA without rtpmap) before Opus 111
    // plus an H.264 video section and a port-0 rejected section must negotiate without throwing.
    constexpr CharSpan kMixedOffer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 0 8 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:a0\r\n"
        "a=ice-ufrag:abcd\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx\r\n"
        "a=fingerprint:sha-256 00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13:14:15:16:17:18:19:1A:1B:1C:1D:1E:1F\r\n"
        "a=setup:actpass\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=recvonly\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:v1\r\n"
        "a=ice-ufrag:abcd\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx\r\n"
        "a=fingerprint:sha-256 00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13:14:15:16:17:18:19:1A:1B:1C:1D:1E:1F\r\n"
        "a=setup:actpass\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=recvonly\r\n"
        "m=video 0 UDP/TLS/RTP/SAVPF 96\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:v2\r\n"_span;

    {
        DeviceLayer::StackLock lock;
        ASSERT_SUCCESS(factory.Create(cfg, events, peer));
        ASSERT_SUCCESS(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kMixedOffer));
        ASSERT_SUCCESS(peer->CreateAnswer());

        // Candidate with sdpMLineIndex and no sdpMid resolves mid "v1" from the remote description.
        WebRTC::IceCandidate mlineCand;
        mlineCand.candidate     = "candidate:1 1 UDP 2122260223 127.0.0.1 50000 typ host"_span;
        mlineCand.sdpMLineIndex = 1;
        EXPECT_SUCCESS(peer->AddRemoteCandidate(mlineCand));
    }

    std::string mixedAnswerCopy;
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return !answerSdp.empty(); }));
        mixedAnswerCopy = answerSdp;
    }
    EXPECT_NE(mixedAnswerCopy.find("a=mid:a0"), std::string::npos);
    EXPECT_NE(mixedAnswerCopy.find("a=mid:v1"), std::string::npos);

    {
        DeviceLayer::StackLock lock;
        peer->Close();
        peer.reset();
    }

    // H.264 packetization-mode=0 and overflowing values (4294967297 wraps to 1 in 32-bit int)
    // must be skipped in favor of explicit packetization-mode=1.
    constexpr CharSpan kPacketizationModeOffer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 97 98\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:v0\r\n"
        "a=ice-ufrag:abcd\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx\r\n"
        "a=fingerprint:sha-256 00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13:14:15:16:17:18:19:1A:1B:1C:1D:1E:1F\r\n"
        "a=setup:actpass\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=0;profile-level-id=42e01f\r\n"
        "a=rtpmap:97 H264/90000\r\n"
        "a=fmtp:97 packetization-mode=4294967297;profile-level-id=42e01f\r\n"
        "a=rtpmap:98 H264/90000\r\n"
        "a=fmtp:98 packetization-mode=1;profile-level-id=42e01f\r\n"
        "a=recvonly\r\n"_span;

    {
        std::lock_guard<std::mutex> lock(mutex);
        answerSdp.clear();
    }
    {
        DeviceLayer::StackLock lock;
        ASSERT_SUCCESS(factory.Create(cfg, events, peer));
        ASSERT_SUCCESS(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kPacketizationModeOffer));
        ASSERT_SUCCESS(peer->CreateAnswer());
    }
    std::string pktAnswerCopy;
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return !answerSdp.empty(); }));
        pktAnswerCopy = answerSdp;
    }
    EXPECT_NE(pktAnswerCopy.find("a=rtpmap:98 H264/90000"), std::string::npos);
    EXPECT_EQ(pktAnswerCopy.find("a=rtpmap:96 H264/90000"), std::string::npos);
    EXPECT_EQ(pktAnswerCopy.find("a=rtpmap:97 H264/90000"), std::string::npos);

    // Out-of-range RTP payload types (> 127) must be rejected cleanly.
    constexpr CharSpan kOutOfRangePtOffer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 128\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:v0\r\n"
        "a=ice-ufrag:abcd\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx\r\n"
        "a=fingerprint:sha-256 00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13:14:15:16:17:18:19:1A:1B:1C:1D:1E:1F\r\n"
        "a=setup:actpass\r\n"
        "a=rtpmap:128 H264/90000\r\n"
        "a=recvonly\r\n"_span;

    {
        DeviceLayer::StackLock lock;
        peer->Close();
        peer.reset();
        ASSERT_SUCCESS(factory.Create(cfg, events, peer));
        EXPECT_EQ(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kOutOfRangePtOffer), CHIP_ERROR_INVALID_ARGUMENT);
    }
}

TEST_F(TestLibDataChannelPeerConnection, RemoteOfferLoopbackStreamsSimulatedAv)
{
    SimulatedAvMediaController controller;
    RunWebRtcLoopbackTest(controller, WebRtcInitiator::kRemoteOffer, /* verifyStreamSwitch = */ true);
}

TEST_F(TestLibDataChannelPeerConnection, LocalOfferLoopbackStreamsSimulatedAv)
{
    SimulatedAvMediaController controller;
    RunWebRtcLoopbackTest(controller, WebRtcInitiator::kLocalOffer);
}

TEST_F(TestLibDataChannelPeerConnection, UpdateStreamsRequestsKeyframeOnVideoStreamChange)
{
    PlatformLoopGuard platformGuard;
    ASSERT_SUCCESS(platformGuard.Init());

    class SpyMediaSource : public MediaFrameSource
    {
    public:
        void AddMediaSink(MediaFrameSink *) override {}
        void RemoveMediaSink(MediaFrameSink *) override {}
        void RequestKeyframe(std::optional<uint16_t> videoStreamId = std::nullopt) override
        {
            keyframeRequests.push_back(videoStreamId);
        }

        std::vector<std::optional<uint16_t>> keyframeRequests;
    };

    class NoOpEvents : public WebRTC::PeerConnection::Events
    {
    public:
        void OnLocalDescription(WebRTC::SdpType, CharSpan) override {}
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override {}
        void OnClosed() override {}
    };

    SpyMediaSource spy;
    NoOpEvents events;
    LibDataChannelPeerConnectionFactory factory(spy);
    std::unique_ptr<WebRTC::PeerConnection> peer;

    const uint16_t initVideo[] = { 1 };
    const uint16_t initAudio[] = { 1 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId      = 88;
    cfg.videoStreamIds = Span<const uint16_t>(initVideo);
    cfg.audioStreamIds = Span<const uint16_t>(initAudio);

    {
        DeviceLayer::StackLock lock;
        ASSERT_SUCCESS(factory.Create(cfg, events, peer));

        // Audio-only change must not request a video keyframe.
        const uint16_t newAudio[] = { 3 };
        peer->UpdateStreams(Span<const uint16_t>(initVideo), Span<const uint16_t>(newAudio));
        EXPECT_TRUE(spy.keyframeRequests.empty());

        // Switching video stream ID must request a keyframe for the new video stream.
        const uint16_t newVideo[] = { 2 };
        peer->UpdateStreams(Span<const uint16_t>(newVideo), Span<const uint16_t>(newAudio));
        ASSERT_EQ(spy.keyframeRequests.size(), 1U);
        EXPECT_EQ(spy.keyframeRequests[0], std::optional<uint16_t>(2));

        // Disabling video must not request a keyframe; re-enabling it must request one.
        peer->UpdateStreams(Span<const uint16_t>(), Span<const uint16_t>(newAudio));
        EXPECT_EQ(spy.keyframeRequests.size(), 1U);

        peer->UpdateStreams(Span<const uint16_t>(newVideo), Span<const uint16_t>(newAudio));
        ASSERT_EQ(spy.keyframeRequests.size(), 2U);
        EXPECT_EQ(spy.keyframeRequests[1], std::optional<uint16_t>(2));

        peer->Close();
        peer.reset();
    }
}

} // namespace
