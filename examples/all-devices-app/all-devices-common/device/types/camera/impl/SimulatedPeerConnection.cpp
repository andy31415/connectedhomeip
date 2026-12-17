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
#include <device/types/camera/impl/SimulatedPeerConnection.h>

#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <string_view>

namespace chip {
namespace app {

namespace {

constexpr std::string_view kPlaceholderFingerprint =
    "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF";

bool StartsWith(std::string_view text, std::string_view prefix)
{
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

void AppendMediaSection(std::string & out, const std::string & mediaType, const std::string & protocol,
                        const std::string & firstFormat, const std::string & mid, const std::string & iceUfrag,
                        std::string_view setupRole, bool accepted)
{
    if (!accepted)
    {
        out += "m=";
        out += mediaType;
        out += " 0 ";
        out += protocol.empty() ? "UDP/TLS/RTP/SAVPF" : protocol;
        out += ' ';
        out += firstFormat.empty() ? ((mediaType == "audio") ? "111" : "96") : firstFormat;
        out += "\r\nc=IN IP4 0.0.0.0\r\na=mid:";
        out += mid;
        out += "\r\na=inactive\r\n";
        return;
    }

    if (mediaType == "video")
    {
        out += "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n";
    }
    else
    {
        out += "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n";
    }
    out += "c=IN IP4 0.0.0.0\r\n";
    out += "a=rtcp:9 IN IP4 0.0.0.0\r\n";
    out += "a=ice-ufrag:";
    out += iceUfrag;
    out += "\r\na=ice-pwd:simulatedmattercamerapassword0001\r\n";
    out += "a=fingerprint:sha-256 ";
    out.append(kPlaceholderFingerprint.data(), kPlaceholderFingerprint.size());
    out += "\r\na=setup:";
    out.append(setupRole.data(), setupRole.size());
    out += "\r\na=mid:";
    out += mid;
    out += "\r\na=sendonly\r\na=rtcp-mux\r\n";

    if (mediaType == "video")
    {
        out += "a=rtpmap:96 H264/90000\r\n";
        out += "a=fmtp:96 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n";
    }
    else
    {
        out += "a=rtpmap:111 opus/48000/2\r\n";
    }
}

} // namespace

SimulatedPeerConnection::SimulatedPeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config,
                                                 WebRTC::PeerConnection::Events & events, TimerDelegate & timerDelegate) :
    mEvents(events),
    mTimerDelegate(timerDelegate), mSessionId(config.sessionId), mHasVideo(!config.videoStreamIds.empty()),
    mHasAudio(!config.audioStreamIds.empty())
{
    if (!mHasVideo && !mHasAudio)
    {
        mHasVideo = true;
    }
}

SimulatedPeerConnection::~SimulatedPeerConnection()
{
    Close();
}

void SimulatedPeerConnection::UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds)
{
    mHasVideo = !videoStreamIds.empty();
    mHasAudio = !audioStreamIds.empty();
    if (!mHasVideo && !mHasAudio)
    {
        mHasVideo = true;
    }
}

CHIP_ERROR SimulatedPeerConnection::ScheduleNextEvent()
{
    VerifyOrReturnError(!mClosed, CHIP_ERROR_INCORRECT_STATE);
    mTimerDelegate.CancelTimer(this);
    return mTimerDelegate.StartTimer(this, System::Clock::kZero);
}

CHIP_ERROR SimulatedPeerConnection::CreateOffer()
{
    VerifyOrReturnError(!mClosed, CHIP_ERROR_INCORRECT_STATE);
    const auto prevSdpType = mPendingSdpType;
    mPendingSdpType        = WebRTC::SdpType::kOffer;
    CHIP_ERROR err         = ScheduleNextEvent();
    if (err != CHIP_NO_ERROR)
    {
        mPendingSdpType = prevSdpType;
    }
    return err;
}

CHIP_ERROR SimulatedPeerConnection::CreateAnswer()
{
    VerifyOrReturnError(!mClosed, CHIP_ERROR_INCORRECT_STATE);
    const auto prevSdpType = mPendingSdpType;
    const bool prevConn    = mPendingConnected;
    mPendingSdpType        = WebRTC::SdpType::kAnswer;
    if (!mConnected)
    {
        mPendingConnected = true;
    }
    CHIP_ERROR err = ScheduleNextEvent();
    if (err != CHIP_NO_ERROR)
    {
        mPendingSdpType   = prevSdpType;
        mPendingConnected = prevConn;
    }
    return err;
}

CHIP_ERROR SimulatedPeerConnection::SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp)
{
    VerifyOrReturnError(!mClosed, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(!sdp.empty(), CHIP_ERROR_INVALID_ARGUMENT);

    if (type == WebRTC::SdpType::kOffer)
    {
        mRemoteSections.clear();
        const std::string_view full(sdp.data(), sdp.size());
        size_t pos = 0;
        while (pos < full.size())
        {
            size_t eol = full.find('\n', pos);
            if (eol == std::string_view::npos)
            {
                eol = full.size();
            }
            std::string_view line = full.substr(pos, eol - pos);
            pos                   = eol + 1;
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }

            if (StartsWith(line, "m="))
            {
                std::string_view rest = line.substr(2);
                auto nextToken        = [](std::string_view & sv) -> std::string_view {
                    while (!sv.empty() && sv.front() == ' ')
                    {
                        sv.remove_prefix(1);
                    }
                    const size_t sp       = sv.find(' ');
                    std::string_view tok  = (sp == std::string_view::npos) ? sv : sv.substr(0, sp);
                    sv                    = (sp == std::string_view::npos) ? std::string_view() : sv.substr(sp + 1);
                    return tok;
                };
                const std::string_view kind     = nextToken(rest);
                const std::string_view port     = nextToken(rest);
                const std::string_view proto    = nextToken(rest);
                const std::string_view firstFmt = nextToken(rest);
                RemoteMediaSection sec;
                sec.mediaType        = std::string(kind);
                sec.protocol         = std::string(proto);
                sec.firstFormat      = std::string(firstFmt);
                sec.mid              = std::to_string(mRemoteSections.size());
                sec.rejectedByRemote = (port == "0");
                mRemoteSections.push_back(std::move(sec));
            }
            else if (StartsWith(line, "a=mid:") && !mRemoteSections.empty())
            {
                std::string_view mid = line.substr(6);
                if (!mid.empty())
                {
                    mRemoteSections.back().mid = std::string(mid);
                }
            }
        }
        return CHIP_NO_ERROR;
    }

    if (type == WebRTC::SdpType::kAnswer)
    {
        if (!mConnected)
        {
            const bool prevConn = mPendingConnected;
            mPendingConnected   = true;
            CHIP_ERROR err      = ScheduleNextEvent();
            if (err != CHIP_NO_ERROR)
            {
                mPendingConnected = prevConn;
            }
            return err;
        }
        return CHIP_NO_ERROR;
    }

    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
}

CHIP_ERROR SimulatedPeerConnection::AddRemoteCandidate(const WebRTC::IceCandidate & candidate)
{
    VerifyOrReturnError(!mClosed, CHIP_ERROR_INCORRECT_STATE);
    ChipLogDetail(AppServer, "SimulatedPeerConnection[s=%u]: accepted remote ICE candidate (%u bytes)", mSessionId,
                  static_cast<unsigned int>(candidate.candidate.size()));
    return CHIP_NO_ERROR;
}

void SimulatedPeerConnection::Close()
{
    if (mClosed)
    {
        return;
    }
    mClosed           = true;
    mPendingSdpType   = std::nullopt;
    mPendingConnected = false;
    mTimerDelegate.CancelTimer(this);
}

std::string SimulatedPeerConnection::BuildSdp(WebRTC::SdpType type)
{
    const std::string_view setupRole = (type == WebRTC::SdpType::kAnswer) ? "active" : "actpass";
    // RFC 8843 requires bundled media sections to share one ice-ufrag.
    const std::string iceUfrag       = "sim" + std::to_string(mSessionId);
    const uint32_t version           = ++mSdpVersion;

    struct PlannedSection
    {
        std::string mediaType;
        std::string protocol;
        std::string firstFormat;
        std::string mid;
        bool accepted = false;
    };
    std::vector<PlannedSection> sections;

    if (type == WebRTC::SdpType::kAnswer && !mRemoteSections.empty())
    {
        bool videoAccepted = false;
        bool audioAccepted = false;
        for (const auto & remote : mRemoteSections)
        {
            bool accept = false;
            if (!remote.rejectedByRemote)
            {
                if (remote.mediaType == "video" && mHasVideo && !videoAccepted)
                {
                    accept        = true;
                    videoAccepted = true;
                }
                else if (remote.mediaType == "audio" && mHasAudio && !audioAccepted)
                {
                    accept        = true;
                    audioAccepted = true;
                }
            }
            sections.push_back({ remote.mediaType, remote.protocol, remote.firstFormat, remote.mid, accept });
        }
    }
    else
    {
        size_t idx = 0;
        if (mHasVideo)
        {
            sections.push_back({ "video", {}, {}, std::to_string(idx++), true });
        }
        if (mHasAudio)
        {
            sections.push_back({ "audio", {}, {}, std::to_string(idx++), true });
        }
    }

    std::string bundleMids;
    for (const auto & sec : sections)
    {
        if (!sec.accepted)
        {
            continue;
        }
        if (!bundleMids.empty())
        {
            bundleMids += ' ';
        }
        bundleMids += sec.mid;
    }

    std::string sdp;
    sdp.reserve(768);
    sdp += "v=0\r\n";
    sdp += "o=- " + std::to_string(100000U + mSessionId) + " " + std::to_string(version) + " IN IP4 127.0.0.1\r\n";
    sdp += "s=-\r\n";
    sdp += "t=0 0\r\n";
    if (!bundleMids.empty())
    {
        sdp += "a=group:BUNDLE ";
        sdp += bundleMids;
        sdp += "\r\n";
    }
    sdp += "a=msid-semantic: WMS matter-simulated-camera\r\n";

    for (const auto & sec : sections)
    {
        AppendMediaSection(sdp, sec.mediaType, sec.protocol, sec.firstFormat, sec.mid, iceUfrag, setupRole, sec.accepted);
    }

    return sdp;
}

void SimulatedPeerConnection::TimerFired()
{
    if (mClosed)
    {
        return;
    }

    // Snapshot and clear pending flags before invoking callbacks so re-entrant calls
    // (such as SetRemoteDescription(kAnswer) inside OnLocalDescription(kOffer)) remain
    // queued for the timer tick they schedule.
    const auto pendingSdp       = mPendingSdpType;
    const bool pendingConnected = mPendingConnected;
    mPendingSdpType             = std::nullopt;
    mPendingConnected           = false;

    if (pendingSdp.has_value())
    {
        const std::string sdp = BuildSdp(*pendingSdp);
        mEvents.OnLocalDescription(*pendingSdp, CharSpan(sdp.data(), sdp.size()));
    }

    if (!mClosed && pendingConnected && !mConnected)
    {
        mConnected = true;
        mEvents.OnConnected();
    }
}

CHIP_ERROR SimulatedPeerConnectionFactory::Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                                                  std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection)
{
    outPeerConnection = std::make_unique<SimulatedPeerConnection>(config, events, mTimerDelegate);
    return CHIP_NO_ERROR;
}

} // namespace app
} // namespace chip
