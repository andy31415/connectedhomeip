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

#include <device/types/camera/Camera.h>
#include <device/types/camera/impl/LoggingCamera.h>
#include <device/types/snapshot-camera/SnapshotCamera.h>
#include <device/types/snapshot-camera/impl/LoggingSnapshotCamera.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <app/CASESessionManager.h>
#include <app/server-cluster/testing/ClusterTester.h>
#include <app/server-cluster/testing/FabricTestFixture.h>
#include <app/server-cluster/testing/TestServerClusterContext.h>
#include <clusters/CameraAvStreamManagement/Attributes.h>
#include <clusters/CameraAvStreamManagement/Commands.h>
#include <clusters/Descriptor/ClusterId.h>
#include <clusters/WebRTCTransportProvider/Attributes.h>
#include <clusters/WebRTCTransportProvider/Commands.h>
#include <clusters/WebRTCTransportRequestor/ClusterId.h>
#include <data-model-providers/codedriven/CodeDrivenDataModelProvider.h>
#include <devices/Types.h>
#include <lib/support/TimerDelegateMock.h>
#include <platform/CHIPDeviceLayer.h>

#include <algorithm>
#include <limits>

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using namespace chip::app::Clusters::WebRTCTransportProvider;
using chip::Protocols::InteractionModel::Status;
using chip::Testing::ClusterTester;

namespace {

constexpr EndpointId kCameraEndpoint         = 1;
constexpr EndpointId kSecondCameraEndpoint   = 2;
constexpr EndpointId kSnapshotCameraEndpoint = 3;

class TestCamera : public ::testing::Test
{
public:
    static void SetUpTestSuite() { ASSERT_SUCCESS(chip::Platform::MemoryInit()); }
    static void TearDownTestSuite() { chip::Platform::MemoryShutdown(); }

    void SetUp() override { ASSERT_SUCCESS(mFabricFixture.SetUpTestFabric(mTestFabricIndex)); }

    void TearDown() override { ASSERT_SUCCESS(mFabricFixture.TearDownTestFabric(mTestFabricIndex)); }

    LoggingCamera::Context MakeLoggingCameraContext()
    {
        return LoggingCamera::Context{
            .fabricTable        = mFabricFixture.GetFabricTable(),
            .caseSessionManager = mCaseSessionManager,
            .timerDelegate      = mTimerDelegate,
        };
    }

protected:
    Testing::TestServerClusterContext mContext;
    CodeDrivenDataModelProvider mProvider{ mContext.StorageDelegate(), mContext.AttributePersistenceProvider() };
    Testing::FabricTestFixture mFabricFixture{ &mContext.StorageDelegate() };
    CASESessionManager mCaseSessionManager;
    TimerDelegateMock mTimerDelegate;
    FabricIndex mTestFabricIndex = kMinValidFabricIndex;
};

TEST_F(TestCamera, CameraRegistrationDescriptorAndTeardown)
{
    LoggingCamera camera(MakeLoggingCameraContext());

    ASSERT_SUCCESS(camera.Register(kCameraEndpoint, mProvider));
    EXPECT_EQ(camera.GetEndpointId(), kCameraEndpoint);

    ASSERT_SUCCESS(mProvider.Startup(mContext.ImContext()));

    ReadOnlyBufferBuilder<DataModel::EndpointEntry> endpoints;
    ASSERT_SUCCESS(mProvider.Endpoints(endpoints));
    auto endpointList = endpoints.TakeBuffer();
    ASSERT_EQ(endpointList.size(), 1U);
    EXPECT_EQ(endpointList[0].id, kCameraEndpoint);

    ReadOnlyBufferBuilder<DataModel::DeviceTypeEntry> deviceTypes;
    ASSERT_SUCCESS(mProvider.DeviceTypes(kCameraEndpoint, deviceTypes));
    auto deviceTypeList = deviceTypes.TakeBuffer();
    ASSERT_EQ(deviceTypeList.size(), 1U);
    EXPECT_EQ(deviceTypeList[0].deviceTypeId, Device::Type::kCamera.deviceTypeId);
    EXPECT_EQ(deviceTypeList[0].deviceTypeRevision, Device::Type::kCamera.deviceTypeRevision);

    ReadOnlyBufferBuilder<DataModel::ServerClusterEntry> serverClusters;
    ASSERT_SUCCESS(mProvider.ServerClusters(kCameraEndpoint, serverClusters));
    auto serverClusterList = serverClusters.TakeBuffer();
    auto hasServerCluster  = [&](ClusterId id) {
        return std::any_of(serverClusterList.begin(), serverClusterList.end(),
                           [id](const DataModel::ServerClusterEntry & entry) { return entry.clusterId == id; });
    };
    EXPECT_TRUE(hasServerCluster(Descriptor::Id));
    EXPECT_TRUE(hasServerCluster(CameraAvStreamManagement::Id));
    EXPECT_TRUE(hasServerCluster(WebRTCTransportProvider::Id));

    ReadOnlyBufferBuilder<ClusterId> clientClusters;
    ASSERT_SUCCESS(mProvider.ClientClusters(kCameraEndpoint, clientClusters));
    auto clientClusterList = clientClusters.TakeBuffer();
    ASSERT_EQ(clientClusterList.size(), 1U);
    EXPECT_EQ(clientClusterList[0], WebRTCTransportRequestor::Id);

    // Clean teardown while provider is started, followed by re-registration on another endpoint.
    camera.Unregister(mProvider);
    EXPECT_EQ(camera.GetEndpointId(), kInvalidEndpointId);
    EXPECT_SUCCESS(mProvider.Shutdown());

    ASSERT_SUCCESS(camera.Register(kSecondCameraEndpoint, mProvider));
    EXPECT_EQ(camera.GetEndpointId(), kSecondCameraEndpoint);
    camera.Unregister(mProvider);
    EXPECT_EQ(camera.GetEndpointId(), kInvalidEndpointId);
}

TEST_F(TestCamera, CameraRejectsMissingMandatoryFeaturesOrEmptyConfig)
{
    Camera::Config missingVideo = LoggingCamera::DefaultConfig();
    missingVideo.features.Clear(CameraAvStreamManagement::Feature::kVideo);
    LoggingCamera badFeatureCamera(MakeLoggingCameraContext(), missingVideo);
    EXPECT_EQ(badFeatureCamera.Register(kCameraEndpoint, mProvider), CHIP_ERROR_INVALID_ARGUMENT);

    Camera::Config emptyUsages = LoggingCamera::DefaultConfig();
    emptyUsages.supportedStreamUsages.clear();
    LoggingCamera emptyUsagesCamera(MakeLoggingCameraContext(), emptyUsages);
    EXPECT_EQ(emptyUsagesCamera.Register(kCameraEndpoint, mProvider), CHIP_ERROR_INVALID_ARGUMENT);
}

TEST_F(TestCamera, CameraAvsmAttributesAndStubWebRTC)
{
    LoggingCamera camera(MakeLoggingCameraContext());
    ASSERT_SUCCESS(camera.Register(kCameraEndpoint, mProvider));
    ASSERT_SUCCESS(mProvider.Startup(mContext.ImContext()));

    {
        ClusterTester avsmTester(camera.CameraAVStreamManagementCluster());
        CameraAvStreamManagement::Attributes::FeatureMap::TypeInfo::DecodableType featureMap = 0;
        ASSERT_SUCCESS(avsmTester.ReadAttribute(CameraAvStreamManagement::Attributes::FeatureMap::Id, featureMap));
        EXPECT_TRUE((featureMap & to_underlying(CameraAvStreamManagement::Feature::kVideo)) != 0);
        EXPECT_TRUE((featureMap & to_underlying(CameraAvStreamManagement::Feature::kAudio)) != 0);
        EXPECT_TRUE((featureMap & to_underlying(CameraAvStreamManagement::Feature::kSnapshot)) != 0);

        uint8_t maxConcurrentEncoders = 0;
        ASSERT_SUCCESS(
            avsmTester.ReadAttribute(CameraAvStreamManagement::Attributes::MaxConcurrentEncoders::Id, maxConcurrentEncoders));
        EXPECT_GE(maxConcurrentEncoders, 1U);

        VideoSensorParamsStruct sensorParams;
        ASSERT_SUCCESS(avsmTester.ReadAttribute(CameraAvStreamManagement::Attributes::VideoSensorParams::Id, sensorParams));
        EXPECT_GT(sensorParams.sensorWidth, 0U);
        EXPECT_GT(sensorParams.sensorHeight, 0U);
        EXPECT_FALSE(sensorParams.maxHDRFPS.HasValue());

        Globals::Structs::ViewportStruct::Type viewport;
        ASSERT_SUCCESS(avsmTester.ReadAttribute(CameraAvStreamManagement::Attributes::Viewport::Id, viewport));
        EXPECT_GT(viewport.x2, viewport.x1);
        EXPECT_GT(viewport.y2, viewport.y1);

        CameraAvStreamManagement::Commands::VideoStreamAllocate::Type videoAllocCmd;
        videoAllocCmd.streamUsage      = Globals::StreamUsageEnum::kLiveView;
        videoAllocCmd.videoCodec       = VideoCodecEnum::kH264;
        videoAllocCmd.minFrameRate     = 15;
        videoAllocCmd.maxFrameRate     = 30;
        videoAllocCmd.minResolution    = { 320, 240 };
        videoAllocCmd.maxResolution    = { 640, 480 };
        videoAllocCmd.minBitRate       = 500000;
        videoAllocCmd.maxBitRate       = 2000000;
        videoAllocCmd.keyFrameInterval = 1000;

        auto videoAllocResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::VideoStreamAllocate::Id, videoAllocCmd);
        ASSERT_TRUE(videoAllocResult.IsSuccess());
        ASSERT_TRUE(videoAllocResult.response.has_value());
        EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetCurrentFrameRate(), 30U);

        CameraAvStreamManagement::Commands::SnapshotStreamAllocate::Type allocCmd;
        allocCmd.imageCodec    = ImageCodecEnum::kJpeg;
        allocCmd.maxFrameRate  = 30;
        allocCmd.minResolution = { 320, 240 };
        allocCmd.maxResolution = { 640, 480 };
        allocCmd.quality       = 80;

        auto allocResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::SnapshotStreamAllocate::Id, allocCmd);
        ASSERT_TRUE(allocResult.IsSuccess());
        ASSERT_TRUE(allocResult.response.has_value());

        CameraAvStreamManagement::Commands::CaptureSnapshot::Type captureCmd;
        captureCmd.snapshotStreamID    = DataModel::MakeNullable(allocResult.response->snapshotStreamID);
        captureCmd.requestedResolution = { 320, 240 };

        auto captureResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::CaptureSnapshot::Id, captureCmd);
        ASSERT_TRUE(captureResult.IsSuccess());
        ASSERT_TRUE(captureResult.response.has_value());
        EXPECT_EQ(captureResult.response->imageCodec, ImageCodecEnum::kJpeg);
        EXPECT_EQ(captureResult.response->resolution.width, 320U);
        EXPECT_EQ(captureResult.response->resolution.height, 240U);
        ASSERT_GE(captureResult.response->data.size(), 256U);
        EXPECT_EQ(captureResult.response->data[0], 0xFF);
        EXPECT_EQ(captureResult.response->data[1], 0xD8);
        EXPECT_EQ(captureResult.response->data[captureResult.response->data.size() - 2], 0xFF);
        EXPECT_EQ(captureResult.response->data[captureResult.response->data.size() - 1], 0xD9);

        // Consecutive captures visibly advance the moving marker in the test pattern.
        std::vector<uint8_t> firstSnapshot(captureResult.response->data.begin(), captureResult.response->data.end());
        auto secondCapture = avsmTester.Invoke(CameraAvStreamManagement::Commands::CaptureSnapshot::Id, captureCmd);
        ASSERT_TRUE(secondCapture.IsSuccess());
        ASSERT_TRUE(secondCapture.response.has_value());
        EXPECT_NE(firstSnapshot,
                  std::vector<uint8_t>(secondCapture.response->data.begin(), secondCapture.response->data.end()));

        // SolicitOffer exercises DefaultWebRTCTransportProviderDelegate with SimulatedPeerConnectionFactory.
        ClusterTester webrtcTester(camera.WebRTCTransportProviderCluster());
        WebRTCTransportProvider::Attributes::CurrentSessions::TypeInfo::DecodableType sessions;
        ASSERT_SUCCESS(webrtcTester.ReadAttribute(WebRTCTransportProvider::Attributes::CurrentSessions::Id, sessions));
        auto iter = sessions.begin();
        EXPECT_FALSE(iter.Next());
        EXPECT_SUCCESS(iter.GetStatus());

        WebRTCTransportProvider::Commands::SolicitOffer::Type solicitCmd;
        solicitCmd.streamUsage           = Globals::StreamUsageEnum::kLiveView;
        solicitCmd.originatingEndpointID = 1;
        solicitCmd.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(videoAllocResult.response->videoStreamID));

        auto solicitResult = webrtcTester.Invoke(WebRTCTransportProvider::Commands::SolicitOffer::Id, solicitCmd);
        ASSERT_TRUE(solicitResult.IsSuccess());
        ASSERT_TRUE(solicitResult.response.has_value());
        EXPECT_EQ(camera.WebRTCTransportProviderCluster().GetCurrentSessions().size(), 1U);
        const auto & allocatedVideos = camera.CameraAVStreamManagementCluster().GetAllocatedVideoStreams();
        ASSERT_FALSE(allocatedVideos.empty());
        EXPECT_EQ(allocatedVideos[0].referenceCount, 1U);

        WebRTCTransportProvider::Commands::EndSession::Type endCmd;
        endCmd.webRTCSessionID = solicitResult.response->webRTCSessionID;
        endCmd.reason          = Globals::WebRTCEndReasonEnum::kUserHangup;
        EXPECT_TRUE(webrtcTester.Invoke(WebRTCTransportProvider::Commands::EndSession::Id, endCmd).IsSuccess());
        EXPECT_TRUE(camera.WebRTCTransportProviderCluster().GetCurrentSessions().empty());
        EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetAllocatedVideoStreams()[0].referenceCount, 0U);

        CameraAvStreamManagement::Commands::VideoStreamDeallocate::Type videoDeallocCmd;
        videoDeallocCmd.videoStreamID = videoAllocResult.response->videoStreamID;
        EXPECT_TRUE(avsmTester.Invoke(CameraAvStreamManagement::Commands::VideoStreamDeallocate::Id, videoDeallocCmd).IsSuccess());
        EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetCurrentFrameRate(), 0U);
    }

    camera.Unregister(mProvider);
    EXPECT_SUCCESS(mProvider.Shutdown());
}

TEST_F(TestCamera, SimulatedPeerConnectionEmitsOfferAndAnswerAsynchronously)
{
    class RecordingEvents : public WebRTC::PeerConnection::Events
    {
    public:
        void OnLocalDescription(WebRTC::SdpType type, CharSpan sdp) override
        {
            lastType = type;
            lastSdp.assign(sdp.data(), sdp.size());
        }
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override { connected = true; }
        void OnClosed() override { closed = true; }

        std::optional<WebRTC::SdpType> lastType;
        std::string lastSdp;
        bool connected = false;
        bool closed    = false;
    };

    SimulatedPeerConnectionFactory factory(mTimerDelegate);
    const uint16_t videoIds[] = { 1 };
    const uint16_t audioIds[] = { 2 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId      = 7;
    cfg.videoStreamIds = Span<const uint16_t>(videoIds);
    cfg.audioStreamIds = Span<const uint16_t>(audioIds);

    RecordingEvents offerEvents;
    std::unique_ptr<WebRTC::PeerConnection> offerPeer;
    ASSERT_SUCCESS(factory.Create(cfg, offerEvents, offerPeer));
    ASSERT_NE(offerPeer, nullptr);
    ASSERT_SUCCESS(offerPeer->CreateOffer());
    EXPECT_FALSE(offerEvents.lastType.has_value());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(offerEvents.lastType, std::make_optional(WebRTC::SdpType::kOffer));
    EXPECT_NE(offerEvents.lastSdp.find("m=video"), std::string::npos);
    EXPECT_NE(offerEvents.lastSdp.find("m=audio"), std::string::npos);

    RecordingEvents answerEvents;
    std::unique_ptr<WebRTC::PeerConnection> answerPeer;
    ASSERT_SUCCESS(factory.Create(cfg, answerEvents, answerPeer));
    ASSERT_NE(answerPeer, nullptr);
    ASSERT_SUCCESS(answerPeer->SetRemoteDescription(WebRTC::SdpType::kOffer,
                                                    CharSpan(offerEvents.lastSdp.data(), offerEvents.lastSdp.size())));
    ASSERT_SUCCESS(answerPeer->CreateAnswer());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(answerEvents.lastType, std::make_optional(WebRTC::SdpType::kAnswer));
    EXPECT_TRUE(answerEvents.connected);

    ASSERT_SUCCESS(offerPeer->SetRemoteDescription(WebRTC::SdpType::kAnswer,
                                                   CharSpan(answerEvents.lastSdp.data(), answerEvents.lastSdp.size())));
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_TRUE(offerEvents.connected);

    offerPeer->Close();
    answerPeer->Close();
}

TEST_F(TestCamera, SimulatedPeerConnectionRfcComplianceAndReOffer)
{
    class RecordingEvents : public WebRTC::PeerConnection::Events
    {
    public:
        void OnLocalDescription(WebRTC::SdpType type, CharSpan sdp) override
        {
            lastType = type;
            lastSdp.assign(sdp.data(), sdp.size());
        }
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override { ++connectedCount; }
        void OnClosed() override { ++closedCount; }

        std::optional<WebRTC::SdpType> lastType;
        std::string lastSdp;
        uint32_t connectedCount = 0;
        uint32_t closedCount    = 0;
    };

    SimulatedPeerConnectionFactory factory(mTimerDelegate);
    const uint16_t videoIds[] = { 1 };
    const uint16_t audioIds[] = { 2 };
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId      = 11;
    cfg.videoStreamIds = Span<const uint16_t>(videoIds);
    cfg.audioStreamIds = Span<const uint16_t>(audioIds);

    RecordingEvents events;
    std::unique_ptr<WebRTC::PeerConnection> peer;
    ASSERT_SUCCESS(factory.Create(cfg, events, peer));

    // RFC 8843: all m-sections in an offer share a single BUNDLE ice-ufrag.
    ASSERT_SUCCESS(peer->CreateOffer());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(events.lastType, std::make_optional(WebRTC::SdpType::kOffer));
    EXPECT_NE(events.lastSdp.find("a=group:BUNDLE 0 1"), std::string::npos);
    const std::string firstOffer = events.lastSdp;
    const size_t firstUfrag      = firstOffer.find("a=ice-ufrag:");
    ASSERT_NE(firstUfrag, std::string::npos);
    const size_t firstUfragEnd  = firstOffer.find("\r\n", firstUfrag);
    const std::string ufragLine = firstOffer.substr(firstUfrag, firstUfragEnd - firstUfrag);
    const size_t secondUfrag    = firstOffer.find("a=ice-ufrag:", firstUfragEnd);
    ASSERT_NE(secondUfrag, std::string::npos);
    const size_t secondUfragEnd = firstOffer.find("\r\n", secondUfrag);
    EXPECT_EQ(firstOffer.substr(secondUfrag, secondUfragEnd - secondUfrag), ufragLine);

    // Re-offer increments o= session version.
    ASSERT_SUCCESS(peer->CreateOffer());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_NE(firstOffer.find("o=- 100011 2 "), std::string::npos);
    EXPECT_NE(events.lastSdp.find("o=- 100011 3 "), std::string::npos);

    // RFC 3264: audio-first remote offer with an unsupported application section preserves m-line order
    // and rejects the unsupported section with port 0.
    constexpr CharSpan kRemoteOffer =
        "v=0\r\n"
        "o=- 1 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=mid:a0\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "a=mid:d1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=mid:v2\r\n"
        "a=rtpmap:96 H264/90000\r\n"_span;

    ASSERT_SUCCESS(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kRemoteOffer));
    ASSERT_SUCCESS(peer->CreateAnswer());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    ASSERT_EQ(events.lastType, std::make_optional(WebRTC::SdpType::kAnswer));
    const size_t audioPos = events.lastSdp.find("m=audio 9 ");
    const size_t appPos   = events.lastSdp.find("m=application 0 UDP/DTLS/SCTP webrtc-datachannel\r\n");
    const size_t videoPos = events.lastSdp.find("m=video 9 ");
    ASSERT_NE(audioPos, std::string::npos);
    ASSERT_NE(appPos, std::string::npos);
    ASSERT_NE(videoPos, std::string::npos);
    EXPECT_LT(audioPos, appPos);
    EXPECT_LT(appPos, videoPos);
    EXPECT_NE(events.lastSdp.find("a=group:BUNDLE a0 v2"), std::string::npos);
    EXPECT_EQ(events.connectedCount, 1U);

    // Subsequent renegotiation answer does not re-emit OnConnected().
    ASSERT_SUCCESS(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kRemoteOffer));
    ASSERT_SUCCESS(peer->CreateAnswer());
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(events.connectedCount, 1U);

    // Close() cancels pending timers and rejects subsequent operations.
    ASSERT_SUCCESS(peer->CreateOffer());
    peer->Close();
    const std::string sdpBeforeClose = events.lastSdp;
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(events.lastSdp, sdpBeforeClose);
    EXPECT_EQ(peer->CreateOffer(), CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(peer->CreateAnswer(), CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(peer->SetRemoteDescription(WebRTC::SdpType::kOffer, kRemoteOffer), CHIP_ERROR_INCORRECT_STATE);
    WebRTC::IceCandidate dummyCand;
    dummyCand.candidate = "candidate:1 1 UDP 1 127.0.0.1 9 typ host"_span;
    EXPECT_EQ(peer->AddRemoteCandidate(dummyCand), CHIP_ERROR_INCORRECT_STATE);
}

TEST_F(TestCamera, SimulatedPeerConnectionReEntrantAnswerDefersOnConnectedToNextTick)
{
    std::unique_ptr<WebRTC::PeerConnection> peer;
    uint32_t connectedCount = 0;

    class ReEntrantEvents : public WebRTC::PeerConnection::Events
    {
    public:
        ReEntrantEvents(std::unique_ptr<WebRTC::PeerConnection> & peerRef, uint32_t & connCount) :
            mPeer(peerRef), mConnectedCount(connCount)
        {}
        void OnLocalDescription(WebRTC::SdpType type, CharSpan) override
        {
            if (type == WebRTC::SdpType::kOffer)
            {
                EXPECT_SUCCESS(mPeer->SetRemoteDescription(WebRTC::SdpType::kAnswer, "v=0\r\n"_span));
            }
        }
        void OnLocalCandidate(const WebRTC::IceCandidate &) override {}
        void OnConnected() override { ++mConnectedCount; }
        void OnClosed() override {}

    private:
        std::unique_ptr<WebRTC::PeerConnection> & mPeer;
        uint32_t & mConnectedCount;
    };

    SimulatedPeerConnectionFactory factory(mTimerDelegate);
    ReEntrantEvents events(peer, connectedCount);
    WebRTC::PeerConnectionFactory::SessionConfig cfg;
    cfg.sessionId = 19;
    ASSERT_SUCCESS(factory.Create(cfg, events, peer));
    ASSERT_SUCCESS(peer->CreateOffer());

    // First tick delivers kOffer and queues kAnswer's OnConnected() for the next timer tick.
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(connectedCount, 0U);

    // Second tick delivers OnConnected().
    mTimerDelegate.AdvanceClock(System::Clock::kZero);
    EXPECT_EQ(connectedCount, 1U);
    peer->Close();
}

TEST_F(TestCamera, ConfigFromMapsSnapshotFieldsPixelRateAndAudioSpans)
{
    CameraMediaCapabilities caps;
    caps.maxConcurrentEncoders = 2;
    caps.video                 = CameraMediaCapabilities::Video{
                        .sensorWidth              = 1280,
                        .sensorHeight             = 720,
                        .minWidth                 = 320,
                        .minHeight                = 240,
                        .maxFps                   = 24,
                        .minBitRate               = 200000,
                        .maxBitRate               = 3000000,
                        .keyFrameIntervalMs       = 2000,
                        .rateDistortionMinBitRate = 350000,
    };
    caps.audio = CameraMediaCapabilities::Audio{
        .sampleRate = 12000,
        .bitRate    = 24000,
        .channels   = 1,
        .bitDepth   = 32,
    };
    caps.snapshot = CameraMediaCapabilities::Snapshot{
        .minWidth                = 320,
        .minHeight               = 240,
        .maxWidth                = 1280,
        .maxHeight               = 720,
        .maxFps                  = 10,
        .quality                 = 85,
        .requiresEncodedPixels   = true,
        .requiresHardwareEncoder = false,
    };
    caps.maxEncodedPixelRate = 1234567;

    const Camera::Config camCfg = Camera::ConfigFrom(caps);
    ASSERT_EQ(camCfg.availableVideoStreams.size(), 2U);
    EXPECT_EQ(camCfg.availableVideoStreams[0].videoStreamID, 1U);
    EXPECT_EQ(camCfg.availableVideoStreams[1].videoStreamID, 2U);
    ASSERT_EQ(camCfg.snapshotCapabilities.size(), 2U);
    EXPECT_EQ(camCfg.snapshotCapabilities[0].resolution.width, 1280U);
    EXPECT_EQ(camCfg.snapshotCapabilities[0].resolution.height, 720U);
    EXPECT_EQ(camCfg.snapshotCapabilities[1].resolution.width, 320U);
    EXPECT_EQ(camCfg.snapshotCapabilities[1].resolution.height, 240U);
    EXPECT_TRUE(camCfg.snapshotCapabilities[0].requiresEncodedPixels);
    ASSERT_TRUE(camCfg.snapshotCapabilities[0].requiresHardwareEncoder.HasValue());
    EXPECT_FALSE(camCfg.snapshotCapabilities[0].requiresHardwareEncoder.Value());
    EXPECT_EQ(camCfg.maxEncodedPixelRate, 1234567U);
    ASSERT_EQ(camCfg.rateDistortionTradeOffPoints.size(), 1U);
    EXPECT_EQ(camCfg.rateDistortionTradeOffPoints[0].minBitRate, 350000U);
    ASSERT_EQ(camCfg.availableAudioStreams.size(), 1U);
    EXPECT_EQ(camCfg.availableAudioStreams[0].sampleRate, 12000U);
    EXPECT_EQ(camCfg.availableAudioStreams[0].bitDepth, 32U);

    const SnapshotCamera::Config snapCfg = SnapshotCamera::ConfigFrom(caps);
    ASSERT_EQ(snapCfg.snapshotCapabilities.size(), 2U);
    EXPECT_TRUE(snapCfg.snapshotCapabilities[0].requiresEncodedPixels);
    ASSERT_TRUE(snapCfg.snapshotCapabilities[0].requiresHardwareEncoder.HasValue());
    EXPECT_FALSE(snapCfg.snapshotCapabilities[0].requiresHardwareEncoder.Value());
    EXPECT_EQ(snapCfg.maxEncodedPixelRate, 1234567U);

    // Software-encoded snapshot-only camera (maxConcurrentEncoders == 0, requiresEncodedPixels == true)
    // must still compute a non-zero maxEncodedPixelRate when not explicitly overridden.
    CameraMediaCapabilities swSnapCaps;
    swSnapCaps.maxConcurrentEncoders = 0;
    swSnapCaps.snapshot              = CameraMediaCapabilities::Snapshot{
                     .minWidth                = 320,
                     .minHeight               = 240,
                     .maxWidth                = 640,
                     .maxHeight               = 480,
                     .maxFps                  = 15,
                     .quality                 = 80,
                     .requiresEncodedPixels   = true,
                     .requiresHardwareEncoder = false,
    };
    const SnapshotCamera::Config swSnapCfg = SnapshotCamera::ConfigFrom(swSnapCaps);
    EXPECT_EQ(swSnapCfg.maxEncodedPixelRate, static_cast<uint32_t>(640U * 480U * 15U));
}

TEST_F(TestCamera, SnapshotCameraValidationRegistrationAndReregistration)
{
    SnapshotCamera::Config withVideo = LoggingSnapshotCamera::DefaultConfig();
    withVideo.features.Set(CameraAvStreamManagement::Feature::kVideo);
    LoggingSnapshotCamera invalidSnapshotCamera(withVideo);
    EXPECT_EQ(invalidSnapshotCamera.Register(kSnapshotCameraEndpoint, mProvider), CHIP_ERROR_INVALID_ARGUMENT);

    SnapshotCamera::Config missingSnapshot = LoggingSnapshotCamera::DefaultConfig();
    missingSnapshot.features.Clear(CameraAvStreamManagement::Feature::kSnapshot);
    LoggingSnapshotCamera missingSnapshotCamera(missingSnapshot);
    EXPECT_EQ(missingSnapshotCamera.Register(kSnapshotCameraEndpoint, mProvider), CHIP_ERROR_INVALID_ARGUMENT);

    SnapshotCamera::Config emptyCaps = LoggingSnapshotCamera::DefaultConfig();
    emptyCaps.snapshotCapabilities.clear();
    LoggingSnapshotCamera emptyCapsCamera(emptyCaps);
    EXPECT_EQ(emptyCapsCamera.Register(kSnapshotCameraEndpoint, mProvider), CHIP_ERROR_INVALID_ARGUMENT);

    LoggingSnapshotCamera snapshotCamera;
    ASSERT_SUCCESS(snapshotCamera.Register(kSnapshotCameraEndpoint, mProvider));
    EXPECT_EQ(snapshotCamera.GetEndpointId(), kSnapshotCameraEndpoint);
    EXPECT_EQ(snapshotCamera.Register(kSecondCameraEndpoint, mProvider), CHIP_ERROR_INCORRECT_STATE);
    ASSERT_SUCCESS(mProvider.Startup(mContext.ImContext()));

    ReadOnlyBufferBuilder<DataModel::DeviceTypeEntry> deviceTypes;
    ASSERT_SUCCESS(mProvider.DeviceTypes(kSnapshotCameraEndpoint, deviceTypes));
    auto deviceTypeList = deviceTypes.TakeBuffer();
    ASSERT_EQ(deviceTypeList.size(), 1U);
    EXPECT_EQ(deviceTypeList[0].deviceTypeId, Device::Type::kSnapshotCamera.deviceTypeId);
    EXPECT_EQ(deviceTypeList[0].deviceTypeRevision, Device::Type::kSnapshotCamera.deviceTypeRevision);

    ReadOnlyBufferBuilder<DataModel::ServerClusterEntry> serverClusters;
    ASSERT_SUCCESS(mProvider.ServerClusters(kSnapshotCameraEndpoint, serverClusters));
    auto serverClusterList = serverClusters.TakeBuffer();
    auto hasServerCluster  = [&](ClusterId id) {
        return std::any_of(serverClusterList.begin(), serverClusterList.end(),
                           [id](const DataModel::ServerClusterEntry & entry) { return entry.clusterId == id; });
    };
    EXPECT_TRUE(hasServerCluster(Descriptor::Id));
    EXPECT_TRUE(hasServerCluster(CameraAvStreamManagement::Id));
    EXPECT_FALSE(hasServerCluster(WebRTCTransportProvider::Id));

    ReadOnlyBufferBuilder<ClusterId> clientClusters;
    ASSERT_SUCCESS(mProvider.ClientClusters(kSnapshotCameraEndpoint, clientClusters));
    EXPECT_TRUE(clientClusters.TakeBuffer().empty());

    ClusterTester avsmTester(snapshotCamera.CameraAVStreamManagementCluster());
    CameraAvStreamManagement::Attributes::FeatureMap::TypeInfo::DecodableType featureMap = 0;
    ASSERT_SUCCESS(avsmTester.ReadAttribute(CameraAvStreamManagement::Attributes::FeatureMap::Id, featureMap));
    EXPECT_TRUE((featureMap & to_underlying(CameraAvStreamManagement::Feature::kSnapshot)) != 0);
    EXPECT_EQ(featureMap & to_underlying(CameraAvStreamManagement::Feature::kVideo), 0U);
    EXPECT_EQ(featureMap & to_underlying(CameraAvStreamManagement::Feature::kAudio), 0U);

    CameraAvStreamManagement::Commands::SnapshotStreamAllocate::Type allocCmd;
    allocCmd.imageCodec    = ImageCodecEnum::kJpeg;
    allocCmd.maxFrameRate  = 30;
    allocCmd.minResolution = { 320, 240 };
    allocCmd.maxResolution = { 640, 480 };
    allocCmd.quality       = 80;

    auto allocResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::SnapshotStreamAllocate::Id, allocCmd);
    ASSERT_TRUE(allocResult.IsSuccess());

    CameraAvStreamManagement::Commands::CaptureSnapshot::Type captureCmd;
    captureCmd.snapshotStreamID.SetNull();
    captureCmd.requestedResolution = { 320, 240 };

    auto captureResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::CaptureSnapshot::Id, captureCmd);
    ASSERT_TRUE(captureResult.IsSuccess());
    ASSERT_TRUE(captureResult.response.has_value());
    EXPECT_EQ(captureResult.response->imageCodec, ImageCodecEnum::kJpeg);
    EXPECT_EQ(captureResult.response->resolution.width, 320U);
    EXPECT_EQ(captureResult.response->resolution.height, 240U);
    ASSERT_GE(captureResult.response->data.size(), 256U);
    EXPECT_EQ(captureResult.response->data[0], 0xFF);
    EXPECT_EQ(captureResult.response->data[1], 0xD8);
    EXPECT_EQ(captureResult.response->data[captureResult.response->data.size() - 2], 0xFF);
    EXPECT_EQ(captureResult.response->data[captureResult.response->data.size() - 1], 0xD9);

    snapshotCamera.Unregister(mProvider);
    EXPECT_EQ(snapshotCamera.GetEndpointId(), kInvalidEndpointId);
    EXPECT_SUCCESS(mProvider.Shutdown());

    // Re-registration after clean teardown succeeds.
    ASSERT_SUCCESS(snapshotCamera.Register(kSecondCameraEndpoint, mProvider));
    EXPECT_EQ(snapshotCamera.GetEndpointId(), kSecondCameraEndpoint);
    snapshotCamera.Unregister(mProvider);
}

TEST_F(TestCamera, CameraDoubleRegisterAndShutdownBeforeUnregister)
{
    class NoOpPeerConnection : public WebRTC::PeerConnection
    {
    public:
        CHIP_ERROR CreateOffer() override { return CHIP_NO_ERROR; }
        CHIP_ERROR CreateAnswer() override { return CHIP_NO_ERROR; }
        CHIP_ERROR SetRemoteDescription(WebRTC::SdpType, CharSpan) override { return CHIP_NO_ERROR; }
        CHIP_ERROR AddRemoteCandidate(const WebRTC::IceCandidate &) override { return CHIP_NO_ERROR; }
        void Close() override { closed = true; }
        bool closed = false;
    };

    class NoOpPeerConnectionFactory : public WebRTC::PeerConnectionFactory
    {
    public:
        CHIP_ERROR Create(const SessionConfig &, WebRTC::PeerConnection::Events &,
                          std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection) override
        {
            outPeerConnection = std::make_unique<NoOpPeerConnection>();
            return CHIP_NO_ERROR;
        }
    };

    LoggingCameraMediaController mediaController("TestShutdownCam", LoggingCameraMediaController::Mode::kFull);
    NoOpPeerConnectionFactory peerFactory;
    Camera camera(
        Camera::Context{
            .mediaController       = mediaController,
            .peerConnectionFactory = peerFactory,
            .fabricTable           = mFabricFixture.GetFabricTable(),
            .caseSessionManager    = mCaseSessionManager,
            .timerDelegate         = mTimerDelegate,
        },
        LoggingCamera::DefaultConfig());

    ASSERT_SUCCESS(camera.Register(kCameraEndpoint, mProvider));
    EXPECT_EQ(camera.Register(kSecondCameraEndpoint, mProvider), CHIP_ERROR_INCORRECT_STATE);
    ASSERT_SUCCESS(mProvider.Startup(mContext.ImContext()));

    // Allocate a video stream and create an active WebRTC session so Shutdown() exercises non-empty session teardown.
    ClusterTester avsmTester(camera.CameraAVStreamManagementCluster());
    CameraAvStreamManagement::Commands::VideoStreamAllocate::Type videoAllocCmd;
    videoAllocCmd.streamUsage      = Globals::StreamUsageEnum::kLiveView;
    videoAllocCmd.videoCodec       = VideoCodecEnum::kH264;
    videoAllocCmd.minFrameRate     = 1;
    videoAllocCmd.maxFrameRate     = 30;
    videoAllocCmd.minResolution    = { 320, 240 };
    videoAllocCmd.maxResolution    = { 640, 480 };
    videoAllocCmd.minBitRate       = 100000;
    videoAllocCmd.maxBitRate       = 2000000;
    videoAllocCmd.keyFrameInterval = 2000;
    auto videoAllocRes             = avsmTester.Invoke(CameraAvStreamManagement::Commands::VideoStreamAllocate::Id, videoAllocCmd);
    ASSERT_TRUE(videoAllocRes.IsSuccess());
    ASSERT_TRUE(videoAllocRes.response.has_value());
    EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetCurrentFrameRate(), 30U);

    ClusterTester webrtcTester(camera.WebRTCTransportProviderCluster());
    WebRTCTransportProvider::Commands::SolicitOffer::Type solicitCmd;
    solicitCmd.streamUsage           = Globals::StreamUsageEnum::kLiveView;
    solicitCmd.originatingEndpointID = 1;
    solicitCmd.videoStreamID.SetValue(DataModel::Nullable<uint16_t>(videoAllocRes.response->videoStreamID));
    ASSERT_TRUE(webrtcTester.Invoke(WebRTCTransportProvider::Commands::SolicitOffer::Id, solicitCmd).IsSuccess());
    ASSERT_EQ(camera.WebRTCTransportProviderCluster().GetCurrentSessions().size(), 1U);

    // Provider shutdown before Camera::Unregister must not crash while tearing down the active session and stopping streams.
    EXPECT_SUCCESS(mProvider.Shutdown());
    camera.Unregister(mProvider);
    EXPECT_EQ(camera.GetEndpointId(), kInvalidEndpointId);
    EXPECT_EQ(mediaController.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(0));

    // Re-registering on a fresh endpoint must observe CurrentFrameRate == 0 (no stale FPS leaked from prior endpoint).
    ASSERT_SUCCESS(camera.Register(kSecondCameraEndpoint, mProvider));
    ASSERT_SUCCESS(mProvider.Startup(mContext.ImContext()));
    EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetCurrentFrameRate(), 0U);
    camera.Unregister(mProvider);
    EXPECT_SUCCESS(mProvider.Shutdown());
}

} // namespace
