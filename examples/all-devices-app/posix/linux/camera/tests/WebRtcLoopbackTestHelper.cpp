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

#include "WebRtcLoopbackTestHelper.h"

#include <LibDataChannelPeerConnection.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <platform/CHIPDeviceLayer.h>
#include <pw_unit_test/framework.h>
#include <rtc/rtc.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace chip::app::Testing {

using namespace chip::app::Clusters::CameraAvStreamManagement;

CHIP_ERROR PlatformLoopGuard::Init()
{
    ReturnErrorOnFailure(DeviceLayer::PlatformMgr().InitChipStack());
    mStackInitialized = true;
    ReturnErrorOnFailure(DeviceLayer::PlatformMgr().StartEventLoopTask());
    mLoopStarted = true;
    return CHIP_NO_ERROR;
}

PlatformLoopGuard::~PlatformLoopGuard()
{
    if (mLoopStarted)
    {
        EXPECT_SUCCESS(DeviceLayer::PlatformMgr().StopEventLoopTask());
    }
    if (mStackInitialized)
    {
        DeviceLayer::PlatformMgr().Shutdown();
    }
}

void RunWebRtcLoopbackTest(StreamingCameraMediaController & mediaSource, WebRtcInitiator initiator, bool verifyStreamSwitch)
{
    PlatformLoopGuard platformGuard;
    ASSERT_SUCCESS(platformGuard.Init());

    struct StreamGuard
    {
        StreamingCameraMediaController & source;
        bool videoStarted      = false;
        bool audioStarted      = false;
        uint16_t videoStreamId = 1;
        uint16_t audioStreamId = 1;
        ~StreamGuard()
        {
            if (audioStarted)
            {
                EXPECT_SUCCESS(source.StopAudioStream(audioStreamId));
            }
            if (videoStarted)
            {
                EXPECT_SUCCESS(source.StopVideoStream(videoStreamId));
            }
        }
    } streamGuard{ mediaSource };

    VideoStreamStruct videoStream;
    videoStream.videoStreamID    = 1;
    videoStream.maxResolution    = { 320, 240 };
    videoStream.maxFrameRate     = 15;
    videoStream.maxBitRate       = 500000;
    videoStream.keyFrameInterval = 1000;
    ASSERT_SUCCESS(mediaSource.StartVideoStream(videoStream));
    streamGuard.videoStarted = true;

    AudioStreamStruct audioStream;
    audioStream.audioStreamID = 1;
    audioStream.sampleRate    = 48000;
    audioStream.channelCount  = 1;
    audioStream.bitRate       = 32000;
    ASSERT_SUCCESS(mediaSource.StartAudioStream(audioStream));
    streamGuard.audioStarted = true;

    struct SharedState
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool shuttingDown      = false;
        bool providerConnected = false;
        uint32_t rxVideo       = 0;
        uint32_t rxAudio       = 0;
        std::string remoteSdp;
        std::vector<std::pair<std::string, std::string>> remoteCandidates;
        std::vector<std::shared_ptr<rtc::Track>> remoteTracks;
    };
    SharedState state;

    rtc::Configuration remoteCfg;
    remoteCfg.bindAddress = "127.0.0.1";
    auto remotePeer       = std::make_shared<rtc::PeerConnection>(remoteCfg);

    auto attachTrackCounter = [&](const std::shared_ptr<rtc::Track> & track, bool isVideo) {
        track->onMessage(
            [&state, isVideo](rtc::binary /* data */) {
                std::lock_guard<std::mutex> lock(state.mutex);
                if (isVideo)
                {
                    ++state.rxVideo;
                }
                else
                {
                    ++state.rxAudio;
                }
                state.cv.notify_all();
            },
            nullptr);
    };

    if (initiator == WebRtcInitiator::kRemoteOffer)
    {
        rtc::Description::Video rxVideo("0", rtc::Description::Direction::RecvOnly);
        rxVideo.addH264Codec(96);
        auto videoTrack = remotePeer->addTrack(rxVideo);
        attachTrackCounter(videoTrack, /* isVideo = */ true);

        rtc::Description::Audio rxAudio("1", rtc::Description::Direction::RecvOnly);
        rxAudio.addOpusCodec(111);
        auto audioTrack = remotePeer->addTrack(rxAudio);
        attachTrackCounter(audioTrack, /* isVideo = */ false);

        std::lock_guard<std::mutex> lock(state.mutex);
        state.remoteTracks.push_back(std::move(videoTrack));
        state.remoteTracks.push_back(std::move(audioTrack));
    }
    else
    {
        remotePeer->onTrack([&](std::shared_ptr<rtc::Track> track) {
            const bool isVideo = (track->description().type() == "video");
            attachTrackCounter(track, isVideo);
            std::lock_guard<std::mutex> lock(state.mutex);
            if (!state.shuttingDown)
            {
                state.remoteTracks.push_back(std::move(track));
            }
            else
            {
                track->resetCallbacks();
                track->close();
            }
        });
    }

    class ProviderEvents : public WebRTC::PeerConnection::Events
    {
    public:
        ProviderEvents(std::shared_ptr<rtc::PeerConnection> remote, SharedState & shared, WebRtcInitiator mode) :
            mRemote(std::move(remote)), mState(shared), mMode(mode)
        {}

        void OnLocalDescription(WebRTC::SdpType type, CharSpan sdp) override
        {
            const WebRTC::SdpType expectedType =
                (mMode == WebRtcInitiator::kRemoteOffer) ? WebRTC::SdpType::kAnswer : WebRTC::SdpType::kOffer;
            if (type != expectedType)
            {
                return;
            }
            const rtc::Description::Type rtcType = (mMode == WebRtcInitiator::kRemoteOffer) ? rtc::Description::Type::Answer
                                                                                            : rtc::Description::Type::Offer;
            try
            {
                mRemote->setRemoteDescription(rtc::Description(std::string(sdp.data(), sdp.size()), rtcType));
            }
            catch (const std::exception & ex)
            {
                std::lock_guard<std::mutex> lock(mState.mutex);
                if (!mState.shuttingDown)
                {
                    ADD_FAILURE() << "Unexpected setRemoteDescription exception: " << ex.what();
                }
            }
        }

        void OnLocalCandidate(const WebRTC::IceCandidate & candidate) override
        {
            try
            {
                std::string cand(candidate.candidate.data(), candidate.candidate.size());
                if (candidate.sdpMid.has_value())
                {
                    mRemote->addRemoteCandidate(
                        rtc::Candidate(cand, std::string(candidate.sdpMid->data(), candidate.sdpMid->size())));
                }
                else
                {
                    mRemote->addRemoteCandidate(rtc::Candidate(cand));
                }
            }
            catch (const std::exception & ex)
            {
                std::lock_guard<std::mutex> lock(mState.mutex);
                if (!mState.shuttingDown)
                {
                    ADD_FAILURE() << "Unexpected addRemoteCandidate exception: " << ex.what();
                }
            }
        }

        void OnConnected() override
        {
            std::lock_guard<std::mutex> lock(mState.mutex);
            mState.providerConnected = true;
            mState.cv.notify_all();
        }

        void OnClosed() override {}

    private:
        std::shared_ptr<rtc::PeerConnection> mRemote;
        SharedState & mState;
        WebRtcInitiator mMode;
    };

    ProviderEvents providerEvents(remotePeer, state, initiator);
    LibDataChannelPeerConnectionFactory factory(mediaSource);
    std::unique_ptr<WebRTC::PeerConnection> providerPeer;

    struct PeerTeardownGuard
    {
        SharedState & shared;
        std::shared_ptr<rtc::PeerConnection> & remote;
        std::unique_ptr<WebRTC::PeerConnection> & provider;
        ~PeerTeardownGuard()
        {
            {
                std::lock_guard<std::mutex> lock(shared.mutex);
                shared.shuttingDown = true;
            }
            // Close provider first so Matter-thread ProviderEvents callbacks stop before tearing down remotePeer.
            if (provider)
            {
                DeviceLayer::StackLock lock;
                provider->Close();
                provider.reset();
            }
            // Reset peer callbacks before resetting/closing tracked remote tracks and remote->close().
            if (remote)
            {
                remote->resetCallbacks();
            }
            std::vector<std::shared_ptr<rtc::Track>> tracksToClose;
            {
                std::lock_guard<std::mutex> lock(shared.mutex);
                tracksToClose.swap(shared.remoteTracks);
            }
            for (auto & t : tracksToClose)
            {
                if (t)
                {
                    t->resetCallbacks();
                    t->close();
                }
            }
            if (remote)
            {
                remote->close();
            }
        }
    } peerTeardownGuard{ state, remotePeer, providerPeer };

    const uint16_t videoIds[] = { 1 };
    const uint16_t audioIds[] = { 1 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId      = (initiator == WebRtcInitiator::kRemoteOffer) ? 1 : 2;
    cfg.videoStreamIds = Span<const uint16_t>(videoIds);
    cfg.audioStreamIds = Span<const uint16_t>(audioIds);

    remotePeer->onLocalDescription([&](rtc::Description desc) {
        const rtc::Description::Type wantedType = (initiator == WebRtcInitiator::kRemoteOffer) ? rtc::Description::Type::Offer
                                                                                               : rtc::Description::Type::Answer;
        if (desc.type() != wantedType)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(state.mutex);
        state.remoteSdp = std::string(desc);
        state.cv.notify_all();
    });

    remotePeer->onLocalCandidate([&](rtc::Candidate cand) {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.remoteCandidates.emplace_back(cand.candidate(), cand.mid());
        state.cv.notify_all();
    });

    {
        DeviceLayer::StackLock lock;
        ASSERT_SUCCESS(factory.Create(cfg, providerEvents, providerPeer));
        if (initiator == WebRtcInitiator::kLocalOffer)
        {
            ASSERT_SUCCESS(providerPeer->CreateOffer());
        }
    }

    if (initiator == WebRtcInitiator::kRemoteOffer)
    {
        remotePeer->setLocalDescription(rtc::Description::Type::Offer);
    }

    std::string remoteSdpCopy;
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        ASSERT_TRUE(state.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return !state.remoteSdp.empty(); }));
        remoteSdpCopy = state.remoteSdp;
    }

    {
        DeviceLayer::StackLock lock;
        if (initiator == WebRtcInitiator::kRemoteOffer)
        {
            ASSERT_SUCCESS(providerPeer->SetRemoteDescription(WebRTC::SdpType::kOffer,
                                                              CharSpan(remoteSdpCopy.data(), remoteSdpCopy.size())));
            ASSERT_SUCCESS(providerPeer->CreateAnswer());
        }
        else
        {
            ASSERT_SUCCESS(providerPeer->SetRemoteDescription(WebRTC::SdpType::kAnswer,
                                                              CharSpan(remoteSdpCopy.data(), remoteSdpCopy.size())));
        }
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    size_t sentCandIdx  = 0;
    while (std::chrono::steady_clock::now() < deadline)
    {
        std::vector<std::pair<std::string, std::string>> toForward;
        bool done = false;
        {
            std::unique_lock<std::mutex> lock(state.mutex);
            state.cv.wait_until(lock, deadline, [&]() {
                return sentCandIdx < state.remoteCandidates.size() ||
                    (state.providerConnected && state.rxVideo >= 5 && state.rxAudio >= 5);
            });
            while (sentCandIdx < state.remoteCandidates.size())
            {
                toForward.push_back(state.remoteCandidates[sentCandIdx++]);
            }
            done = state.providerConnected && state.rxVideo >= 5 && state.rxAudio >= 5;
        }
        if (!toForward.empty())
        {
            DeviceLayer::StackLock lock;
            for (const auto & [cand, mid] : toForward)
            {
                WebRTC::IceCandidate ic;
                ic.candidate = CharSpan(cand.data(), cand.size());
                if (!mid.empty())
                {
                    ic.sdpMid = CharSpan(mid.data(), mid.size());
                }
                LogErrorOnFailure(providerPeer->AddRemoteCandidate(ic));
            }
        }
        if (done)
        {
            break;
        }
    }

    {
        std::lock_guard<std::mutex> lock(state.mutex);
        EXPECT_TRUE(state.providerConnected);
        EXPECT_GE(state.rxVideo, 5U);
        EXPECT_GE(state.rxAudio, 5U);
    }

    if (!verifyStreamSwitch)
    {
        return;
    }

    // Rebind to new video/audio stream IDs (simulating a re-offer stream switch) and verify media resumes.
    ASSERT_SUCCESS(mediaSource.StopVideoStream(streamGuard.videoStreamId));
    streamGuard.videoStarted = false;
    ASSERT_SUCCESS(mediaSource.StopAudioStream(streamGuard.audioStreamId));
    streamGuard.audioStarted = false;

    videoStream.videoStreamID = 2;
    ASSERT_SUCCESS(mediaSource.StartVideoStream(videoStream));
    streamGuard.videoStreamId = 2;
    streamGuard.videoStarted  = true;

    audioStream.audioStreamID = 3;
    ASSERT_SUCCESS(mediaSource.StartAudioStream(audioStream));
    streamGuard.audioStreamId = 3;
    streamGuard.audioStarted  = true;

    const uint16_t switchedVideoIds[] = { 2 };
    const uint16_t switchedAudioIds[] = { 3 };
    {
        DeviceLayer::StackLock lock;
        providerPeer->UpdateStreams(Span<const uint16_t>(switchedVideoIds), Span<const uint16_t>(switchedAudioIds));
    }
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        state.rxVideo = 0;
        state.rxAudio = 0;
        EXPECT_TRUE(state.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return state.rxVideo >= 5 && state.rxAudio >= 5; }));
    }

    // Disabling video via UpdateStreams({}, {3}) must drop video while keeping audio flowing.
    {
        DeviceLayer::StackLock lock;
        providerPeer->UpdateStreams(Span<const uint16_t>(), Span<const uint16_t>(switchedAudioIds));
    }
    // Drain any in-flight video RTP packets before asserting zero new video packets arrive.
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        state.rxAudio = 0;
        ASSERT_TRUE(state.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return state.rxAudio >= 5; }));
        state.rxVideo = 0;
        state.rxAudio = 0;
        EXPECT_TRUE(state.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return state.rxAudio >= 5; }));
        EXPECT_EQ(state.rxVideo, 0U);
    }
}

} // namespace chip::app::Testing
