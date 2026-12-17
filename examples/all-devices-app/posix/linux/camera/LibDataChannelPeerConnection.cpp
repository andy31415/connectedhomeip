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
#include "LibDataChannelPeerConnection.h"

#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>
#include <platform/CHIPDeviceLayer.h>
#include <protocols/interaction_model/StatusCode.h>
#include <rtc/rtc.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <exception>
#include <limits>
#include <string_view>
#include <type_traits>
#include <variant>

namespace chip::app {

namespace {

// SystemLayer::ScheduleLambda requires trivially copyable callables; transfer heap payloads
// across via raw pointer and delete on scheduling failure or uninitialized SystemLayer.
// Holding state->scheduleMutex guarantees no background libdatachannel thread calls
// SystemLayer() after Close() returns.
template <typename CallbackStatePtr, typename Payload, typename Fn>
void ScheduleWithPayload(const CallbackStatePtr & state, std::unique_ptr<Payload> payload, Fn fn)
{
    static_assert(std::is_empty_v<Fn>, "ScheduleWithPayload callback must be stateless");
    std::lock_guard<std::mutex> lock(state->scheduleMutex);
    if (state->closed.load(std::memory_order_acquire) || !DeviceLayer::SystemLayer().IsInitialized())
    {
        return;
    }

    Payload * raw  = payload.release();
    CHIP_ERROR err = DeviceLayer::SystemLayer().ScheduleLambda([raw, fn]() {
        std::unique_ptr<Payload> owned(raw);
        fn(*owned);
    });
    if (err != CHIP_NO_ERROR)
    {
        delete raw;
        ChipLogError(AppServer, "LibDataChannelPeerConnection: ScheduleLambda failed: %" CHIP_ERROR_FORMAT, err.Format());
    }
}

constexpr int kDefaultH264PayloadType = 96;
constexpr int kDefaultOpusPayloadType = 111;
constexpr uint32_t kVideoSsrc         = 42;
constexpr uint32_t kAudioSsrc         = 43;
constexpr size_t kMaxFragmentSize     = 1188; // 1200-byte MTU - 12-byte RTP header
constexpr int kVideoBitRateKbps       = 2000;
constexpr int kAudioBitRateKbps       = 64;
constexpr const char * kMediaCname    = "matter-camera";

rtc::Description::Type ToRtcSdpType(WebRTC::SdpType type)
{
    switch (type)
    {
    case WebRTC::SdpType::kOffer:
        return rtc::Description::Type::Offer;
    case WebRTC::SdpType::kAnswer:
        return rtc::Description::Type::Answer;
    }
    return rtc::Description::Type::Offer;
}

std::optional<WebRTC::SdpType> FromRtcSdpType(rtc::Description::Type type)
{
    switch (type)
    {
    case rtc::Description::Type::Offer:
        return WebRTC::SdpType::kOffer;
    case rtc::Description::Type::Answer:
        return WebRTC::SdpType::kAnswer;
    default:
        return std::nullopt;
    }
}

bool EqualsIgnoreCase(std::string_view a, const char * b)
{
    const size_t len = std::strlen(b);
    if (a.size() != len)
    {
        return false;
    }
    for (size_t i = 0; i < len; ++i)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
        {
            return false;
        }
    }
    return true;
}

std::string_view TrimAscii(std::string_view sv)
{
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
    {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
    {
        sv.remove_suffix(1);
    }
    return sv;
}

/// Extracts `packetization-mode=<n>` from H.264 `a=fmtp` parameter strings, if present.
std::optional<int> ExtractH264PacketizationMode(const std::vector<std::string> & fmtps)
{
    for (const std::string & fmtp : fmtps)
    {
        std::string_view rest(fmtp);
        while (!rest.empty())
        {
            const size_t semi      = rest.find(';');
            std::string_view token = TrimAscii((semi == std::string_view::npos) ? rest : rest.substr(0, semi));
            rest                   = (semi == std::string_view::npos) ? std::string_view() : rest.substr(semi + 1);
            const size_t eq        = token.find('=');
            if (eq == std::string_view::npos)
            {
                continue;
            }
            const std::string_view key = TrimAscii(token.substr(0, eq));
            const std::string_view val = TrimAscii(token.substr(eq + 1));
            if (EqualsIgnoreCase(key, "packetization-mode"))
            {
                if (val.empty())
                {
                    return -1;
                }
                int mode = 0;
                for (char ch : val)
                {
                    if (ch < '0' || ch > '9')
                    {
                        return -1;
                    }
                    const int digit = ch - '0';
                    if (mode > (std::numeric_limits<int>::max() - digit) / 10)
                    {
                        return -1;
                    }
                    mode = mode * 10 + digit;
                }
                return mode;
            }
        }
    }
    return std::nullopt;
}

struct RemoteMediaInfo
{
    bool hasVideo = false;
    std::string videoMid;
    int videoPt = kDefaultH264PayloadType;

    bool hasAudio = false;
    std::string audioMid;
    int audioPt = kDefaultOpusPayloadType;
};

RemoteMediaInfo InspectRemoteOffer(const rtc::Description & desc)
{
    RemoteMediaInfo info;
    for (int i = 0; i < desc.mediaCount(); ++i)
    {
        auto entry = desc.media(i);
        if (!std::holds_alternative<const rtc::Description::Media *>(entry))
        {
            continue;
        }
        const rtc::Description::Media * media = std::get<const rtc::Description::Media *>(entry);
        if (media == nullptr || media->isRemoved())
        {
            continue;
        }
        const auto dir = media->direction();
        if (dir == rtc::Description::Direction::Inactive || dir == rtc::Description::Direction::SendOnly)
        {
            continue;
        }

        if (media->type() == "video" && !info.hasVideo)
        {
            // H264RtpPacketizer emits FU-A (RFC 6184 packetization-mode=1). Reject entries that
            // explicitly declare another mode, and prefer explicit packetization-mode=1 over omitted.
            std::optional<int> fallbackPt;
            for (int pt : media->payloadTypes())
            {
                if (pt < 0 || pt > 127 || !media->hasPayloadType(pt))
                {
                    continue;
                }
                const auto * map = media->rtpMap(pt);
                if (map == nullptr || !EqualsIgnoreCase(map->format, "H264"))
                {
                    continue;
                }
                const std::optional<int> mode = ExtractH264PacketizationMode(map->fmtps);
                if (mode.has_value() && *mode != 1)
                {
                    continue;
                }
                if (mode.has_value() && *mode == 1)
                {
                    info.hasVideo = true;
                    info.videoMid = media->mid();
                    info.videoPt  = pt;
                    break;
                }
                if (!fallbackPt.has_value())
                {
                    fallbackPt = pt;
                }
            }
            if (!info.hasVideo && fallbackPt.has_value())
            {
                info.hasVideo = true;
                info.videoMid = media->mid();
                info.videoPt  = *fallbackPt;
            }
        }
        else if (media->type() == "audio" && !info.hasAudio)
        {
            for (int pt : media->payloadTypes())
            {
                if (pt < 0 || pt > 127 || !media->hasPayloadType(pt))
                {
                    continue;
                }
                const auto * map = media->rtpMap(pt);
                if (map != nullptr && EqualsIgnoreCase(map->format, "opus"))
                {
                    info.hasAudio = true;
                    info.audioMid = media->mid();
                    info.audioPt  = pt;
                    break;
                }
            }
        }
    }
    return info;
}

template <typename CallbackStatePtr>
void ScheduleKeyframeRequest(const CallbackStatePtr & state)
{
    if (state->closed.load(std::memory_order_acquire))
    {
        return;
    }
    struct KeyframePayload
    {
        CallbackStatePtr state;
    };
    auto payload = std::make_unique<KeyframePayload>(KeyframePayload{ state });
    ScheduleWithPayload(state, std::move(payload), [](KeyframePayload & p) {
        if (p.state->closed.load(std::memory_order_acquire))
        {
            return;
        }
        const int32_t boundId = p.state->boundVideoStreamId.load(std::memory_order_acquire);
        const std::optional<uint16_t> videoId =
            (boundId >= 0) ? std::make_optional(static_cast<uint16_t>(boundId)) : std::nullopt;
        p.state->mediaSource.RequestKeyframe(videoId);
    });
}

} // namespace

LibDataChannelPeerConnection::LibDataChannelPeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config,
                                                           WebRTC::PeerConnection::Events & events,
                                                           MediaFrameSource & mediaSource) :
    mMediaSource(mediaSource),
    mSendVideo(!config.videoStreamIds.empty() || config.audioStreamIds.empty()),
    mSendAudio(!config.audioStreamIds.empty()),
    mBoundAudioStreamId(config.audioStreamIds.empty() ? kUnboundStreamId : static_cast<int32_t>(config.audioStreamIds[0]))
{
    const int32_t boundVideoId =
        config.videoStreamIds.empty() ? kUnboundStreamId : static_cast<int32_t>(config.videoStreamIds[0]);
    mState = std::make_shared<CallbackState>(events, mediaSource, config.sessionId, boundVideoId);

    rtc::Configuration rtcCfg;
    rtcCfg.disableAutoNegotiation = true;
    if (config.iceTransportPolicy.has_value() && *config.iceTransportPolicy == WebRTC::IceTransportPolicy::kRelay)
    {
        rtcCfg.iceTransportPolicy = rtc::TransportPolicy::Relay;
    }
    for (const auto & server : config.iceServers)
    {
        for (const auto & url : server.urls)
        {
            try
            {
                rtc::IceServer iceServer(std::string(url.data(), url.size()));
                iceServer.username.assign(server.username.data(), server.username.size());
                iceServer.password.assign(server.credential.data(), server.credential.size());
                rtcCfg.iceServers.push_back(std::move(iceServer));
            }
            catch (const std::exception & ex)
            {
                ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: ignoring invalid ICE server URL: %s",
                             config.sessionId, ex.what());
            }
        }
    }

    mPeer = std::make_shared<rtc::PeerConnection>(rtcCfg);
    // Reject any remote-offered media sections we did not match with a local H.264/Opus track.
    mPeer->onTrack([](std::shared_ptr<rtc::Track> track) {
        if (track != nullptr)
        {
            auto desc = track->description();
            desc.markRemoved();
            track->setDescription(std::move(desc));
            track->close();
        }
    });

    try
    {
        ConfigurePeerCallbacks();
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> lock(mState->scheduleMutex);
            mState->closed.store(true, std::memory_order_release);
        }
        mPeer->resetCallbacks();
        mPeer->close();
        throw;
    }

    mMediaSource.AddMediaSink(this);
    mSinkRegistered = true;
}

LibDataChannelPeerConnection::~LibDataChannelPeerConnection()
{
    Close();
}

void LibDataChannelPeerConnection::ConfigurePeerCallbacks()
{
    std::shared_ptr<CallbackState> state = mState;

    mPeer->onLocalDescription([state](rtc::Description desc) {
        if (state->closed.load(std::memory_order_acquire))
        {
            return;
        }
        struct LocalDescPayload
        {
            std::shared_ptr<CallbackState> state;
            WebRTC::SdpType type;
            std::string sdp;
            std::vector<std::pair<std::string, std::string>> embeddedCandidates;
        };
        const std::optional<WebRTC::SdpType> sdpType = FromRtcSdpType(desc.type());
        if (!sdpType.has_value())
        {
            return;
        }
        auto payload   = std::make_unique<LocalDescPayload>();
        payload->state = state;
        payload->type  = *sdpType;
        payload->sdp   = std::string(desc);
        for (const auto & cand : desc.candidates())
        {
            payload->embeddedCandidates.emplace_back(cand.candidate(), cand.mid());
        }
        ScheduleWithPayload(state, std::move(payload), [](LocalDescPayload & p) {
            if (p.state->closed.load(std::memory_order_acquire))
            {
                return;
            }
            p.state->events.OnLocalDescription(p.type, CharSpan(p.sdp.data(), p.sdp.size()));
            for (const auto & [candStr, midStr] : p.embeddedCandidates)
            {
                if (p.state->closed.load(std::memory_order_acquire))
                {
                    return;
                }
                WebRTC::IceCandidate ic;
                ic.candidate = CharSpan(candStr.data(), candStr.size());
                if (!midStr.empty())
                {
                    ic.sdpMid = CharSpan(midStr.data(), midStr.size());
                }
                p.state->events.OnLocalCandidate(ic);
            }
        });
    });

    mPeer->onLocalCandidate([state](rtc::Candidate cand) {
        if (state->closed.load(std::memory_order_acquire))
        {
            return;
        }
        struct LocalCandPayload
        {
            std::shared_ptr<CallbackState> state;
            std::string candidate;
            std::string mid;
        };
        auto payload = std::make_unique<LocalCandPayload>(LocalCandPayload{ state, cand.candidate(), cand.mid() });
        ScheduleWithPayload(state, std::move(payload), [](LocalCandPayload & p) {
            if (p.state->closed.load(std::memory_order_acquire))
            {
                return;
            }
            WebRTC::IceCandidate ic;
            ic.candidate = CharSpan(p.candidate.data(), p.candidate.size());
            if (!p.mid.empty())
            {
                ic.sdpMid = CharSpan(p.mid.data(), p.mid.size());
            }
            p.state->events.OnLocalCandidate(ic);
        });
    });

    mPeer->onStateChange([state](rtc::PeerConnection::State peerState) {
        if (state->closed.load(std::memory_order_acquire))
        {
            return;
        }
        if (peerState == rtc::PeerConnection::State::Connected || peerState == rtc::PeerConnection::State::Failed ||
            peerState == rtc::PeerConnection::State::Closed)
        {
            const bool isConnected = (peerState == rtc::PeerConnection::State::Connected);
            if (!isConnected && state->closedReported.exchange(true, std::memory_order_acq_rel))
            {
                return;
            }
            struct StatePayload
            {
                std::shared_ptr<CallbackState> state;
                bool connected;
            };
            auto payload = std::make_unique<StatePayload>(StatePayload{ state, isConnected });
            ScheduleWithPayload(state, std::move(payload), [](StatePayload & p) {
                if (p.state->closed.load(std::memory_order_acquire))
                {
                    return;
                }
                if (p.connected)
                {
                    p.state->events.OnConnected();
                }
                else
                {
                    p.state->events.OnClosed();
                }
            });
        }
    });
}

void LibDataChannelPeerConnection::AttachVideoTrack(const std::string & mid, int payloadType)
{
    const std::string videoMid = mid.empty() ? "video" : mid;
    rtc::Description::Video vMedia(videoMid, rtc::Description::Direction::SendOnly);
    vMedia.addH264Codec(payloadType);
    vMedia.setBitrate(kVideoBitRateKbps);
    vMedia.addSSRC(kVideoSsrc, kMediaCname, "stream1", "video-stream");

    auto track  = mPeer->addTrack(vMedia);
    auto rtpCfg = std::make_shared<rtc::RtpPacketizationConfig>(kVideoSsrc, kMediaCname, static_cast<uint8_t>(payloadType),
                                                                rtc::H264RtpPacketizer::ClockRate);

    std::shared_ptr<CallbackState> state = mState;
    auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, rtpCfg, kMaxFragmentSize);
    auto sr         = std::make_shared<rtc::RtcpSrReporter>(rtpCfg);
    auto nack       = std::make_shared<rtc::RtcpNackResponder>();
    auto pli        = std::make_shared<rtc::PliHandler>([state]() { ScheduleKeyframeRequest(state); });
    packetizer->addToChain(sr);
    packetizer->addToChain(nack);
    packetizer->addToChain(pli);
    track->setMediaHandler(packetizer);

    track->onOpen([state]() { ScheduleKeyframeRequest(state); });

    std::lock_guard<std::mutex> lock(mTrackMutex);
    mVideoTrack = std::move(track);
}

void LibDataChannelPeerConnection::AttachAudioTrack(const std::string & mid, int payloadType)
{
    const std::string audioMid = mid.empty() ? "audio" : mid;
    rtc::Description::Audio aMedia(audioMid, rtc::Description::Direction::SendOnly);
    aMedia.addOpusCodec(payloadType);
    aMedia.setBitrate(kAudioBitRateKbps);
    aMedia.addSSRC(kAudioSsrc, kMediaCname, "stream1", "audio-stream");

    auto track  = mPeer->addTrack(aMedia);
    auto rtpCfg = std::make_shared<rtc::RtpPacketizationConfig>(kAudioSsrc, kMediaCname, static_cast<uint8_t>(payloadType),
                                                                rtc::OpusRtpPacketizer::DefaultClockRate);

    auto packetizer = std::make_shared<rtc::OpusRtpPacketizer>(rtpCfg);
    auto sr         = std::make_shared<rtc::RtcpSrReporter>(rtpCfg);
    auto nack       = std::make_shared<rtc::RtcpNackResponder>();
    packetizer->addToChain(sr);
    packetizer->addToChain(nack);
    track->setMediaHandler(packetizer);

    std::lock_guard<std::mutex> lock(mTrackMutex);
    mAudioTrack = std::move(track);
}

void LibDataChannelPeerConnection::DetachTracks()
{
    std::shared_ptr<rtc::Track> videoTrack;
    std::shared_ptr<rtc::Track> audioTrack;
    {
        std::lock_guard<std::mutex> lock(mTrackMutex);
        videoTrack = std::move(mVideoTrack);
        audioTrack = std::move(mAudioTrack);
    }

    if (videoTrack != nullptr)
    {
        std::lock_guard<std::mutex> sendLock(mVideoSendMutex);
        videoTrack->setMediaHandler(nullptr);
        videoTrack->resetCallbacks();
        videoTrack->close();
    }
    if (audioTrack != nullptr)
    {
        std::lock_guard<std::mutex> sendLock(mAudioSendMutex);
        audioTrack->setMediaHandler(nullptr);
        audioTrack->resetCallbacks();
        audioTrack->close();
    }
}

CHIP_ERROR LibDataChannelPeerConnection::CreateOffer()
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire) && mPeer != nullptr, CHIP_ERROR_INCORRECT_STATE);
    const bool addingTracks = !mTracksAdded;
    try
    {
        if (addingTracks)
        {
            if (mSendVideo.load(std::memory_order_acquire))
            {
                AttachVideoTrack("video", kDefaultH264PayloadType);
            }
            if (mSendAudio.load(std::memory_order_acquire))
            {
                AttachAudioTrack("audio", kDefaultOpusPayloadType);
            }
        }
        mPeer->setLocalDescription(rtc::Description::Type::Offer);
        mTracksAdded = true;
        return CHIP_NO_ERROR;
    }
    catch (const std::exception & ex)
    {
        if (addingTracks)
        {
            DetachTracks();
        }
        ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: CreateOffer failed: %s", mState->sessionId, ex.what());
        return CHIP_ERROR_INTERNAL;
    }
}

CHIP_ERROR LibDataChannelPeerConnection::CreateAnswer()
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire) && mPeer != nullptr, CHIP_ERROR_INCORRECT_STATE);
    try
    {
        mPeer->setLocalDescription(rtc::Description::Type::Answer);
        return CHIP_NO_ERROR;
    }
    catch (const std::exception & ex)
    {
        ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: CreateAnswer failed: %s", mState->sessionId, ex.what());
        return CHIP_ERROR_INTERNAL;
    }
}

CHIP_ERROR LibDataChannelPeerConnection::SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp)
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire) && mPeer != nullptr, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(!sdp.empty(), CHIP_ERROR_INVALID_ARGUMENT);
    const bool addingTracks = (type == WebRTC::SdpType::kOffer && !mTracksAdded);
    try
    {
        rtc::Description remoteDesc(std::string(sdp.data(), sdp.size()), ToRtcSdpType(type));
        if (addingTracks)
        {
            const RemoteMediaInfo info = InspectRemoteOffer(remoteDesc);
            bool attachedAny           = false;
            if (info.hasVideo && mSendVideo.load(std::memory_order_acquire))
            {
                AttachVideoTrack(info.videoMid, info.videoPt);
                attachedAny = true;
            }
            if (info.hasAudio && mSendAudio.load(std::memory_order_acquire))
            {
                AttachAudioTrack(info.audioMid, info.audioPt);
                attachedAny = true;
            }
            if (!attachedAny)
            {
                ChipLogError(AppServer,
                             "LibDataChannelPeerConnection[s=%u]: Remote offer contains no supported H.264/Opus media sections",
                             mState->sessionId);
                return CHIP_ERROR_INVALID_ARGUMENT;
            }
        }
        mPeer->setRemoteDescription(std::move(remoteDesc));
        if (addingTracks)
        {
            mTracksAdded = true;
        }
        return CHIP_NO_ERROR;
    }
    catch (const std::exception & ex)
    {
        if (addingTracks)
        {
            DetachTracks();
        }
        ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: SetRemoteDescription failed: %s", mState->sessionId,
                     ex.what());
        return CHIP_ERROR_INVALID_ARGUMENT;
    }
}

CHIP_ERROR LibDataChannelPeerConnection::AddRemoteCandidate(const WebRTC::IceCandidate & candidate)
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire) && mPeer != nullptr, CHIP_ERROR_INCORRECT_STATE);
    if (candidate.candidate.empty())
    {
        return CHIP_NO_ERROR;
    }
    try
    {
        std::string candStr(candidate.candidate.data(), candidate.candidate.size());
        std::string resolvedMid;
        if (candidate.sdpMid.has_value() && !candidate.sdpMid->empty())
        {
            resolvedMid.assign(candidate.sdpMid->data(), candidate.sdpMid->size());
        }
        else if (candidate.sdpMLineIndex.has_value())
        {
            const auto remoteDesc = mPeer->remoteDescription();
            const int idx         = static_cast<int>(*candidate.sdpMLineIndex);
            if (remoteDesc.has_value() && idx >= 0 && idx < remoteDesc->mediaCount())
            {
                std::visit(
                    [&resolvedMid](const auto * entry) {
                        if (entry != nullptr)
                        {
                            resolvedMid = entry->mid();
                        }
                    },
                    remoteDesc->media(idx));
            }
        }

        if (!resolvedMid.empty())
        {
            mPeer->addRemoteCandidate(rtc::Candidate(candStr, resolvedMid));
        }
        else
        {
            mPeer->addRemoteCandidate(rtc::Candidate(candStr));
        }
        return CHIP_NO_ERROR;
    }
    catch (const std::exception & ex)
    {
        ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: AddRemoteCandidate failed: %s", mState->sessionId, ex.what());
        return CHIP_ERROR_INVALID_ARGUMENT;
    }
}

void LibDataChannelPeerConnection::Close()
{
    {
        std::lock_guard<std::mutex> lock(mState->scheduleMutex);
        if (mState->closed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
    }

    if (mSinkRegistered)
    {
        mMediaSource.RemoveMediaSink(this);
        mSinkRegistered = false;
    }

    DetachTracks();

    if (mPeer != nullptr)
    {
        try
        {
            mPeer->resetCallbacks();
            mPeer->close();
        }
        catch (const std::exception & ex)
        {
            ChipLogError(AppServer, "LibDataChannelPeerConnection[s=%u]: Close exception: %s", mState->sessionId, ex.what());
        }
        mPeer.reset();
    }
}

void LibDataChannelPeerConnection::UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds)
{
    if (mState->closed.load(std::memory_order_acquire))
    {
        return;
    }

    const bool sendVideo      = !videoStreamIds.empty() || audioStreamIds.empty();
    const bool sendAudio      = !audioStreamIds.empty();
    const int32_t newVideoId  = videoStreamIds.empty() ? kUnboundStreamId : static_cast<int32_t>(videoStreamIds[0]);
    const int32_t newAudioId  = audioStreamIds.empty() ? kUnboundStreamId : static_cast<int32_t>(audioStreamIds[0]);
    const int32_t prevVideoId = mState->boundVideoStreamId.exchange(newVideoId, std::memory_order_acq_rel);
    const bool prevSendVideo  = mSendVideo.exchange(sendVideo, std::memory_order_acq_rel);
    mBoundAudioStreamId.store(newAudioId, std::memory_order_release);
    mSendAudio.store(sendAudio, std::memory_order_release);

    if (sendVideo && (!prevSendVideo || newVideoId != prevVideoId))
    {
        const std::optional<uint16_t> reqId =
            (newVideoId >= 0) ? std::make_optional(static_cast<uint16_t>(newVideoId)) : std::nullopt;
        mMediaSource.RequestKeyframe(reqId);
    }
}

bool LibDataChannelPeerConnection::MatchesVideoStream(std::optional<uint16_t> streamId) const
{
    if (!mSendVideo.load(std::memory_order_acquire))
    {
        return false;
    }
    const int32_t boundId = mState->boundVideoStreamId.load(std::memory_order_acquire);
    return boundId < 0 || !streamId.has_value() || static_cast<int32_t>(*streamId) == boundId;
}

bool LibDataChannelPeerConnection::MatchesAudioStream(std::optional<uint16_t> streamId) const
{
    if (!mSendAudio.load(std::memory_order_acquire))
    {
        return false;
    }
    const int32_t boundId = mBoundAudioStreamId.load(std::memory_order_acquire);
    return boundId < 0 || !streamId.has_value() || static_cast<int32_t>(*streamId) == boundId;
}

void LibDataChannelPeerConnection::OnVideoFrame(const EncodedVideoFrame & frame)
{
    if (mState->closed.load(std::memory_order_acquire) || frame.data.empty() || !MatchesVideoStream(frame.streamId))
    {
        return;
    }

    std::shared_ptr<rtc::Track> track;
    {
        std::lock_guard<std::mutex> lock(mTrackMutex);
        track = mVideoTrack;
    }
    if (track == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> sendLock(mVideoSendMutex);
    if (mState->closed.load(std::memory_order_acquire) || !track->isOpen())
    {
        return;
    }

    try
    {
        rtc::binary packet(frame.data.size());
        std::memcpy(packet.data(), frame.data.data(), frame.data.size());
        track->sendFrame(std::move(packet), rtc::FrameInfo(std::chrono::duration<double, std::milli>(frame.ptsMs)));
    }
    catch (const std::exception & ex)
    {
        ChipLogDetail(AppServer, "LibDataChannelPeerConnection[s=%u]: drop video frame (%s)", mState->sessionId, ex.what());
    }
}

void LibDataChannelPeerConnection::OnAudioFrame(const EncodedAudioFrame & frame)
{
    if (mState->closed.load(std::memory_order_acquire) || frame.data.empty() || !MatchesAudioStream(frame.streamId))
    {
        return;
    }

    std::shared_ptr<rtc::Track> track;
    {
        std::lock_guard<std::mutex> lock(mTrackMutex);
        track = mAudioTrack;
    }
    if (track == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> sendLock(mAudioSendMutex);
    if (mState->closed.load(std::memory_order_acquire) || !track->isOpen())
    {
        return;
    }

    try
    {
        rtc::binary packet(frame.data.size());
        std::memcpy(packet.data(), frame.data.data(), frame.data.size());
        track->sendFrame(std::move(packet), rtc::FrameInfo(std::chrono::duration<double, std::milli>(frame.ptsMs)));
    }
    catch (const std::exception & ex)
    {
        ChipLogDetail(AppServer, "LibDataChannelPeerConnection[s=%u]: drop audio frame (%s)", mState->sessionId, ex.what());
    }
}

CHIP_ERROR LibDataChannelPeerConnectionFactory::Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                                                       std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection)
{
    if (config.sFrameConfig.has_value())
    {
        ChipLogError(AppServer, "LibDataChannelPeerConnectionFactory: SFrame media encryption is not supported");
        return CHIP_IM_GLOBAL_STATUS(DynamicConstraintError);
    }

    try
    {
        outPeerConnection = std::make_unique<LibDataChannelPeerConnection>(config, events, mMediaSource);
        return CHIP_NO_ERROR;
    }
    catch (const std::exception & ex)
    {
        ChipLogError(AppServer, "LibDataChannelPeerConnectionFactory: failed to create peer (s=%u): %s", config.sessionId,
                     ex.what());
        return CHIP_ERROR_INTERNAL;
    }
}

} // namespace chip::app
