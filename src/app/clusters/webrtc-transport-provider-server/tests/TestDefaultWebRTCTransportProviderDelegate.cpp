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

#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <app/CASESessionManager.h>
#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <app/clusters/camera-av-stream-management-server/CameraMediaController.h>
#include <app/clusters/camera-av-stream-management-server/DefaultCameraAVStreamManagementDelegate.h>
#include <app/clusters/webrtc-transport-provider-server/DefaultWebRTCTransportProviderDelegate.h>
#include <app/clusters/webrtc-transport-provider-server/WebRTCTransportProviderCluster.h>
#include <app/server-cluster/testing/ClusterTester.h>
#include <clusters/CameraAvStreamManagement/Attributes.h>
#include <clusters/CameraAvStreamManagement/Commands.h>
#include <clusters/WebRTCTransportProvider/Commands.h>
#include <lib/core/CHIPError.h>
#include <lib/support/TimerDelegate.h>
#include <system/RAIIMockClock.h>
#include <system/SystemClock.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::WebRTCTransportProvider;
using namespace chip::Testing;
using namespace chip::Protocols::InteractionModel;

constexpr EndpointId kTestEndpointId = 1;
constexpr CharSpan kValidSdp         = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=-\r\nc=IN IP4 127.0.0.1\r\nt=0 0\r\n"
                                       "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
                                       "a=ice-ufrag:ufrag\r\na=ice-pwd:password\r\na=fingerprint:sha-256 00:11\r\n"_span;

class StubCameraMediaController : public CameraAvStreamManagement::CameraMediaController
{
public:
    CHIP_ERROR StartVideoStream(const CameraAvStreamManagement::VideoStreamStruct & stream) override { return CHIP_NO_ERROR; }
    CHIP_ERROR StopVideoStream(uint16_t streamId) override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartAudioStream(const CameraAvStreamManagement::AudioStreamStruct & stream) override { return CHIP_NO_ERROR; }
    CHIP_ERROR StopAudioStream(uint16_t streamId) override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartSnapshotStream(const CameraAvStreamManagement::SnapshotStreamStruct & stream) override { return CHIP_NO_ERROR; }
    CHIP_ERROR StopSnapshotStream(uint16_t streamId) override { return CHIP_NO_ERROR; }
    CHIP_ERROR CaptureSnapshot(std::optional<uint16_t> streamId, const CameraAvStreamManagement::VideoResolutionStruct & resolution,
                               CameraAvStreamManagement::ImageSnapshot & outSnapshot) override
    {
        return CHIP_NO_ERROR;
    }
};

class FakePeerConnectionFactory;

class FakePeerConnection : public WebRTC::PeerConnection
{
public:
    FakePeerConnection(FakePeerConnectionFactory & factory, uint16_t sessionId, PeerConnection::Events & events);
    ~FakePeerConnection() override;

    CHIP_ERROR CreateOffer() override
    {
        createOfferCalls++;
        if (emitCloseOnCreateOffer)
        {
            EmitClosed();
            return createOfferResult;
        }
        if (emitSyncOnCreateOffer && createOfferResult == CHIP_NO_ERROR)
        {
            EmitLocalDescription(WebRTC::SdpType::kOffer, kValidSdp);
        }
        return createOfferResult;
    }

    CHIP_ERROR CreateAnswer() override
    {
        createAnswerCalls++;
        if (emitCloseOnCreateAnswer)
        {
            EmitClosed();
            return createAnswerResult;
        }
        if (emitCandidateOnCreateAnswer)
        {
            EmitLocalCandidate("candidate:sync-answer"_span, "0"_span, 0);
        }
        if (emitSyncOnCreateAnswer && createAnswerResult == CHIP_NO_ERROR)
        {
            EmitLocalDescription(WebRTC::SdpType::kAnswer, kValidSdp);
        }
        return createAnswerResult;
    }

    CHIP_ERROR SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp) override
    {
        remoteDescriptions.emplace_back(type, std::string(sdp.data(), sdp.size()));
        if (emitCloseOnSetRemote)
        {
            EmitClosed();
        }
        return setRemoteResult;
    }

    CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate & candidate) override
    {
        remoteCandidates.emplace_back(candidate.candidate.data(), candidate.candidate.size());
        if (emitCloseOnAddRemoteCandidate)
        {
            EmitClosed();
        }
        return CHIP_NO_ERROR;
    }

    void UpdateStreams(Span<const uint16_t> videoStreamIds, Span<const uint16_t> audioStreamIds) override
    {
        updateStreamsCalls++;
        lastUpdatedVideoStreams.assign(videoStreamIds.begin(), videoStreamIds.end());
        lastUpdatedAudioStreams.assign(audioStreamIds.begin(), audioStreamIds.end());
    }

    void Close() override { closed = true; }

    void EmitLocalDescription(WebRTC::SdpType type, CharSpan sdp)
    {
        if (!closed)
        {
            events.OnLocalDescription(type, sdp);
        }
    }

    void EmitLocalCandidate(CharSpan candidate, std::optional<CharSpan> mid = std::nullopt,
                            std::optional<uint16_t> mline = std::nullopt)
    {
        if (!closed)
        {
            events.OnLocalCandidate(WebRTC::IceCandidate{ candidate, mid, mline });
        }
    }

    void EmitConnected()
    {
        if (!closed)
        {
            events.OnConnected();
        }
    }

    void EmitClosed()
    {
        if (!closed)
        {
            events.OnClosed();
        }
    }

    FakePeerConnectionFactory & factory;
    uint16_t sessionId = 0;
    PeerConnection::Events & events;
    CHIP_ERROR createOfferResult       = CHIP_NO_ERROR;
    CHIP_ERROR createAnswerResult      = CHIP_NO_ERROR;
    CHIP_ERROR setRemoteResult         = CHIP_NO_ERROR;
    bool emitSyncOnCreateOffer         = false;
    bool emitSyncOnCreateAnswer        = false;
    bool emitCloseOnCreateOffer        = false;
    bool emitCloseOnCreateAnswer       = false;
    bool emitCloseOnSetRemote          = false;
    bool emitCloseOnAddRemoteCandidate = false;
    bool emitCandidateOnCreateAnswer   = false;
    int createOfferCalls               = 0;
    int createAnswerCalls              = 0;
    int updateStreamsCalls             = 0;
    bool closed                        = false;
    std::vector<uint16_t> lastUpdatedVideoStreams;
    std::vector<uint16_t> lastUpdatedAudioStreams;
    std::vector<std::pair<WebRTC::SdpType, std::string>> remoteDescriptions;
    std::vector<std::string> remoteCandidates;
};

class FakePeerConnectionFactory : public WebRTC::PeerConnectionFactory
{
public:
    struct CreatedRecord
    {
        uint16_t sessionId;
        std::vector<uint16_t> videoStreamIds;
        std::vector<uint16_t> audioStreamIds;
        std::optional<WebRTC::IceTransportPolicy> iceTransportPolicy;
        std::optional<uint16_t> sframeCipherSuite;
        size_t iceServerCount = 0;
    };

    CHIP_ERROR Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                      std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override
    {
        ReturnErrorOnFailure(createResult);

        CreatedRecord rec;
        rec.sessionId          = config.sessionId;
        rec.iceTransportPolicy = config.iceTransportPolicy;
        rec.iceServerCount     = config.iceServers.size();
        if (config.sFrameConfig.has_value())
        {
            rec.sframeCipherSuite = config.sFrameConfig->cipherSuite;
        }
        rec.videoStreamIds.assign(config.videoStreamIds.begin(), config.videoStreamIds.end());
        rec.audioStreamIds.assign(config.audioStreamIds.begin(), config.audioStreamIds.end());
        createdRecords.push_back(std::move(rec));

        auto conn                    = std::make_unique<FakePeerConnection>(*this, config.sessionId, events);
        conn->emitSyncOnCreateOffer  = nextEmitSyncOnCreateOffer;
        conn->emitSyncOnCreateAnswer = nextEmitSyncOnCreateAnswer;
        conn->emitCloseOnCreateOffer = nextEmitCloseOnCreateOffer;
        conn->emitCloseOnSetRemote   = nextEmitCloseOnSetRemote;
        activeConnections.push_back(conn.get());
        outPeerConnection = std::move(conn);
        return CHIP_NO_ERROR;
    }

    FakePeerConnection * FindConnection(uint16_t sessionId) const
    {
        for (auto * conn : activeConnections)
        {
            if (conn->sessionId == sessionId)
            {
                return conn;
            }
        }
        return nullptr;
    }

    CHIP_ERROR createResult         = CHIP_NO_ERROR;
    bool nextEmitSyncOnCreateOffer  = false;
    bool nextEmitSyncOnCreateAnswer = false;
    bool nextEmitCloseOnCreateOffer = false;
    bool nextEmitCloseOnSetRemote   = false;
    std::vector<CreatedRecord> createdRecords;
    std::vector<FakePeerConnection *> activeConnections;
    int destroyedCount = 0;
};

FakePeerConnection::FakePeerConnection(FakePeerConnectionFactory & factoryRef, uint16_t id, PeerConnection::Events & ev) :
    factory(factoryRef), sessionId(id), events(ev)
{}

FakePeerConnection::~FakePeerConnection()
{
    factory.destroyedCount++;
    auto & list = factory.activeConnections;
    list.erase(std::remove(list.begin(), list.end(), this), list.end());
}

class InterceptingRequestorClient : public WebRTC::WebRTCTransportRequestorClient
{
public:
    using WebRTCTransportRequestorClient::CommandType;
    using WebRTCTransportRequestorClient::WebRTCTransportRequestorClient;

    struct CommandRecord
    {
        CommandType type;
        uint16_t sessionId = 0;
        std::string sdp;
        std::vector<std::string> candidates;
        Clusters::Globals::WebRTCEndReasonEnum endReason = Clusters::Globals::WebRTCEndReasonEnum::kUnknownEnumValue;
        bool hadCallback                                 = false;
    };

    void EstablishSession(PendingRequest & request) override
    {
        CommandRecord rec;
        rec.type        = request.commandType;
        rec.sessionId   = request.sessionId;
        rec.sdp         = request.sdp;
        rec.endReason   = request.endReason;
        rec.hadCallback = (request.callback != nullptr);
        for (const auto & c : request.candidates)
        {
            rec.candidates.push_back(c.candidate);
        }
        sentCommands.push_back(std::move(rec));

        Status status = Status::Success;
        if (nextResultStatus.has_value())
        {
            status = *nextResultStatus;
            nextResultStatus.reset();
        }
        auto owned = TakeRequest(&request);
        if (owned && !owned->cancelled && owned->callback != nullptr)
        {
            owned->callback->OnCommandResult(owned->sessionId, status == Status::Success ? CHIP_NO_ERROR : CHIP_ERROR_INTERNAL,
                                             status);
        }
    }

    std::optional<Status> nextResultStatus;
    std::vector<CommandRecord> sentCommands;
};

class MultiTimerDelegate : public TimerDelegate
{
public:
    CriticalFailure StartTimer(TimerContext * context, System::Clock::Timeout timeout) override
    {
        CancelTimer(context);
        mTimers.push_back({ context, mNow + timeout });
        return CHIP_NO_ERROR;
    }

    void CancelTimer(TimerContext * context) override
    {
        mTimers.erase(std::remove_if(mTimers.begin(), mTimers.end(), [context](const Entry & e) { return e.context == context; }),
                      mTimers.end());
    }

    bool IsTimerActive(TimerContext * context) override
    {
        return std::any_of(mTimers.begin(), mTimers.end(), [context](const Entry & e) { return e.context == context; });
    }

    System::Clock::Timestamp GetCurrentMonotonicTimestamp() override { return mNow; }

    void AdvanceClock(System::Clock::Timeout delta)
    {
        mNow += delta;
        while (true)
        {
            auto it = std::find_if(mTimers.begin(), mTimers.end(), [this](const Entry & e) { return e.deadline <= mNow; });
            if (it == mTimers.end())
            {
                break;
            }
            TimerContext * ctx = it->context;
            mTimers.erase(it);
            ctx->TimerFired();
        }
    }

private:
    struct Entry
    {
        TimerContext * context = nullptr;
        System::Clock::Timestamp deadline;
    };

    System::Clock::Timestamp mNow = System::Clock::Milliseconds64(0);
    std::vector<Entry> mTimers;
};

CameraAvStreamManagement::DefaultCameraAVStreamManagementDelegate::Config MakeAvsmDelegateConfig()
{
    CameraAvStreamManagement::DefaultCameraAVStreamManagementDelegate::Config config;
    config.availableVideoStreams = {
        { 10,
          StreamUsageEnum::kLiveView,
          CameraAvStreamManagement::VideoCodecEnum::kH264,
          15,
          60,
          { 320, 240 },
          { 1280, 720 },
          100000,
          4000000,
          1000,
          MakeOptional(false),
          MakeOptional(false),
          0 },
    };
    config.availableAudioStreams = {
        { 20, StreamUsageEnum::kLiveView, CameraAvStreamManagement::AudioCodecEnum::kOpus, 2, 48000, 64000, 24, 0 },
    };
    return config;
}

CameraAvStreamManagement::CameraAVStreamManagementCluster::InitArguments
MakeAvsmArgs(CameraAvStreamManagement::CameraAVStreamManagementDelegate & delegate)
{
    static std::array<CameraAvStreamManagement::AudioCodecEnum, 1> audioCodecs = {
        CameraAvStreamManagement::AudioCodecEnum::kOpus
    };
    static std::array<uint32_t, 1> sampleRates                         = { 48000 };
    static std::array<uint8_t, 1> bitDepths                            = { 24 };
    static CameraAvStreamManagement::AudioCapabilitiesStruct audioCaps = {
        2, Span<CameraAvStreamManagement::AudioCodecEnum>(audioCodecs), Span<uint32_t>(sampleRates), Span<uint8_t>(bitDepths)
    };

    return CameraAvStreamManagement::CameraAVStreamManagementCluster::InitArguments{
        .delegate   = delegate,
        .endpointId = kTestEndpointId,
        .features   = BitFlags<CameraAvStreamManagement::Feature>(CameraAvStreamManagement::Feature::kVideo,
                                                                  CameraAvStreamManagement::Feature::kAudio,
                                                                  CameraAvStreamManagement::Feature::kPrivacy),
        .optionalAttrs =
            BitFlags<CameraAvStreamManagement::OptionalAttribute>(CameraAvStreamManagement::OptionalAttribute::kHardPrivacyModeOn),
        .maxConcurrentEncoders        = 2,
        .maxEncodedPixelRate          = 1280 * 720 * 60,
        .videoSensorParams            = { 1280, 720, 60, Optional<uint16_t>() },
        .minViewPort                  = { 320, 240 },
        .rateDistortionTradeOffPoints = { { CameraAvStreamManagement::VideoCodecEnum::kH264, { 640, 480 }, 500000 } },
        .maxContentBufferSize         = 4096,
        .microphoneCapabilities       = audioCaps,
        .spkrCapabilities             = audioCaps,
        .maxNetworkBandwidth          = 10000000,
        .supportedStreamUsages        = { StreamUsageEnum::kLiveView, StreamUsageEnum::kRecording },
        .streamUsagePriorities        = { StreamUsageEnum::kLiveView, StreamUsageEnum::kRecording },
        .defaultAttributeValues       = { .viewport = { 0, 0, 1280, 720 } },
    };
}

struct ControllableUtcClock : public System::Clock::Internal::RAIIMockClock
{
    bool utcNull = false;

    CHIP_ERROR GetClock_RealTime(System::Clock::Microseconds64 & aCurTime) override
    {
        if (utcNull)
        {
            return CHIP_ERROR_REAL_TIME_NOT_SYNCED;
        }
        return System::Clock::Internal::RAIIMockClock::GetClock_RealTime(aCurTime);
    }
};

struct TestDefaultWebRTCTransportProviderDelegate : public ::testing::Test
{
    static void SetUpTestSuite() { ASSERT_SUCCESS(Platform::MemoryInit()); }
    static void TearDownTestSuite() { Platform::MemoryShutdown(); }

    TestDefaultWebRTCTransportProviderDelegate() :
        mAvsmDelegate(mMediaController, MakeAvsmDelegateConfig()), mAvsmCluster(MakeAvsmArgs(mAvsmDelegate)),
        mAvsmTester(mAvsmCluster), mRequestorClient(mCaseSessionManager),
        mProviderDelegate(DefaultWebRTCTransportProviderDelegate::Context{
            .peerFactory              = mPeerFactory,
            .requestorClient          = mRequestorClient,
            .timerDelegate            = mTimerDelegate,
            .avsmCluster              = &mAvsmCluster,
            .maxConcurrentSessions    = 2,
            .connectionTimeoutSeconds = 30,
            .deferredOffer            = false,
        }),
        mProviderCluster(kTestEndpointId, mProviderDelegate, mFabricTable), mProviderTester(mProviderCluster)
    {
        mProviderDelegate.SetWebRTCTransportProvider(&mProviderCluster);
        mAvsmDelegate.SetPrivacyObserver(&mProviderDelegate);
    }

    void SetUp() override
    {
        ASSERT_SUCCESS(mMockClock.SetClock_RealTime(System::Clock::Microseconds64(1'700'000'000'000'000ULL)));
        ASSERT_SUCCESS(mAvsmCluster.Startup(mAvsmTester.GetServerClusterContext()));
        ASSERT_SUCCESS(mProviderCluster.Startup(mProviderTester.GetServerClusterContext()));

        CameraAvStreamManagement::Commands::VideoStreamAllocate::Type vReq;
        vReq.streamUsage      = StreamUsageEnum::kLiveView;
        vReq.videoCodec       = CameraAvStreamManagement::VideoCodecEnum::kH264;
        vReq.minFrameRate     = 15;
        vReq.maxFrameRate     = 30;
        vReq.minResolution    = { 640, 480 };
        vReq.maxResolution    = { 1280, 720 };
        vReq.minBitRate       = 500000;
        vReq.maxBitRate       = 2000000;
        vReq.keyFrameInterval = 1000;
        auto vRes             = mAvsmTester.Invoke(CameraAvStreamManagement::Commands::VideoStreamAllocate::Id, vReq);
        ASSERT_TRUE(vRes.IsSuccess());
        ASSERT_TRUE(vRes.response.has_value());
        mVideoStreamId = vRes.response->videoStreamID;

        CameraAvStreamManagement::Commands::AudioStreamAllocate::Type aReq;
        aReq.streamUsage  = StreamUsageEnum::kLiveView;
        aReq.audioCodec   = CameraAvStreamManagement::AudioCodecEnum::kOpus;
        aReq.channelCount = 1;
        aReq.sampleRate   = 48000;
        aReq.bitRate      = 32000;
        aReq.bitDepth     = 24;
        auto aRes         = mAvsmTester.Invoke(CameraAvStreamManagement::Commands::AudioStreamAllocate::Id, aReq);
        ASSERT_TRUE(aRes.IsSuccess());
        ASSERT_TRUE(aRes.response.has_value());
        mAudioStreamId = aRes.response->audioStreamID;
    }

    void TearDown() override
    {
        mProviderDelegate.Shutdown();
        mProviderCluster.Shutdown(ClusterShutdownType::kClusterShutdown);
        mAvsmCluster.Shutdown(ClusterShutdownType::kClusterShutdown);
    }

    StubCameraMediaController mMediaController;
    CameraAvStreamManagement::DefaultCameraAVStreamManagementDelegate mAvsmDelegate;
    CameraAvStreamManagement::CameraAVStreamManagementCluster mAvsmCluster;
    ClusterTester mAvsmTester;
    CASESessionManager mCaseSessionManager;
    FakePeerConnectionFactory mPeerFactory;
    InterceptingRequestorClient mRequestorClient;
    MultiTimerDelegate mTimerDelegate;
    FabricTable mFabricTable;
    ControllableUtcClock mMockClock;
    DefaultWebRTCTransportProviderDelegate mProviderDelegate;
    WebRTCTransportProviderCluster mProviderCluster;
    ClusterTester mProviderTester;
    uint16_t mVideoStreamId = 0;
    uint16_t mAudioStreamId = 0;
};

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SolicitOfferFullNegotiationAndEndSession)
{
    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>()); // auto-select
    solicit.audioStreamID.SetValue(DataModel::Nullable<uint16_t>()); // auto-select
    solicit.ICETransportPolicy = MakeOptional("relay"_span);

    auto res = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    EXPECT_EQ(mProviderDelegate.SessionCount(), 1u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 1u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 1u);

    auto sessions = mProviderCluster.GetCurrentSessions();
    ASSERT_EQ(sessions.size(), 1u);
    ASSERT_TRUE(sessions[0].videoStreams.HasValue());
    ASSERT_TRUE(sessions[0].audioStreams.HasValue());
    EXPECT_EQ(*sessions[0].videoStreams.Value().begin(), mVideoStreamId);
    EXPECT_EQ(*sessions[0].audioStreams.Value().begin(), mAudioStreamId);

    ASSERT_EQ(mPeerFactory.createdRecords.size(), 1u);
    EXPECT_EQ(mPeerFactory.createdRecords[0].iceTransportPolicy, std::make_optional(WebRTC::IceTransportPolicy::kRelay));
    EXPECT_EQ(mPeerFactory.createdRecords[0].videoStreamIds, (std::vector<uint16_t>{ mVideoStreamId }));
    EXPECT_EQ(mPeerFactory.createdRecords[0].audioStreamIds, (std::vector<uint16_t>{ mAudioStreamId }));

    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);
    EXPECT_EQ(conn->createOfferCalls, 1);

    // Candidate emitted before local Offer must wait until Offer is sent, then flush.
    conn->EmitLocalCandidate("early-cand"_span, "0"_span, 0);
    EXPECT_TRUE(mRequestorClient.sentCommands.empty());

    conn->EmitLocalDescription(WebRTC::SdpType::kOffer, CharSpan(kValidSdp));
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 2u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kOffer);
    EXPECT_EQ(mRequestorClient.sentCommands[1].type, InterceptingRequestorClient::CommandType::kICECandidates);
    EXPECT_EQ(mRequestorClient.sentCommands[1].candidates[0], "early-cand");

    Commands::ProvideAnswer::Type answer;
    answer.webRTCSessionID = sessionId;
    answer.sdp             = CharSpan(kValidSdp);
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());
    ASSERT_EQ(conn->remoteDescriptions.size(), 1u);
    EXPECT_EQ(conn->remoteDescriptions[0].first, WebRTC::SdpType::kAnswer);

    // Connected cancels timeout timer; advancing past 30s keeps session alive.
    conn->EmitConnected();
    mTimerDelegate.AdvanceClock(System::Clock::Seconds32(35));
    EXPECT_EQ(mProviderDelegate.SessionCount(), 1u);

    Commands::EndSession::Type endReq;
    endReq.webRTCSessionID = sessionId;
    endReq.reason          = WebRTCEndReasonEnum::kUserHangup;
    EXPECT_TRUE(mProviderTester.Invoke(Commands::EndSession::Id, endReq).IsSuccess());

    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 0u);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, ProvideOfferSlotLimitDoesNotLeak)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = CharSpan(kValidSdp);
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 2u);
    EXPECT_EQ(mProviderCluster.GetCurrentSessions().size(), 2u);

    auto overLimit = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    EXPECT_EQ(overLimit.GetStatusCode(), ClusterStatusCode(Status::ResourceExhausted));
    EXPECT_EQ(mProviderDelegate.SessionCount(), 2u);
    EXPECT_EQ(mProviderCluster.GetCurrentSessions().size(), 2u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 2u);

    // Ending one frees a slot for a subsequent ProvideOffer.
    uint16_t firstId = mProviderCluster.GetCurrentSessions()[0].id;
    Commands::EndSession::Type endReq;
    endReq.webRTCSessionID = firstId;
    endReq.reason          = WebRTCEndReasonEnum::kUserHangup;
    ASSERT_TRUE(mProviderTester.Invoke(Commands::EndSession::Id, endReq).IsSuccess());
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 2u);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SolicitOfferOverLimitSendsEndAndRemovesClusterSession)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = CharSpan(kValidSdp);
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());

    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    auto res = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t overId = res.response->webRTCSessionID;
    EXPECT_EQ(mProviderCluster.GetCurrentSessions().size(), 3u);

    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(mProviderCluster.GetCurrentSessions().size(), 2u);
    EXPECT_FALSE(mProviderDelegate.HasSession(overId));
    ASSERT_FALSE(mRequestorClient.sentCommands.empty());
    EXPECT_EQ(mRequestorClient.sentCommands.back().type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands.back().sessionId, overId);
    EXPECT_EQ(mRequestorClient.sentCommands.back().endReason, WebRTCEndReasonEnum::kOutOfResources);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, PeerClosedAndTimeoutCleanUpClusterState)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = CharSpan(kValidSdp);
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res1 = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res1.IsSuccess());
    ASSERT_TRUE(res1.response.has_value());
    uint16_t id1 = res1.response->webRTCSessionID;

    FakePeerConnection * conn1 = mPeerFactory.FindConnection(id1);
    ASSERT_NE(conn1, nullptr);
    conn1->EmitClosed();
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);

    auto res2 = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res2.IsSuccess());
    ASSERT_TRUE(res2.response.has_value());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 1u);

    mTimerDelegate.AdvanceClock(System::Clock::Seconds32(31));
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, PrivacyModeEndsLiveViewSession)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = CharSpan(kValidSdp);
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    offer.audioStreamID.SetValue(DataModel::Nullable<uint16_t>(mAudioStreamId));

    auto res = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    EXPECT_TRUE(
        mAvsmTester.WriteAttribute(CameraAvStreamManagement::Attributes::SoftLivestreamPrivacyModeEnabled::Id, true).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 0u);

    ASSERT_FALSE(mRequestorClient.sentCommands.empty());
    EXPECT_EQ(mRequestorClient.sentCommands.back().type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands.back().sessionId, sessionId);
    EXPECT_EQ(mRequestorClient.sentCommands.back().endReason, WebRTCEndReasonEnum::kPrivacyMode);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SFrameAndUtcTimeValidation)
{
    uint8_t shortKey[8] = {};
    Structs::SFrameStruct::Type badSframe;
    badSframe.cipherSuite = 0x0001; // expects 16 bytes
    badSframe.baseKey     = ByteSpan(shortKey, sizeof(shortKey));
    const uint8_t kid[2]  = { 0x01, 0x02 };
    badSframe.kid         = ByteSpan(kid, sizeof(kid));

    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = CharSpan(kValidSdp);
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    offer.SFrameConfig = MakeOptional(badSframe);

    EXPECT_EQ(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).GetStatusCode(),
              ClusterStatusCode(Status::DynamicConstraintError));

    offer.SFrameConfig.ClearValue();
    mMockClock.utcNull = true;

    const CharSpan urls[] = { "turns:turn.example.com:5349"_span };
    Globals::Structs::ICEServerStruct::Type iceServer;
    iceServer.URLs   = DataModel::List<const CharSpan>(urls, 1);
    offer.ICEServers = MakeOptional(DataModel::List<const Globals::Structs::ICEServerStruct::Type>(&iceServer, 1));

    EXPECT_EQ(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).GetStatusCode(), ClusterStatusCode(Status::InvalidInState));

    bool isNull = false;
    ASSERT_SUCCESS(mProviderDelegate.IsUTCTimeNull(isNull));
    EXPECT_TRUE(isNull);

    mMockClock.utcNull = false;
    ASSERT_SUCCESS(mProviderDelegate.IsUTCTimeNull(isNull));
    EXPECT_FALSE(isNull);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, ProvideAnswerStateChecksAndRetryOnFailure)
{
    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);

    // ProvideAnswer arriving before local Offer is emitted must fail.
    Commands::ProvideAnswer::Type answer;
    answer.webRTCSessionID = sessionId;
    answer.sdp             = kValidSdp;
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());

    // Emit local Offer, then fail first SetRemoteDescription; retry must still run.
    conn->EmitLocalDescription(WebRTC::SdpType::kOffer, kValidSdp);
    conn->setRemoteResult = CHIP_ERROR_INTERNAL;
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());

    conn->setRemoteResult = CHIP_NO_ERROR;
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());
    // Duplicate answer once kActive is idempotent.
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, ReOfferPreservesMetadataAndRollsBackOnError)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = kValidSdp;
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 7;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res1 = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res1.IsSuccess());
    ASSERT_TRUE(res1.response.has_value());
    uint16_t sessionId = res1.response->webRTCSessionID;

    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);
    EXPECT_EQ(conn->createAnswerCalls, 1);
    conn->EmitLocalDescription(WebRTC::SdpType::kAnswer, kValidSdp);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kAnswer);

    // Re-offer with new stream lists; failing SetRemoteDescription must roll back audio acquisition.
    conn->setRemoteResult = CHIP_ERROR_INTERNAL;
    Commands::ProvideOffer::Type reOffer;
    reOffer.webRTCSessionID.SetNonNull(sessionId);
    reOffer.sdp                   = kValidSdp;
    reOffer.streamUsage           = StreamUsageEnum::kLiveView;
    reOffer.originatingEndpointID = 7;
    reOffer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    reOffer.audioStreamID.SetValue(DataModel::Nullable<uint16_t>(mAudioStreamId));
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer).IsSuccess());
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 1u);

    // Succeeding re-offer preserves originatingEndpointID=7 and streamUsage=kLiveView.
    conn->setRemoteResult = CHIP_NO_ERROR;
    auto res2             = mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer);
    ASSERT_TRUE(res2.IsSuccess());
    EXPECT_EQ(conn->createAnswerCalls, 2);
    auto sessions = mProviderCluster.GetCurrentSessions();
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0].peerEndpointID, 7u);
    EXPECT_EQ(sessions[0].streamUsage, StreamUsageEnum::kLiveView);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 1u);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SyncOfferDispatchIsDeferredPastResponseAndTimeoutSendsEnd)
{
    mPeerFactory.nextEmitSyncOnCreateOffer = true;

    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    // Outbound Offer must NOT have fired synchronously before SolicitOfferResponse returned.
    EXPECT_TRUE(mRequestorClient.sentCommands.empty());

    // Next loop tick sends the buffered Offer.
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kOffer);

    // Timeout before answer must send End(kInviteTimeout) without a delegate callback and clean up session.
    mTimerDelegate.AdvanceClock(System::Clock::Seconds32(31));
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 2u);
    EXPECT_EQ(mRequestorClient.sentCommands[1].type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands[1].sessionId, sessionId);
    EXPECT_EQ(mRequestorClient.sentCommands[1].endReason, WebRTCEndReasonEnum::kInviteTimeout);
    EXPECT_FALSE(mRequestorClient.sentCommands[1].hadCallback);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, ProvideAnswerRejectedOnAnswererActiveSessionAndMalformedSdp)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = "not-an-sdp"_span;
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());

    offer.sdp = kValidSdp;
    auto res  = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);
    conn->EmitLocalDescription(WebRTC::SdpType::kAnswer, kValidSdp);

    // Answerer session is now kActive, but must reject unsolicited ProvideAnswer.
    Commands::ProvideAnswer::Type answer;
    answer.webRTCSessionID = sessionId;
    answer.sdp             = kValidSdp;
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, ProvideICECandidatesBufferingFlushAndNotFoundCleanup)
{
    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId = res.response->webRTCSessionID;

    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);

    // Remote candidates before remote description are buffered and flushed when ProvideAnswer arrives.
    ICECandidateStruct remoteCand;
    remoteCand.candidate = "candidate:remote-1"_span;
    remoteCand.SDPMid.SetNonNull("0"_span);
    remoteCand.SDPMLineIndex.SetNonNull(0);
    Commands::ProvideICECandidates::Type provideIce;
    provideIce.webRTCSessionID = sessionId;
    provideIce.ICECandidates   = DataModel::List<const ICECandidateStruct>(&remoteCand, 1);
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideICECandidates::Id, provideIce).IsSuccess());
    EXPECT_TRUE(conn->remoteCandidates.empty());

    // Local candidate emitted before Offer is buffered, then flushed on SendOffer; NotFound cleans up safely.
    conn->EmitLocalCandidate("candidate:local-1"_span, "0"_span, 0);
    mRequestorClient.nextResultStatus.reset();
    conn->EmitLocalDescription(WebRTC::SdpType::kOffer, kValidSdp);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 2u);
    EXPECT_EQ(mRequestorClient.sentCommands[1].type, InterceptingRequestorClient::CommandType::kICECandidates);

    Commands::ProvideAnswer::Type answer;
    answer.webRTCSessionID = sessionId;
    answer.sdp             = kValidSdp;
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());
    ASSERT_EQ(conn->remoteCandidates.size(), 1u);
    EXPECT_EQ(conn->remoteCandidates[0], "candidate:remote-1");

    // Outbound NotFound response on local candidate must clean up the session cleanly.
    mRequestorClient.nextResultStatus = Status::NotFound;
    conn->EmitLocalCandidate("candidate:local-2"_span, "0"_span, 0);
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, DeferredOfferStartsOnTimerAndHandlesFailure)
{
    DefaultWebRTCTransportProviderDelegate deferredDelegate(DefaultWebRTCTransportProviderDelegate::Context{
        .peerFactory              = mPeerFactory,
        .requestorClient          = mRequestorClient,
        .timerDelegate            = mTimerDelegate,
        .avsmCluster              = &mAvsmCluster,
        .maxConcurrentSessions    = 2,
        .connectionTimeoutSeconds = 30,
        .deferredOffer            = true,
    });
    WebRTCTransportProviderCluster deferredCluster(kTestEndpointId, deferredDelegate, mFabricTable);
    deferredDelegate.SetWebRTCTransportProvider(&deferredCluster);
    ClusterTester deferredTester(deferredCluster);
    ASSERT_SUCCESS(deferredCluster.Startup(deferredTester.GetServerClusterContext()));

    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 3;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    auto res = deferredTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    EXPECT_TRUE(res.response->deferredOffer);
    uint16_t sessionId = res.response->webRTCSessionID;
    EXPECT_EQ(mPeerFactory.FindConnection(sessionId), nullptr);

    // Timer starts deferred peer creation and sends Offer when peer emits it.
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);
    EXPECT_EQ(conn->createOfferCalls, 1);
    conn->EmitLocalDescription(WebRTC::SdpType::kOffer, kValidSdp);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kOffer);

    // Deferred offer creation failure cleans up the session, releases streams, and sends End(kOutOfResources).
    mRequestorClient.sentCommands.clear();
    mPeerFactory.createResult = CHIP_ERROR_INTERNAL;
    auto failRes              = deferredTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(failRes.IsSuccess());
    ASSERT_TRUE(failRes.response.has_value());
    EXPECT_TRUE(failRes.response->deferredOffer);
    uint16_t failedSessionId = failRes.response->webRTCSessionID;
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    mPeerFactory.createResult = CHIP_NO_ERROR;
    EXPECT_EQ(deferredDelegate.SessionCount(), 1u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 1u);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands[0].sessionId, failedSessionId);
    EXPECT_EQ(mRequestorClient.sentCommands[0].endReason, WebRTCEndReasonEnum::kOutOfResources);
    EXPECT_FALSE(mRequestorClient.sentCommands[0].hadCallback);

    deferredDelegate.Shutdown();
    deferredCluster.Shutdown(ClusterShutdownType::kClusterShutdown);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SyncCloseAndReOfferBufferEarlyLocalCandidates)
{
    // Synchronous OnClosed during CreateOffer must fail cleanly without destroying the PeerConnection mid-callback.
    mPeerFactory.nextEmitCloseOnCreateOffer = true;
    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    EXPECT_FALSE(mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_TRUE(mProviderCluster.GetCurrentSessions().empty());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
    // Deferred retirement closes and frees the peer connection on the next timer tick.
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    mPeerFactory.nextEmitCloseOnCreateOffer = false;

    // Re-offer must buffer local candidates emitted synchronously during CreateAnswer until Answer is sent.
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = kValidSdp;
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    auto res = mProviderTester.Invoke(Commands::ProvideOffer::Id, offer);
    ASSERT_TRUE(res.IsSuccess());
    ASSERT_TRUE(res.response.has_value());
    uint16_t sessionId        = res.response->webRTCSessionID;
    FakePeerConnection * conn = mPeerFactory.FindConnection(sessionId);
    ASSERT_NE(conn, nullptr);
    conn->EmitLocalDescription(WebRTC::SdpType::kAnswer, kValidSdp);
    mRequestorClient.sentCommands.clear();

    conn->emitCandidateOnCreateAnswer = true;
    conn->emitSyncOnCreateAnswer      = true;
    Commands::ProvideOffer::Type reOffer;
    reOffer.webRTCSessionID.SetNonNull(sessionId);
    reOffer.sdp                   = kValidSdp;
    reOffer.streamUsage           = StreamUsageEnum::kLiveView;
    reOffer.originatingEndpointID = 2;
    reOffer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    // Re-offering with the same video stream preserves ref-count without invoking UpdateStreams.
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer).IsSuccess());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 1u);
    EXPECT_EQ(conn->updateStreamsCalls, 0);
    // Neither Answer nor ICE candidate may be sent synchronously before ProvideOfferResponse returns.
    EXPECT_TRUE(mRequestorClient.sentCommands.empty());

    // Signal timer sends Answer first, then flushes buffered local candidate.
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 2u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kAnswer);
    EXPECT_EQ(mRequestorClient.sentCommands[1].type, InterceptingRequestorClient::CommandType::kICECandidates);

    // Explicit empty VideoStreams list on re-offer clears the video stream, releases its ref-count, and notifies PeerConnection.
    mRequestorClient.sentCommands.clear();
    conn->emitCandidateOnCreateAnswer = false;
    conn->emitSyncOnCreateAnswer      = false;
    Commands::ProvideOffer::Type clearOffer;
    clearOffer.webRTCSessionID.SetNonNull(sessionId);
    clearOffer.sdp                   = kValidSdp;
    clearOffer.streamUsage           = StreamUsageEnum::kLiveView;
    clearOffer.originatingEndpointID = 2;
    clearOffer.videoStreams.SetValue(DataModel::List<const uint16_t>());
    clearOffer.audioStreams.SetValue(DataModel::List<const uint16_t>(&mAudioStreamId, 1));
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, clearOffer).IsSuccess());
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 1u);
    EXPECT_EQ(conn->updateStreamsCalls, 1);
    EXPECT_TRUE(conn->lastUpdatedVideoStreams.empty());
    EXPECT_EQ(conn->lastUpdatedAudioStreams, (std::vector<uint16_t>{ mAudioStreamId }));
    // Restore video stream and clear audio for subsequent sub-checks below.
    Commands::ProvideOffer::Type restoreOffer;
    restoreOffer.webRTCSessionID.SetNonNull(sessionId);
    restoreOffer.sdp                   = kValidSdp;
    restoreOffer.streamUsage           = StreamUsageEnum::kLiveView;
    restoreOffer.originatingEndpointID = 2;
    restoreOffer.videoStreams.SetValue(DataModel::List<const uint16_t>(&mVideoStreamId, 1));
    restoreOffer.audioStreams.SetValue(DataModel::List<const uint16_t>());
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, restoreOffer).IsSuccess());
    conn->EmitLocalDescription(WebRTC::SdpType::kAnswer, kValidSdp);
    mRequestorClient.sentCommands.clear();

    // Failed re-offer must restore localDescriptionSent and flush candidates buffered during the failed attempt.
    mRequestorClient.sentCommands.clear();
    conn->emitSyncOnCreateAnswer      = false;
    conn->emitCandidateOnCreateAnswer = true;
    conn->createAnswerResult          = CHIP_ERROR_INTERNAL;
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer).IsSuccess());
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kICECandidates);
    conn->createAnswerResult = CHIP_NO_ERROR;

    // Synchronous close on re-offer with changed streams must release newly acquired stream ref-count.
    conn->emitCandidateOnCreateAnswer = false;
    conn->emitSyncOnCreateAnswer      = false;
    conn->emitCloseOnCreateAnswer     = true;
    reOffer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    reOffer.audioStreamID.SetValue(DataModel::Nullable<uint16_t>(mAudioStreamId));
    EXPECT_FALSE(mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedVideoStreams()[0].referenceCount, 0u);
    EXPECT_EQ(mAvsmCluster.GetAllocatedAudioStreams()[0].referenceCount, 0u);
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(mPeerFactory.FindConnection(sessionId), nullptr);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, SoftRecordingAndHardPrivacyTerminateMatchingSessions)
{
    Commands::ProvideOffer::Type offer;
    offer.webRTCSessionID.SetNull();
    offer.sdp                   = kValidSdp;
    offer.streamUsage           = StreamUsageEnum::kLiveView;
    offer.originatingEndpointID = 2;
    offer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    ASSERT_TRUE(mProviderTester.Invoke(Commands::ProvideOffer::Id, offer).IsSuccess());
    EXPECT_EQ(mProviderDelegate.SessionCount(), 1u);

    // Soft recording privacy must NOT end a LiveView session.
    mProviderDelegate.OnSoftRecordingPrivacyModeChanged(true);
    EXPECT_EQ(mProviderDelegate.SessionCount(), 1u);

    // Hard privacy ends all sessions and passes nullptr callback to SendEnd.
    mProviderDelegate.OnHardPrivacyModeChanged(true);
    EXPECT_EQ(mProviderDelegate.SessionCount(), 0u);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands[0].endReason, WebRTCEndReasonEnum::kPrivacyMode);
    EXPECT_FALSE(mRequestorClient.sentCommands[0].hadCallback);
}

TEST_F(TestDefaultWebRTCTransportProviderDelegate, PendingEndSessionRejectsReOfferAndIgnoresLateAnswerAndCandidates)
{
    Commands::SolicitOffer::Type solicit;
    solicit.streamUsage           = StreamUsageEnum::kLiveView;
    solicit.originatingEndpointID = 2;
    solicit.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));

    // Fill maxConcurrentSessions (= 2) with active sessions.
    ASSERT_TRUE(mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit).IsSuccess());
    ASSERT_TRUE(mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit).IsSuccess());

    // 3rd SolicitOffer creates a kPendingEnd session scheduled to send End(kOutOfResources).
    auto refusedRes = mProviderTester.Invoke(Commands::SolicitOffer::Id, solicit);
    ASSERT_TRUE(refusedRes.IsSuccess());
    ASSERT_TRUE(refusedRes.response.has_value());
    const uint16_t pendingEndSessionId = refusedRes.response->webRTCSessionID;

    // Before pendingEndTimer fires: ProvideOffer fails with InvalidInState.
    Commands::ProvideOffer::Type reOffer;
    reOffer.webRTCSessionID.SetNonNull(pendingEndSessionId);
    reOffer.sdp                   = kValidSdp;
    reOffer.streamUsage           = StreamUsageEnum::kLiveView;
    reOffer.originatingEndpointID = 2;
    reOffer.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(mVideoStreamId));
    EXPECT_EQ(mProviderTester.Invoke(Commands::ProvideOffer::Id, reOffer).GetStatusCode(),
              ClusterStatusCode(Status::InvalidInState));

    // Late ProvideAnswer and ProvideICECandidates on the ending session are ignored and succeed.
    Commands::ProvideAnswer::Type answer;
    answer.webRTCSessionID = pendingEndSessionId;
    answer.sdp             = kValidSdp;
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideAnswer::Id, answer).IsSuccess());

    Clusters::Globals::Structs::ICECandidateStruct::Type cand;
    cand.candidate = "candidate:late"_span;
    cand.SDPMid.SetNonNull("0"_span);
    cand.SDPMLineIndex.SetNonNull(0);
    Commands::ProvideICECandidates::Type ice;
    ice.webRTCSessionID = pendingEndSessionId;
    ice.ICECandidates   = DataModel::List<const Clusters::Globals::Structs::ICECandidateStruct::Type>(&cand, 1);
    EXPECT_TRUE(mProviderTester.Invoke(Commands::ProvideICECandidates::Id, ice).IsSuccess());

    // Firing the timer sends End(kOutOfResources) and removes the pending-end session.
    mRequestorClient.sentCommands.clear();
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(mRequestorClient.sentCommands.size(), 1u);
    EXPECT_EQ(mRequestorClient.sentCommands[0].type, InterceptingRequestorClient::CommandType::kEnd);
    EXPECT_EQ(mRequestorClient.sentCommands[0].sessionId, pendingEndSessionId);
    EXPECT_EQ(mRequestorClient.sentCommands[0].endReason, WebRTCEndReasonEnum::kOutOfResources);
}

} // namespace
