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
        captureCmd.requestedResolution = { 640, 480 };

        auto captureResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::CaptureSnapshot::Id, captureCmd);
        ASSERT_TRUE(captureResult.IsSuccess());
        ASSERT_TRUE(captureResult.response.has_value());
        EXPECT_EQ(captureResult.response->imageCodec, ImageCodecEnum::kJpeg);
        ASSERT_GE(captureResult.response->data.size(), 2U);
        EXPECT_EQ(captureResult.response->data[0], 0xFF);
        EXPECT_EQ(captureResult.response->data[1], 0xD8);

        // SolicitOffer exercises DefaultWebRTCTransportProviderDelegate and fails cleanly at NullPeerConnectionFactory.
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
        EXPECT_EQ(solicitResult.GetStatusCode(), Protocols::InteractionModel::ClusterStatusCode(Status::Failure));
        EXPECT_TRUE(camera.WebRTCTransportProviderCluster().GetCurrentSessions().empty());
        const auto & allocatedVideos = camera.CameraAVStreamManagementCluster().GetAllocatedVideoStreams();
        ASSERT_FALSE(allocatedVideos.empty());
        EXPECT_EQ(allocatedVideos[0].referenceCount, 0U);

        CameraAvStreamManagement::Commands::VideoStreamDeallocate::Type videoDeallocCmd;
        videoDeallocCmd.videoStreamID = videoAllocResult.response->videoStreamID;
        EXPECT_TRUE(avsmTester.Invoke(CameraAvStreamManagement::Commands::VideoStreamDeallocate::Id, videoDeallocCmd).IsSuccess());
        EXPECT_EQ(camera.CameraAVStreamManagementCluster().GetCurrentFrameRate(), 0U);
    }

    camera.Unregister(mProvider);
    EXPECT_SUCCESS(mProvider.Shutdown());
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
    captureCmd.requestedResolution = { 640, 480 };

    auto captureResult = avsmTester.Invoke(CameraAvStreamManagement::Commands::CaptureSnapshot::Id, captureCmd);
    ASSERT_TRUE(captureResult.IsSuccess());
    ASSERT_TRUE(captureResult.response.has_value());
    EXPECT_EQ(captureResult.response->imageCodec, ImageCodecEnum::kJpeg);
    ASSERT_GE(captureResult.response->data.size(), 2U);
    EXPECT_EQ(captureResult.response->data[0], 0xFF);
    EXPECT_EQ(captureResult.response->data[1], 0xD8);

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
            .isUtcTimeNull         = []() { return false; },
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

TEST_F(TestCamera, LoggingCameraMediaControllerTracksMultipleVideoStreams)
{
    LoggingCameraMediaController controller("TestCam", LoggingCameraMediaController::Mode::kFull);
    VideoStreamStruct s1;
    s1.videoStreamID = 1;
    s1.maxFrameRate  = 15;
    VideoStreamStruct s2;
    s2.videoStreamID = 2;
    s2.maxFrameRate  = 30;

    ASSERT_SUCCESS(controller.StartVideoStream(s1));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(15));

    ASSERT_SUCCESS(controller.StartVideoStream(s2));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(30));

    ASSERT_SUCCESS(controller.StopVideoStream(2));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(15));

    ASSERT_SUCCESS(controller.StopVideoStream(1));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(0));

    LoggingCameraMediaController snapOnly("SnapOnly", LoggingCameraMediaController::Mode::kSnapshotOnly);
    AudioStreamStruct audioStream;
    audioStream.audioStreamID = 1;
    EXPECT_EQ(snapOnly.StartVideoStream(s1), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(snapOnly.StopVideoStream(1), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(snapOnly.StartAudioStream(audioStream), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(snapOnly.StopAudioStream(1), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(snapOnly.OnVideoStreamModified(1, std::make_optional(true), std::nullopt), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(snapOnly.GetActiveVideoFrameRate(), std::nullopt);
}

} // namespace
