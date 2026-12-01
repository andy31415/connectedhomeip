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

#include <app/clusters/webrtc-transport-provider-server/DefaultWebRTCTransportProviderDelegate.h>

#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>
#include <system/SystemClock.h>

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace chip {
namespace app {
namespace Clusters {
namespace WebRTCTransportProvider {

namespace {

constexpr uint16_t kCipherSuiteAes128Gcm = 0x0001;
constexpr uint16_t kCipherSuiteAes256Gcm = 0x0002;
constexpr size_t kAes128KeyLength        = 16;
constexpr size_t kAes256KeyLength        = 32;

bool ValidateSdpFields(std::string_view sdp)
{
    if (sdp.empty())
    {
        ChipLogError(Camera, "WebRTC provider delegate: SDP is empty");
        return false;
    }

    static constexpr std::string_view kRequiredFields[] = {
        "v=", "o=", "s=", "c=", "t=", "m=", "a=ice-ufrag:", "a=ice-pwd:", "a=fingerprint:",
    };

    for (std::string_view field : kRequiredFields)
    {
        if (sdp.find(field) == std::string_view::npos)
        {
            ChipLogError(Camera, "WebRTC provider delegate: SDP missing required field %.*s", static_cast<int>(field.size()),
                         field.data());
            return false;
        }
    }

    return true;
}

std::optional<WebRTC::IceTransportPolicy> ParseIceTransportPolicy(const Optional<std::string> & policyOpt)
{
    if (!policyOpt.HasValue())
    {
        return std::nullopt;
    }

    std::string lower = policyOpt.Value();
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "relay")
    {
        return WebRTC::IceTransportPolicy::kRelay;
    }
    if (lower == "all")
    {
        return WebRTC::IceTransportPolicy::kAll;
    }
    return std::nullopt;
}

// Lightweight view builder over Decodable ICE server spans valid for the duration of PeerConnectionFactory::Create().
struct IceServerSpanView
{
    struct ServerRange
    {
        size_t urlOffset = 0;
        size_t urlCount  = 0;
        CharSpan username;
        CharSpan credential;
    };

    std::vector<CharSpan> flatUrls;
    std::vector<ServerRange> ranges;
    std::vector<WebRTC::IceServer> servers;

    CHIP_ERROR Init(const Optional<std::vector<ICEServerDecodableStruct>> & matterServers)
    {
        if (!matterServers.HasValue())
        {
            return CHIP_NO_ERROR;
        }

        ranges.reserve(matterServers.Value().size());
        for (const auto & src : matterServers.Value())
        {
            ServerRange range;
            range.urlOffset = flatUrls.size();
            auto urlsIter   = src.URLs.begin();
            while (urlsIter.Next())
            {
                flatUrls.push_back(urlsIter.GetValue());
            }
            ReturnErrorOnFailure(urlsIter.GetStatus());

            range.urlCount = flatUrls.size() - range.urlOffset;
            if (range.urlCount == 0)
            {
                continue;
            }
            if (src.username.HasValue())
            {
                range.username = src.username.Value();
            }
            if (src.credential.HasValue())
            {
                range.credential = src.credential.Value();
            }
            ranges.push_back(range);
        }

        servers.reserve(ranges.size());
        for (const auto & range : ranges)
        {
            servers.push_back(WebRTC::IceServer{
                .urls       = Span<const CharSpan>(flatUrls.data() + range.urlOffset, range.urlCount),
                .username   = range.username,
                .credential = range.credential,
            });
        }
        return CHIP_NO_ERROR;
    }
};

template <typename StreamStruct, typename IdGetter>
CHIP_ERROR ValidateStreamsExist(const std::vector<uint16_t> & requestedIds, const std::vector<StreamStruct> & allocatedStreams,
                                IdGetter getId)
{
    for (uint16_t streamId : requestedIds)
    {
        bool found = std::any_of(allocatedStreams.begin(), allocatedStreams.end(),
                                 [&](const StreamStruct & stream) { return getId(stream) == streamId; });
        if (!found)
        {
            return CHIP_ERROR_INVALID_ARGUMENT;
        }
    }
    return CHIP_NO_ERROR;
}

struct PeerEventScope
{
    uint32_t & depth;
    explicit PeerEventScope(uint32_t & d) : depth(d) { ++depth; }
    ~PeerEventScope() { --depth; }
};

} // namespace

DefaultWebRTCTransportProviderDelegate::DefaultWebRTCTransportProviderDelegate(Context context) :
    mContext(std::move(context)), mRetireTimer(*this)
{}

DefaultWebRTCTransportProviderDelegate::~DefaultWebRTCTransportProviderDelegate()
{
    Shutdown();
}

void DefaultWebRTCTransportProviderDelegate::Shutdown()
{
    std::vector<uint16_t> sessionIds;
    sessionIds.reserve(mSessions.size());
    for (const auto & session : mSessions)
    {
        sessionIds.push_back(session->sessionId);
    }

    for (uint16_t sessionId : sessionIds)
    {
        CleanupSession(sessionId);
    }

    if (mPeerEventDepth == 0)
    {
        mContext.timerDelegate.CancelTimer(&mRetireTimer);
        mRetireTimerScheduled = false;
        DrainRetiredSessions();
    }
}

DefaultWebRTCTransportProviderDelegate::Session *
DefaultWebRTCTransportProviderDelegate::InsertSession(std::unique_ptr<Session> session)
{
    Session * raw = session.get();
    mSessions.push_back(std::move(session));
    return raw;
}

DefaultWebRTCTransportProviderDelegate::Session * DefaultWebRTCTransportProviderDelegate::FindSession(uint16_t sessionId)
{
    for (const auto & session : mSessions)
    {
        if (session->sessionId == sessionId)
        {
            return session.get();
        }
    }
    return nullptr;
}

bool DefaultWebRTCTransportProviderDelegate::HasSession(uint16_t sessionId) const
{
    for (const auto & session : mSessions)
    {
        if (session->sessionId == sessionId)
        {
            return true;
        }
    }
    return false;
}

size_t DefaultWebRTCTransportProviderDelegate::ActiveSessionCount() const
{
    size_t count = 0;
    for (const auto & session : mSessions)
    {
        if (session->state != SessionState::kPendingEnd)
        {
            ++count;
        }
    }
    return count;
}

size_t DefaultWebRTCTransportProviderDelegate::PendingEndSessionCount() const
{
    size_t count = 0;
    for (const auto & session : mSessions)
    {
        if (session->state == SessionState::kPendingEnd)
        {
            ++count;
        }
    }
    return count;
}

void DefaultWebRTCTransportProviderDelegate::PopulateOutSession(const Session & session, WebRTCSessionStruct & outSession)
{
    outSession.id             = session.sessionId;
    outSession.peerNodeID     = session.peer.GetNodeId();
    outSession.peerEndpointID = session.originatingEndpointId;
    outSession.streamUsage    = session.streamUsage;
    outSession.SetFabricIndex(session.peer.GetFabricIndex());

    if (!session.videoStreams.empty())
    {
        outSession.videoStreamID.SetNonNull(session.videoStreams[0]);
        outSession.videoStreams.SetValue(DataModel::List<const uint16_t>(session.videoStreams.data(), session.videoStreams.size()));
    }
    else
    {
        outSession.videoStreamID.SetNull();
        outSession.videoStreams.ClearValue();
    }

    if (!session.audioStreams.empty())
    {
        outSession.audioStreamID.SetNonNull(session.audioStreams[0]);
        outSession.audioStreams.SetValue(DataModel::List<const uint16_t>(session.audioStreams.data(), session.audioStreams.size()));
    }
    else
    {
        outSession.audioStreamID.SetNull();
        outSession.audioStreams.ClearValue();
    }
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::HandleSolicitOffer(const OfferRequestArgs & args,
                                                                      WebRTCSessionStruct & outSession, bool & outDeferredOffer)
{
    outDeferredOffer = false;

    auto session                   = std::make_unique<Session>(*this, args.sessionId);
    session->peer                  = ScopedNodeId(args.peerNodeId, args.fabricIndex);
    session->originatingEndpointId = args.originatingEndpointId;
    session->streamUsage           = args.streamUsage;
    if (args.videoStreams.HasValue())
    {
        session->videoStreams = args.videoStreams.Value();
    }
    if (args.audioStreams.HasValue())
    {
        session->audioStreams = args.audioStreams.Value();
    }

    if (ActiveSessionCount() >= mContext.maxConcurrentSessions)
    {
        if (PendingEndSessionCount() >= kMaxPendingEndSessions)
        {
            ChipLogProgress(Camera, "WebRTC provider delegate: pending-end session queue full on SolicitOffer");
            return CHIP_IM_GLOBAL_STATUS(ResourceExhausted);
        }

        ChipLogProgress(Camera, "WebRTC provider delegate: max concurrent sessions (%u) reached on SolicitOffer",
                        mContext.maxConcurrentSessions);
        session->state            = SessionState::kPendingEnd;
        session->pendingEndReason = WebRTCEndReasonEnum::kOutOfResources;

        Session * rawSession = InsertSession(std::move(session));
        CHIP_ERROR timerErr  = mContext.timerDelegate.StartTimer(&rawSession->pendingEndTimer, System::Clock::kZero);
        if (timerErr != CHIP_NO_ERROR)
        {
            CleanupSession(args.sessionId);
            return timerErr;
        }
        PopulateOutSession(*rawSession, outSession);
        return CHIP_NO_ERROR;
    }

    if (mContext.deferredOffer)
    {
        DeferredOfferParams deferred;
        if (args.iceServers.HasValue())
        {
            deferred.iceServers.reserve(args.iceServers.Value().size());
            for (const auto & src : args.iceServers.Value())
            {
                DeferredOfferParams::OwnedIceServer owned;
                auto urlsIter = src.URLs.begin();
                while (urlsIter.Next())
                {
                    owned.urls.emplace_back(urlsIter.GetValue().data(), urlsIter.GetValue().size());
                }
                ReturnErrorOnFailure(urlsIter.GetStatus());
                if (owned.urls.empty())
                {
                    continue;
                }
                if (src.username.HasValue())
                {
                    owned.username.assign(src.username.Value().data(), src.username.Value().size());
                }
                if (src.credential.HasValue())
                {
                    owned.credential.assign(src.credential.Value().data(), src.credential.Value().size());
                }
                deferred.iceServers.push_back(std::move(owned));
            }
        }
        deferred.iceTransportPolicy = ParseIceTransportPolicy(args.iceTransportPolicy);
        if (args.sFrameConfig.HasValue())
        {
            deferred.sFrameCipherSuite = args.sFrameConfig.Value().cipherSuite;
            deferred.sFrameBaseKey.assign(args.sFrameConfig.Value().baseKey.begin(), args.sFrameConfig.Value().baseKey.end());
            deferred.sFrameKid.assign(args.sFrameConfig.Value().kid.begin(), args.sFrameConfig.Value().kid.end());
        }

        session->state               = SessionState::kDeferredOffer;
        session->deferredOfferParams = std::move(deferred);

        Session * rawSession = InsertSession(std::move(session));
        CHIP_ERROR timerErr  = mContext.timerDelegate.StartTimer(&rawSession->signalTimer, System::Clock::kZero);
        if (timerErr != CHIP_NO_ERROR)
        {
            CleanupSession(args.sessionId);
            return timerErr;
        }
        outDeferredOffer = true;
        if (mContext.connectionTimeoutSeconds > 0)
        {
            LogErrorOnFailure(mContext.timerDelegate.StartTimer(&rawSession->timeoutTimer,
                                                                System::Clock::Seconds32(mContext.connectionTimeoutSeconds)));
        }
        PopulateOutSession(*rawSession, outSession);
        return CHIP_NO_ERROR;
    }

    IceServerSpanView iceServers;
    ReturnErrorOnFailure(iceServers.Init(args.iceServers));

    std::optional<WebRTC::SFrameConfig> sFrameConfig;
    if (args.sFrameConfig.HasValue())
    {
        sFrameConfig = WebRTC::SFrameConfig{
            .cipherSuite = args.sFrameConfig.Value().cipherSuite,
            .baseKey     = args.sFrameConfig.Value().baseKey,
            .kid         = args.sFrameConfig.Value().kid,
        };
    }

    WebRTC::PeerConnectionFactory::SessionConfig config{
        .sessionId          = args.sessionId,
        .iceServers         = Span<const WebRTC::IceServer>(iceServers.servers.data(), iceServers.servers.size()),
        .iceTransportPolicy = ParseIceTransportPolicy(args.iceTransportPolicy),
        .sFrameConfig       = sFrameConfig,
        .videoStreamIds     = Span<const uint16_t>(session->videoStreams.data(), session->videoStreams.size()),
        .audioStreamIds     = Span<const uint16_t>(session->audioStreams.data(), session->audioStreams.size()),
    };

    ReturnErrorOnFailure(mContext.peerFactory.Create(config, session->events, session->peerConnection));
    VerifyOrReturnError(session->peerConnection != nullptr, CHIP_ERROR_INTERNAL);

    CHIP_ERROR err = AcquireStreams(session->audioStreams, session->videoStreams);
    if (err != CHIP_NO_ERROR)
    {
        session->peerConnection->Close();
        session->peerConnection.reset();
        return err;
    }
    session->streamsAcquired = true;

    Session * rawSession            = InsertSession(std::move(session));
    rawSession->state               = SessionState::kWaitingLocalOffer;
    rawSession->deferSignalDispatch = true;

    if (mContext.connectionTimeoutSeconds > 0)
    {
        LogErrorOnFailure(mContext.timerDelegate.StartTimer(&rawSession->timeoutTimer,
                                                            System::Clock::Seconds32(mContext.connectionTimeoutSeconds)));
    }

    err = rawSession->peerConnection->CreateOffer();
    if (err != CHIP_NO_ERROR)
    {
        CleanupSession(args.sessionId);
        return err;
    }

    Session * live = FindSession(args.sessionId);
    VerifyOrReturnError(live != nullptr, CHIP_ERROR_INCORRECT_STATE);

    live->deferSignalDispatch = false;
    if (live->pendingLocalDescription.has_value())
    {
        CHIP_ERROR timerErr = mContext.timerDelegate.StartTimer(&live->signalTimer, System::Clock::kZero);
        if (timerErr != CHIP_NO_ERROR)
        {
            CleanupSession(args.sessionId);
            return timerErr;
        }
    }

    PopulateOutSession(*live, outSession);
    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::HandleProvideOffer(const ProvideOfferRequestArgs & args,
                                                                      WebRTCSessionStruct & outSession)
{
    if (!ValidateSdpFields(std::string_view(args.sdp.data(), args.sdp.size())))
    {
        return CHIP_ERROR_INVALID_ARGUMENT;
    }

    Session * existing = FindSession(args.sessionId);
    if (existing != nullptr)
    {
        VerifyOrReturnError(existing->peerConnection != nullptr && existing->state != SessionState::kPendingEnd &&
                                existing->state != SessionState::kDeferredOffer,
                            CHIP_ERROR_INCORRECT_STATE);

        std::vector<uint16_t> newVideoStreams = existing->videoStreams;
        if (args.videoStreams.HasValue())
        {
            if (!args.videoStreams.Value().empty())
            {
                newVideoStreams = args.videoStreams.Value();
            }
            else if (existing->videoStreams.empty())
            {
                Optional<std::vector<uint16_t>> autoVideo(std::vector<uint16_t>{});
                Optional<std::vector<uint16_t>> noAudio;
                if (ValidateStreamUsage(existing->streamUsage, autoVideo, noAudio) == CHIP_NO_ERROR && autoVideo.HasValue())
                {
                    newVideoStreams = std::move(autoVideo.Value());
                }
            }
        }

        std::vector<uint16_t> newAudioStreams = existing->audioStreams;
        if (args.audioStreams.HasValue())
        {
            if (!args.audioStreams.Value().empty())
            {
                newAudioStreams = args.audioStreams.Value();
            }
            else if (existing->audioStreams.empty())
            {
                Optional<std::vector<uint16_t>> noVideo;
                Optional<std::vector<uint16_t>> autoAudio(std::vector<uint16_t>{});
                if (ValidateStreamUsage(existing->streamUsage, noVideo, autoAudio) == CHIP_NO_ERROR && autoAudio.HasValue())
                {
                    newAudioStreams = std::move(autoAudio.Value());
                }
            }
        }

        const bool streamsChanged = (newVideoStreams != existing->videoStreams || newAudioStreams != existing->audioStreams);

        if (streamsChanged)
        {
            ReturnErrorOnFailure(AcquireStreams(newAudioStreams, newVideoStreams));
        }

        const bool prevLocalDescriptionSent = existing->localDescriptionSent;
        existing->deferSignalDispatch       = true;
        existing->localDescriptionSent      = false;
        existing->pendingLocalDescription.reset();

        auto rollbackReOffer = [&]() {
            bool shouldFlushCandidates = false;
            if (Session * live = FindSession(args.sessionId))
            {
                live->deferSignalDispatch  = false;
                live->localDescriptionSent = prevLocalDescriptionSent;
                live->pendingLocalDescription.reset();
                shouldFlushCandidates = live->localDescriptionSent && !live->pendingLocalCandidates.empty();
            }
            if (streamsChanged)
            {
                ReleaseStreams(newAudioStreams, newVideoStreams);
            }
            if (shouldFlushCandidates)
            {
                FlushPendingCandidates(args.sessionId);
            }
        };

        CHIP_ERROR err =
            existing->peerConnection->SetRemoteDescription(WebRTC::SdpType::kOffer, CharSpan(args.sdp.data(), args.sdp.size()));
        if (err == CHIP_NO_ERROR)
        {
            Session * liveAfterRemote = FindSession(args.sessionId);
            if (liveAfterRemote == nullptr || liveAfterRemote->peerConnection == nullptr)
            {
                err = CHIP_ERROR_INCORRECT_STATE;
            }
            else
            {
                err = liveAfterRemote->peerConnection->CreateAnswer();
            }
        }

        if (err != CHIP_NO_ERROR)
        {
            rollbackReOffer();
            return err;
        }

        Session * live = FindSession(args.sessionId);
        if (live == nullptr)
        {
            if (streamsChanged)
            {
                ReleaseStreams(newAudioStreams, newVideoStreams);
            }
            return CHIP_ERROR_INCORRECT_STATE;
        }

        if (live->pendingLocalDescription.has_value())
        {
            mContext.timerDelegate.CancelTimer(&live->signalTimer);
            CHIP_ERROR timerErr = mContext.timerDelegate.StartTimer(&live->signalTimer, System::Clock::kZero);
            if (timerErr != CHIP_NO_ERROR)
            {
                rollbackReOffer();
                return timerErr;
            }
        }

        if (streamsChanged)
        {
            if (live->streamsAcquired)
            {
                ReleaseStreams(live->audioStreams, live->videoStreams);
            }
            live->videoStreams    = std::move(newVideoStreams);
            live->audioStreams    = std::move(newAudioStreams);
            live->streamsAcquired = true;
        }

        live->state                = SessionState::kWaitingLocalAnswer;
        live->localDescriptionSent = false;
        live->hasRemoteDescription = true;
        live->receivedRemoteAnswer = false;
        live->deferSignalDispatch  = false;

        LogErrorOnFailure(FlushPendingRemoteCandidates(args.sessionId));

        live = FindSession(args.sessionId);
        VerifyOrReturnError(live != nullptr, CHIP_ERROR_INCORRECT_STATE);

        // Preserve existing originatingEndpointId and streamUsage on re-offer.
        PopulateOutSession(*live, outSession);
        return CHIP_NO_ERROR;
    }

    if (ActiveSessionCount() >= mContext.maxConcurrentSessions)
    {
        ChipLogProgress(Camera, "WebRTC provider delegate: max concurrent sessions (%u) reached on ProvideOffer",
                        mContext.maxConcurrentSessions);
        return CHIP_IM_GLOBAL_STATUS(ResourceExhausted);
    }

    IceServerSpanView iceServers;
    ReturnErrorOnFailure(iceServers.Init(args.iceServers));

    std::optional<WebRTC::SFrameConfig> sFrameConfig;
    if (args.sFrameConfig.HasValue())
    {
        sFrameConfig = WebRTC::SFrameConfig{
            .cipherSuite = args.sFrameConfig.Value().cipherSuite,
            .baseKey     = args.sFrameConfig.Value().baseKey,
            .kid         = args.sFrameConfig.Value().kid,
        };
    }

    auto session                   = std::make_unique<Session>(*this, args.sessionId);
    session->peer                  = ScopedNodeId(args.peerNodeId, args.fabricIndex);
    session->originatingEndpointId = args.originatingEndpointId;
    session->streamUsage           = args.streamUsage;
    if (args.videoStreams.HasValue())
    {
        session->videoStreams = args.videoStreams.Value();
    }
    if (args.audioStreams.HasValue())
    {
        session->audioStreams = args.audioStreams.Value();
    }

    WebRTC::PeerConnectionFactory::SessionConfig config{
        .sessionId          = args.sessionId,
        .iceServers         = Span<const WebRTC::IceServer>(iceServers.servers.data(), iceServers.servers.size()),
        .iceTransportPolicy = ParseIceTransportPolicy(args.iceTransportPolicy),
        .sFrameConfig       = sFrameConfig,
        .videoStreamIds     = Span<const uint16_t>(session->videoStreams.data(), session->videoStreams.size()),
        .audioStreamIds     = Span<const uint16_t>(session->audioStreams.data(), session->audioStreams.size()),
    };

    ReturnErrorOnFailure(mContext.peerFactory.Create(config, session->events, session->peerConnection));
    VerifyOrReturnError(session->peerConnection != nullptr, CHIP_ERROR_INTERNAL);

    CHIP_ERROR err = AcquireStreams(session->audioStreams, session->videoStreams);
    if (err != CHIP_NO_ERROR)
    {
        session->peerConnection->Close();
        session->peerConnection.reset();
        return err;
    }
    session->streamsAcquired = true;

    Session * rawSession            = InsertSession(std::move(session));
    rawSession->state               = SessionState::kWaitingLocalAnswer;
    rawSession->deferSignalDispatch = true;

    if (mContext.connectionTimeoutSeconds > 0)
    {
        LogErrorOnFailure(mContext.timerDelegate.StartTimer(&rawSession->timeoutTimer,
                                                            System::Clock::Seconds32(mContext.connectionTimeoutSeconds)));
    }

    err = rawSession->peerConnection->SetRemoteDescription(WebRTC::SdpType::kOffer, CharSpan(args.sdp.data(), args.sdp.size()));
    if (err == CHIP_NO_ERROR)
    {
        if (Session * live = FindSession(args.sessionId))
        {
            live->hasRemoteDescription = true;
            LogErrorOnFailure(FlushPendingRemoteCandidates(args.sessionId));
        }
        if (Session * live = FindSession(args.sessionId))
        {
            err = live->peerConnection->CreateAnswer();
        }
    }
    if (err != CHIP_NO_ERROR)
    {
        CleanupSession(args.sessionId);
        return err;
    }

    Session * live = FindSession(args.sessionId);
    VerifyOrReturnError(live != nullptr, CHIP_ERROR_INCORRECT_STATE);

    live->deferSignalDispatch = false;
    if (live->pendingLocalDescription.has_value())
    {
        CHIP_ERROR timerErr = mContext.timerDelegate.StartTimer(&live->signalTimer, System::Clock::kZero);
        if (timerErr != CHIP_NO_ERROR)
        {
            CleanupSession(args.sessionId);
            return timerErr;
        }
    }

    PopulateOutSession(*live, outSession);
    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::HandleProvideAnswer(uint16_t sessionId, const std::string & sdpAnswer)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturnError(session != nullptr, CHIP_ERROR_INVALID_ARGUMENT);
    VerifyOrReturnError(session->peerConnection != nullptr, CHIP_ERROR_INCORRECT_STATE);

    if (!ValidateSdpFields(std::string_view(sdpAnswer.data(), sdpAnswer.size())))
    {
        return CHIP_ERROR_INVALID_ARGUMENT;
    }

    if (session->state == SessionState::kActive && session->receivedRemoteAnswer)
    {
        ChipLogProgress(Camera, "WebRTC provider delegate: ignoring duplicate answer for session %u", sessionId);
        return CHIP_NO_ERROR;
    }

    VerifyOrReturnError(session->state == SessionState::kWaitingRemoteAnswer, CHIP_ERROR_INCORRECT_STATE);

    ReturnErrorOnFailure(
        session->peerConnection->SetRemoteDescription(WebRTC::SdpType::kAnswer, CharSpan(sdpAnswer.data(), sdpAnswer.size())));

    Session * live = FindSession(sessionId);
    VerifyOrReturnError(live != nullptr, CHIP_ERROR_INCORRECT_STATE);
    live->hasRemoteDescription = true;
    live->receivedRemoteAnswer = true;
    live->state                = SessionState::kActive;
    LogErrorOnFailure(FlushPendingRemoteCandidates(sessionId));

    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::HandleProvideICECandidates(uint16_t sessionId,
                                                                              const std::vector<ICECandidateStruct> & candidates)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturnError(session != nullptr, CHIP_ERROR_INVALID_ARGUMENT);
    VerifyOrReturnError(session->state != SessionState::kPendingEnd, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(!candidates.empty(), CHIP_ERROR_INVALID_ARGUMENT);

    if (!session->hasRemoteDescription || session->peerConnection == nullptr)
    {
        VerifyOrReturnError(candidates.size() <= kMaxBufferedRemoteCandidates - session->pendingRemoteCandidates.size(),
                            CHIP_ERROR_NO_MEMORY);
        for (const auto & c : candidates)
        {
            BufferedCandidate & buffered = session->pendingRemoteCandidates.emplace_back();
            buffered.candidate.assign(c.candidate.data(), c.candidate.size());
            if (!c.SDPMid.IsNull() && !c.SDPMid.Value().empty())
            {
                buffered.sdpMid.emplace(c.SDPMid.Value().data(), c.SDPMid.Value().size());
            }
            if (!c.SDPMLineIndex.IsNull())
            {
                buffered.sdpMLineIndex = c.SDPMLineIndex.Value();
            }
        }
        return CHIP_NO_ERROR;
    }

    for (const auto & c : candidates)
    {
        Session * live = FindSession(sessionId);
        VerifyOrReturnError(live != nullptr && live->peerConnection != nullptr, CHIP_ERROR_INCORRECT_STATE);
        WebRTC::IceCandidate ice{
            .candidate     = c.candidate,
            .sdpMid        = c.SDPMid.IsNull() ? std::nullopt : std::make_optional(c.SDPMid.Value()),
            .sdpMLineIndex = c.SDPMLineIndex.IsNull() ? std::nullopt : std::make_optional(c.SDPMLineIndex.Value()),
        };
        ReturnErrorOnFailure(live->peerConnection->AddRemoteCandidate(ice));
    }

    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::HandleEndSession(uint16_t sessionId, WebRTCEndReasonEnum reasonCode)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturnError(session != nullptr, CHIP_ERROR_INVALID_ARGUMENT);

    CleanupSession(sessionId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateStreamUsage(StreamUsageEnum streamUsage,
                                                                       Optional<std::vector<uint16_t>> & videoStreams,
                                                                       Optional<std::vector<uint16_t>> & audioStreams)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    const auto & supportedUsages = mContext.avsmCluster->GetSupportedStreamUsages();
    if (std::find(supportedUsages.begin(), supportedUsages.end(), streamUsage) == supportedUsages.end())
    {
        ChipLogError(Camera, "WebRTC provider delegate: stream usage %u not supported", to_underlying(streamUsage));
        return CHIP_ERROR_NOT_FOUND;
    }

    if (videoStreams.HasValue() && videoStreams.Value().empty())
    {
        const auto & allocated = mContext.avsmCluster->GetAllocatedVideoStreams();
        std::optional<uint16_t> fallbackId;
        bool exactMatch = false;
        for (const auto & stream : allocated)
        {
            if (stream.streamUsage == streamUsage)
            {
                videoStreams.Value().push_back(stream.videoStreamID);
                exactMatch = true;
                break;
            }
            if (!fallbackId.has_value())
            {
                fallbackId = stream.videoStreamID;
            }
        }
        if (!exactMatch && fallbackId.has_value())
        {
            videoStreams.Value().push_back(*fallbackId);
        }
    }

    if (audioStreams.HasValue() && audioStreams.Value().empty())
    {
        const auto & allocated = mContext.avsmCluster->GetAllocatedAudioStreams();
        std::optional<uint16_t> fallbackId;
        bool exactMatch = false;
        for (const auto & stream : allocated)
        {
            if (stream.streamUsage == streamUsage)
            {
                audioStreams.Value().push_back(stream.audioStreamID);
                exactMatch = true;
                break;
            }
            if (!fallbackId.has_value())
            {
                fallbackId = stream.audioStreamID;
            }
        }
        if (!exactMatch && fallbackId.has_value())
        {
            audioStreams.Value().push_back(*fallbackId);
        }
    }

    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateVideoStreamID(uint16_t videoStreamId)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    const auto & allocated = mContext.avsmCluster->GetAllocatedVideoStreams();
    bool found             = std::any_of(allocated.begin(), allocated.end(),
                                         [videoStreamId](const auto & stream) { return stream.videoStreamID == videoStreamId; });
    return found ? CHIP_NO_ERROR : CHIP_ERROR_INVALID_ARGUMENT;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateAudioStreamID(uint16_t audioStreamId)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    const auto & allocated = mContext.avsmCluster->GetAllocatedAudioStreams();
    bool found             = std::any_of(allocated.begin(), allocated.end(),
                                         [audioStreamId](const auto & stream) { return stream.audioStreamID == audioStreamId; });
    return found ? CHIP_NO_ERROR : CHIP_ERROR_INVALID_ARGUMENT;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateVideoStreams(const std::vector<uint16_t> & videoStreams)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    return ValidateStreamsExist(videoStreams, mContext.avsmCluster->GetAllocatedVideoStreams(),
                                [](const auto & stream) { return stream.videoStreamID; });
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateAudioStreams(const std::vector<uint16_t> & audioStreams)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    return ValidateStreamsExist(audioStreams, mContext.avsmCluster->GetAllocatedAudioStreams(),
                                [](const auto & stream) { return stream.audioStreamID; });
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::IsStreamUsageSupported(StreamUsageEnum streamUsage)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    const auto & priorities = mContext.avsmCluster->GetStreamUsagePriorities();
    bool found              = std::find(priorities.begin(), priorities.end(), streamUsage) != priorities.end();
    return found ? CHIP_NO_ERROR : CHIP_ERROR_NOT_FOUND;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::IsHardPrivacyModeActive(bool & isActive)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = mContext.avsmCluster->GetHardPrivacyModeOn();
    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::IsSoftRecordingPrivacyModeActive(bool & isActive)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = mContext.avsmCluster->GetSoftRecordingPrivacyModeEnabled();
    return CHIP_NO_ERROR;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::IsSoftLivestreamPrivacyModeActive(bool & isActive)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);
    isActive = mContext.avsmCluster->GetSoftLivestreamPrivacyModeEnabled();
    return CHIP_NO_ERROR;
}

bool DefaultWebRTCTransportProviderDelegate::HasAllocatedVideoStreams()
{
    return mContext.avsmCluster != nullptr && !mContext.avsmCluster->GetAllocatedVideoStreams().empty();
}

bool DefaultWebRTCTransportProviderDelegate::HasAllocatedAudioStreams()
{
    return mContext.avsmCluster != nullptr && !mContext.avsmCluster->GetAllocatedAudioStreams().empty();
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::ValidateSFrameConfig(uint16_t cipherSuite, size_t baseKeyLength)
{
    size_t expectedLength = 0;
    switch (cipherSuite)
    {
    case kCipherSuiteAes128Gcm:
        expectedLength = kAes128KeyLength;
        break;
    case kCipherSuiteAes256Gcm:
        expectedLength = kAes256KeyLength;
        break;
    default:
        return CHIP_ERROR_INVALID_ARGUMENT;
    }

    return (baseKeyLength == expectedLength) ? CHIP_NO_ERROR : CHIP_ERROR_INVALID_ARGUMENT;
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::IsUTCTimeNull(bool & isNull)
{
    if (mContext.isUtcTimeNull)
    {
        isNull = mContext.isUtcTimeNull();
        return CHIP_NO_ERROR;
    }

    System::Clock::Microseconds64 utcTime;
    isNull = (System::SystemClock().GetClock_RealTime(utcTime) != CHIP_NO_ERROR);
    return CHIP_NO_ERROR;
}

void DefaultWebRTCTransportProviderDelegate::OnSoftLivestreamPrivacyModeChanged(bool enabled)
{
    if (!enabled)
    {
        return;
    }
    EndSessionsMatching(
        [](const Session & s) { return s.state != SessionState::kPendingEnd && s.streamUsage == StreamUsageEnum::kLiveView; },
        WebRTCEndReasonEnum::kPrivacyMode);
}

void DefaultWebRTCTransportProviderDelegate::OnSoftRecordingPrivacyModeChanged(bool enabled)
{
    if (!enabled)
    {
        return;
    }
    EndSessionsMatching(
        [](const Session & s) {
            return s.state != SessionState::kPendingEnd &&
                (s.streamUsage == StreamUsageEnum::kRecording || s.streamUsage == StreamUsageEnum::kAnalysis);
        },
        WebRTCEndReasonEnum::kPrivacyMode);
}

void DefaultWebRTCTransportProviderDelegate::OnHardPrivacyModeChanged(bool enabled)
{
    if (!enabled)
    {
        return;
    }
    EndSessionsMatching([](const Session & s) { return s.state != SessionState::kPendingEnd; }, WebRTCEndReasonEnum::kPrivacyMode);
}

void DefaultWebRTCTransportProviderDelegate::OnCommandResult(uint16_t sessionId, CHIP_ERROR err,
                                                             Protocols::InteractionModel::Status status)
{
    if (err != CHIP_NO_ERROR || status != Protocols::InteractionModel::Status::Success)
    {
        ChipLogError(Camera,
                     "WebRTC provider delegate: outbound command for session %u failed: err=%" CHIP_ERROR_FORMAT " status=0x%02x",
                     sessionId, err.Format(), to_underlying(status));
        if (status == Protocols::InteractionModel::Status::NotFound)
        {
            CleanupSession(sessionId);
        }
    }
}

void DefaultWebRTCTransportProviderDelegate::OnPeerLocalDescription(uint16_t sessionId, WebRTC::SdpType type, CharSpan sdp)
{
    PeerEventScope eventScope(mPeerEventDepth);
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    if (session->deferSignalDispatch)
    {
        session->pendingLocalDescription = PendingLocalDescription{
            .type = type,
            .sdp  = std::string(sdp.data(), sdp.size()),
        };
        return;
    }

    SendLocalDescription(sessionId, type, sdp);
}

void DefaultWebRTCTransportProviderDelegate::SendLocalDescription(uint16_t sessionId, WebRTC::SdpType type, CharSpan sdp)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    if (session->state == SessionState::kWaitingLocalOffer && type == WebRTC::SdpType::kOffer)
    {
        session->state                = SessionState::kWaitingRemoteAnswer;
        session->localDescriptionSent = true;
        CHIP_ERROR err = mContext.requestorClient.SendOffer(session->peer, session->originatingEndpointId, sessionId, sdp, this);
        if (err != CHIP_NO_ERROR)
        {
            ChipLogError(Camera, "WebRTC provider delegate: SendOffer(%u) failed: %" CHIP_ERROR_FORMAT, sessionId, err.Format());
            CleanupSession(sessionId);
            return;
        }
        if (FindSession(sessionId) != nullptr)
        {
            FlushPendingCandidates(sessionId);
        }
    }
    else if (session->state == SessionState::kWaitingLocalAnswer && type == WebRTC::SdpType::kAnswer)
    {
        session->state                = SessionState::kActive;
        session->localDescriptionSent = true;
        CHIP_ERROR err = mContext.requestorClient.SendAnswer(session->peer, session->originatingEndpointId, sessionId, sdp, this);
        if (err != CHIP_NO_ERROR)
        {
            ChipLogError(Camera, "WebRTC provider delegate: SendAnswer(%u) failed: %" CHIP_ERROR_FORMAT, sessionId, err.Format());
            CleanupSession(sessionId);
            return;
        }
        if (FindSession(sessionId) != nullptr)
        {
            FlushPendingCandidates(sessionId);
        }
    }
}

void DefaultWebRTCTransportProviderDelegate::StartDeferredOffer(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    const ScopedNodeId peer                   = session->peer;
    const EndpointId endpoint                 = session->originatingEndpointId;
    std::optional<DeferredOfferParams> params = std::move(session->deferredOfferParams);
    session->deferredOfferParams.reset();

    std::vector<CharSpan> flatUrls;
    std::vector<std::pair<size_t, size_t>> urlRanges;
    std::vector<WebRTC::IceServer> iceServers;
    std::optional<WebRTC::IceTransportPolicy> policy;
    std::optional<WebRTC::SFrameConfig> sFrameConfig;

    if (params.has_value())
    {
        policy = params->iceTransportPolicy;
        for (const auto & s : params->iceServers)
        {
            const size_t offset = flatUrls.size();
            for (const auto & u : s.urls)
            {
                flatUrls.emplace_back(u.data(), u.size());
            }
            urlRanges.emplace_back(offset, flatUrls.size() - offset);
        }
        iceServers.reserve(params->iceServers.size());
        for (size_t i = 0; i < params->iceServers.size(); ++i)
        {
            const auto & s = params->iceServers[i];
            iceServers.push_back(WebRTC::IceServer{
                .urls       = Span<const CharSpan>(flatUrls.data() + urlRanges[i].first, urlRanges[i].second),
                .username   = CharSpan(s.username.data(), s.username.size()),
                .credential = CharSpan(s.credential.data(), s.credential.size()),
            });
        }
        if (params->sFrameCipherSuite.has_value())
        {
            sFrameConfig = WebRTC::SFrameConfig{
                .cipherSuite = *params->sFrameCipherSuite,
                .baseKey     = ByteSpan(params->sFrameBaseKey.data(), params->sFrameBaseKey.size()),
                .kid         = ByteSpan(params->sFrameKid.data(), params->sFrameKid.size()),
            };
        }
    }

    WebRTC::PeerConnectionFactory::SessionConfig config{
        .sessionId          = sessionId,
        .iceServers         = Span<const WebRTC::IceServer>(iceServers.data(), iceServers.size()),
        .iceTransportPolicy = policy,
        .sFrameConfig       = sFrameConfig,
        .videoStreamIds     = Span<const uint16_t>(session->videoStreams.data(), session->videoStreams.size()),
        .audioStreamIds     = Span<const uint16_t>(session->audioStreams.data(), session->audioStreams.size()),
    };

    CHIP_ERROR err = mContext.peerFactory.Create(config, session->events, session->peerConnection);
    session        = FindSession(sessionId);
    if (session == nullptr)
    {
        return;
    }
    if (err == CHIP_NO_ERROR && session->peerConnection == nullptr)
    {
        err = CHIP_ERROR_INTERNAL;
    }
    if (err == CHIP_NO_ERROR)
    {
        err = AcquireStreams(session->audioStreams, session->videoStreams);
    }
    if (err == CHIP_NO_ERROR)
    {
        session->streamsAcquired     = true;
        session->state               = SessionState::kWaitingLocalOffer;
        session->deferSignalDispatch = true;
        err                          = session->peerConnection->CreateOffer();
    }
    if (err != CHIP_NO_ERROR)
    {
        ChipLogError(Camera, "WebRTC provider delegate: deferred offer setup failed for session %u: %" CHIP_ERROR_FORMAT, sessionId,
                     err.Format());
        CleanupSession(sessionId);
        LogErrorOnFailure(
            mContext.requestorClient.SendEnd(peer, endpoint, sessionId, WebRTCEndReasonEnum::kOutOfResources, nullptr));
        return;
    }

    Session * live = FindSession(sessionId);
    if (live == nullptr)
    {
        LogErrorOnFailure(
            mContext.requestorClient.SendEnd(peer, endpoint, sessionId, WebRTCEndReasonEnum::kOutOfResources, nullptr));
        return;
    }

    live->deferSignalDispatch = false;
    if (live->pendingLocalDescription.has_value())
    {
        PendingLocalDescription pending = std::move(*live->pendingLocalDescription);
        live->pendingLocalDescription.reset();
        SendLocalDescription(sessionId, pending.type, CharSpan(pending.sdp.data(), pending.sdp.size()));
    }
}

void DefaultWebRTCTransportProviderDelegate::OnSignalTimerFired(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    if (session->state == SessionState::kDeferredOffer)
    {
        StartDeferredOffer(sessionId);
        return;
    }

    if (session->pendingLocalDescription.has_value())
    {
        PendingLocalDescription pending = std::move(*session->pendingLocalDescription);
        session->pendingLocalDescription.reset();
        SendLocalDescription(sessionId, pending.type, CharSpan(pending.sdp.data(), pending.sdp.size()));
    }
}

void DefaultWebRTCTransportProviderDelegate::OnRetireTimerFired()
{
    mRetireTimerScheduled = false;
    DrainRetiredSessions();
}

void DefaultWebRTCTransportProviderDelegate::DrainRetiredSessions()
{
    if (mPeerEventDepth > 0 || mRetiredSessions.empty())
    {
        return;
    }

    std::vector<std::unique_ptr<Session>> toDestroy;
    toDestroy.swap(mRetiredSessions);
    for (auto & session : toDestroy)
    {
        if (session->peerConnection != nullptr)
        {
            session->peerConnection->Close();
            session->peerConnection.reset();
        }
    }
}

void DefaultWebRTCTransportProviderDelegate::OnPeerLocalCandidate(uint16_t sessionId, const WebRTC::IceCandidate & candidate)
{
    PeerEventScope eventScope(mPeerEventDepth);
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    if (!session->localDescriptionSent)
    {
        if (session->pendingLocalCandidates.size() >= kMaxBufferedLocalCandidates)
        {
            ChipLogError(Camera, "WebRTC provider delegate: local candidate buffer full for session %u, dropping candidate",
                         sessionId);
            return;
        }
        BufferedCandidate & buffered = session->pendingLocalCandidates.emplace_back();
        buffered.candidate.assign(candidate.candidate.data(), candidate.candidate.size());
        if (candidate.sdpMid.has_value() && !candidate.sdpMid->empty())
        {
            buffered.sdpMid.emplace(candidate.sdpMid->data(), candidate.sdpMid->size());
        }
        buffered.sdpMLineIndex = candidate.sdpMLineIndex;
        return;
    }

    SendSingleCandidate(*session, candidate);
}

void DefaultWebRTCTransportProviderDelegate::OnPeerConnected(uint16_t sessionId)
{
    PeerEventScope eventScope(mPeerEventDepth);
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    mContext.timerDelegate.CancelTimer(&session->timeoutTimer);
}

void DefaultWebRTCTransportProviderDelegate::OnPeerClosed(uint16_t sessionId)
{
    PeerEventScope eventScope(mPeerEventDepth);
    VerifyOrReturn(FindSession(sessionId) != nullptr);
    CleanupSession(sessionId);
}

void DefaultWebRTCTransportProviderDelegate::OnSessionTimeout(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    ChipLogError(Camera, "WebRTC provider delegate: connection timeout for session %u", sessionId);
    const ScopedNodeId peer   = session->peer;
    const EndpointId endpoint = session->originatingEndpointId;
    const WebRTCEndReasonEnum r =
        (session->state == SessionState::kActive) ? WebRTCEndReasonEnum::kICETimeout : WebRTCEndReasonEnum::kInviteTimeout;
    CleanupSession(sessionId);
    LogErrorOnFailure(mContext.requestorClient.SendEnd(peer, endpoint, sessionId, r, nullptr));
}

void DefaultWebRTCTransportProviderDelegate::OnPendingEndTimerFired(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    VerifyOrReturn(session != nullptr);

    ScopedNodeId peer          = session->peer;
    EndpointId endpoint        = session->originatingEndpointId;
    WebRTCEndReasonEnum reason = session->pendingEndReason;

    CleanupSession(sessionId);
    LogErrorOnFailure(mContext.requestorClient.SendEnd(peer, endpoint, sessionId, reason, nullptr));
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::FlushPendingRemoteCandidates(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    if (session == nullptr || session->pendingRemoteCandidates.empty() || session->peerConnection == nullptr)
    {
        return CHIP_NO_ERROR;
    }

    std::vector<BufferedCandidate> pending;
    pending.swap(session->pendingRemoteCandidates);

    for (const auto & buffered : pending)
    {
        Session * live = FindSession(sessionId);
        VerifyOrReturnError(live != nullptr && live->peerConnection != nullptr, CHIP_ERROR_INCORRECT_STATE);
        WebRTC::IceCandidate ice{
            .candidate = CharSpan(buffered.candidate.data(), buffered.candidate.size()),
            .sdpMid = buffered.sdpMid.has_value() ? std::make_optional(CharSpan(buffered.sdpMid->data(), buffered.sdpMid->size()))
                                                  : std::nullopt,
            .sdpMLineIndex = buffered.sdpMLineIndex,
        };
        ReturnErrorOnFailure(live->peerConnection->AddRemoteCandidate(ice));
    }
    return CHIP_NO_ERROR;
}

void DefaultWebRTCTransportProviderDelegate::FlushPendingCandidates(uint16_t sessionId)
{
    Session * session = FindSession(sessionId);
    if (session == nullptr || session->pendingLocalCandidates.empty())
    {
        return;
    }

    const ScopedNodeId peer   = session->peer;
    const EndpointId endpoint = session->originatingEndpointId;
    std::vector<BufferedCandidate> pending;
    pending.swap(session->pendingLocalCandidates);

    std::vector<ICECandidateStruct> wireCandidates;
    wireCandidates.reserve(pending.size());
    for (const auto & buffered : pending)
    {
        ICECandidateStruct & c = wireCandidates.emplace_back();
        c.candidate            = CharSpan(buffered.candidate.data(), buffered.candidate.size());
        if (buffered.sdpMid.has_value())
        {
            c.SDPMid.SetNonNull(CharSpan(buffered.sdpMid->data(), buffered.sdpMid->size()));
        }
        else
        {
            c.SDPMid.SetNull();
        }
        if (buffered.sdpMLineIndex.has_value())
        {
            c.SDPMLineIndex.SetNonNull(*buffered.sdpMLineIndex);
        }
        else
        {
            c.SDPMLineIndex.SetNull();
        }
    }

    LogErrorOnFailure(mContext.requestorClient.SendICECandidates(
        peer, endpoint, sessionId, Span<const ICECandidateStruct>(wireCandidates.data(), wireCandidates.size()), this));
}

void DefaultWebRTCTransportProviderDelegate::SendSingleCandidate(const Session & session, const WebRTC::IceCandidate & candidate)
{
    ICECandidateStruct wireCandidate;
    wireCandidate.candidate = candidate.candidate;
    if (candidate.sdpMid.has_value() && !candidate.sdpMid->empty())
    {
        wireCandidate.SDPMid.SetNonNull(*candidate.sdpMid);
    }
    else
    {
        wireCandidate.SDPMid.SetNull();
    }
    if (candidate.sdpMLineIndex.has_value())
    {
        wireCandidate.SDPMLineIndex.SetNonNull(*candidate.sdpMLineIndex);
    }
    else
    {
        wireCandidate.SDPMLineIndex.SetNull();
    }

    LogErrorOnFailure(mContext.requestorClient.SendICECandidates(session.peer, session.originatingEndpointId, session.sessionId,
                                                                 Span<const ICECandidateStruct>(&wireCandidate, 1), this));
}

template <typename Predicate>
void DefaultWebRTCTransportProviderDelegate::EndSessionsMatching(Predicate && predicate, WebRTCEndReasonEnum reason)
{
    struct Target
    {
        uint16_t sessionId;
        ScopedNodeId peer;
        EndpointId endpoint;
    };

    std::vector<Target> targets;
    for (const auto & session : mSessions)
    {
        if (predicate(*session))
        {
            targets.push_back({ session->sessionId, session->peer, session->originatingEndpointId });
        }
    }

    for (const auto & target : targets)
    {
        CleanupSession(target.sessionId);
        LogErrorOnFailure(mContext.requestorClient.SendEnd(target.peer, target.endpoint, target.sessionId, reason, nullptr));
    }
}

void DefaultWebRTCTransportProviderDelegate::CleanupSession(uint16_t sessionId)
{
    auto it = std::find_if(mSessions.begin(), mSessions.end(),
                           [sessionId](const std::unique_ptr<Session> & s) { return s->sessionId == sessionId; });
    if (it == mSessions.end())
    {
        return;
    }

    std::unique_ptr<Session> session = std::move(*it);
    mSessions.erase(it);
    session->events.active = false;

    mContext.timerDelegate.CancelTimer(&session->timeoutTimer);
    mContext.timerDelegate.CancelTimer(&session->pendingEndTimer);
    mContext.timerDelegate.CancelTimer(&session->signalTimer);
    mContext.requestorClient.CancelForSession(sessionId);

    if (session->streamsAcquired)
    {
        ReleaseStreams(session->audioStreams, session->videoStreams);
        session->streamsAcquired = false;
    }

    if (mProviderCluster != nullptr)
    {
        mProviderCluster->RemoveSession(sessionId);
    }

    // Never call PeerConnection::Close() or destroy EventsAdapter while inside an Events callback.
    if (mPeerEventDepth > 0)
    {
        mRetiredSessions.push_back(std::move(session));
        if (!mRetireTimerScheduled)
        {
            if (mContext.timerDelegate.StartTimer(&mRetireTimer, System::Clock::kZero) == CHIP_NO_ERROR)
            {
                mRetireTimerScheduled = true;
            }
        }
        return;
    }

    if (session->peerConnection != nullptr)
    {
        session->peerConnection->Close();
        session->peerConnection.reset();
    }

    DrainRetiredSessions();
}

CHIP_ERROR DefaultWebRTCTransportProviderDelegate::AcquireStreams(const std::vector<uint16_t> & audioStreams,
                                                                  const std::vector<uint16_t> & videoStreams)
{
    VerifyOrReturnError(mContext.avsmCluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    std::vector<uint16_t> acquiredAudio;
    std::vector<uint16_t> acquiredVideo;

    auto rollback = [&]() {
        for (uint16_t id : acquiredAudio)
        {
            LogErrorOnFailure(mContext.avsmCluster->UpdateAudioStreamRefCount(id, /* shouldIncrement = */ false));
        }
        for (uint16_t id : acquiredVideo)
        {
            LogErrorOnFailure(mContext.avsmCluster->UpdateVideoStreamRefCount(id, /* shouldIncrement = */ false));
        }
    };

    for (uint16_t id : audioStreams)
    {
        CHIP_ERROR err = mContext.avsmCluster->UpdateAudioStreamRefCount(id, /* shouldIncrement = */ true);
        if (err != CHIP_NO_ERROR)
        {
            rollback();
            return err;
        }
        acquiredAudio.push_back(id);
    }

    for (uint16_t id : videoStreams)
    {
        CHIP_ERROR err = mContext.avsmCluster->UpdateVideoStreamRefCount(id, /* shouldIncrement = */ true);
        if (err != CHIP_NO_ERROR)
        {
            rollback();
            return err;
        }
        acquiredVideo.push_back(id);
    }

    return CHIP_NO_ERROR;
}

void DefaultWebRTCTransportProviderDelegate::ReleaseStreams(const std::vector<uint16_t> & audioStreams,
                                                            const std::vector<uint16_t> & videoStreams)
{
    VerifyOrReturn(mContext.avsmCluster != nullptr);

    for (uint16_t id : audioStreams)
    {
        LogErrorOnFailure(mContext.avsmCluster->UpdateAudioStreamRefCount(id, /* shouldIncrement = */ false));
    }

    for (uint16_t id : videoStreams)
    {
        LogErrorOnFailure(mContext.avsmCluster->UpdateVideoStreamRefCount(id, /* shouldIncrement = */ false));
    }
}

} // namespace WebRTCTransportProvider
} // namespace Clusters
} // namespace app
} // namespace chip
