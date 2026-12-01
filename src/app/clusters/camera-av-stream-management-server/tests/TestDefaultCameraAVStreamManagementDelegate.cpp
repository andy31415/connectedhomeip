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

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <app/clusters/camera-av-stream-management-server/CameraMediaController.h>
#include <app/clusters/camera-av-stream-management-server/DefaultCameraAVStreamManagementDelegate.h>
#include <app/server-cluster/testing/ClusterTester.h>
#include <clusters/CameraAvStreamManagement/Attributes.h>
#include <clusters/CameraAvStreamManagement/Commands.h>
#include <lib/core/CHIPError.h>

#include <array>
#include <optional>
#include <vector>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using namespace chip::Testing;
using namespace chip::Protocols::InteractionModel;

constexpr EndpointId kTestEndpointId = 1;

class FakeCameraMediaController : public CameraMediaController
{
public:
    CHIP_ERROR StartVideoStream(const VideoStreamStruct & stream) override
    {
        ReturnErrorOnFailure(startVideoResult);
        startedVideoStreams.push_back(stream);
        activeVideoFrameRate = stream.maxFrameRate;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR StopVideoStream(uint16_t streamId) override
    {
        ReturnErrorOnFailure(stopVideoResult);
        stoppedVideoStreamIds.push_back(streamId);
        activeVideoFrameRate = 0;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR StartAudioStream(const AudioStreamStruct & stream) override
    {
        ReturnErrorOnFailure(startAudioResult);
        startedAudioStreams.push_back(stream);
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR StopAudioStream(uint16_t streamId) override
    {
        ReturnErrorOnFailure(stopAudioResult);
        stoppedAudioStreamIds.push_back(streamId);
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR StartSnapshotStream(const SnapshotStreamStruct & stream) override
    {
        attemptedSnapshotStarts.push_back(stream);
        if (failNextStartSnapshotCount > 0)
        {
            --failNextStartSnapshotCount;
            return CHIP_ERROR_INTERNAL;
        }
        ReturnErrorOnFailure(startSnapshotResult);
        startedSnapshotStreams.push_back(stream);
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR StopSnapshotStream(uint16_t streamId) override
    {
        ReturnErrorOnFailure(stopSnapshotResult);
        stoppedSnapshotStreamIds.push_back(streamId);
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                               ImageSnapshot & outSnapshot) override
    {
        capturedStreamIds.push_back(streamId);
        ReturnErrorOnFailure(captureSnapshotResult);
        outSnapshot.imageCodec = ImageCodecEnum::kJpeg;
        outSnapshot.imageRes   = resolution;
        outSnapshot.data       = { 0xFF, 0xD8, 0xFF, 0xD9 };
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR OnVideoStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                     std::optional<bool> osdEnabled) override
    {
        modifiedVideoStreams.push_back({ streamId, watermarkEnabled, osdEnabled });
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR OnSnapshotStreamModified(uint16_t streamId, std::optional<bool> watermarkEnabled,
                                        std::optional<bool> osdEnabled) override
    {
        modifiedSnapshotStreams.push_back({ streamId, watermarkEnabled, osdEnabled });
        return CHIP_NO_ERROR;
    }

    void OnPrivacyModeChanged(const PrivacyState & privacy) override { privacyUpdates.push_back(privacy); }

    std::optional<uint16_t> GetActiveVideoFrameRate() const override { return activeVideoFrameRate; }

    void OnAttributeChanged(AttributeId attributeId) override { changedAttributes.push_back(attributeId); }

    struct StreamModifyRecord
    {
        uint16_t streamId;
        std::optional<bool> watermarkEnabled;
        std::optional<bool> osdEnabled;
    };

    CHIP_ERROR startVideoResult      = CHIP_NO_ERROR;
    CHIP_ERROR stopVideoResult       = CHIP_NO_ERROR;
    CHIP_ERROR startAudioResult      = CHIP_NO_ERROR;
    CHIP_ERROR stopAudioResult       = CHIP_NO_ERROR;
    CHIP_ERROR startSnapshotResult   = CHIP_NO_ERROR;
    CHIP_ERROR stopSnapshotResult    = CHIP_NO_ERROR;
    CHIP_ERROR captureSnapshotResult = CHIP_NO_ERROR;
    int failNextStartSnapshotCount   = 0;

    std::optional<uint16_t> activeVideoFrameRate = 0;

    std::vector<VideoStreamStruct> startedVideoStreams;
    std::vector<uint16_t> stoppedVideoStreamIds;
    std::vector<AudioStreamStruct> startedAudioStreams;
    std::vector<uint16_t> stoppedAudioStreamIds;
    std::vector<SnapshotStreamStruct> attemptedSnapshotStarts;
    std::vector<SnapshotStreamStruct> startedSnapshotStreams;
    std::vector<uint16_t> stoppedSnapshotStreamIds;
    std::vector<std::optional<uint16_t>> capturedStreamIds;
    std::vector<StreamModifyRecord> modifiedVideoStreams;
    std::vector<StreamModifyRecord> modifiedSnapshotStreams;
    std::vector<PrivacyState> privacyUpdates;
    std::vector<AttributeId> changedAttributes;
};

class RecordingPrivacyObserver : public PrivacyObserver
{
public:
    void OnSoftLivestreamPrivacyModeChanged(bool enabled) override
    {
        softLivestreamCount++;
        lastSoftLivestream = enabled;
    }
    void OnSoftRecordingPrivacyModeChanged(bool enabled) override
    {
        softRecordingCount++;
        lastSoftRecording = enabled;
    }
    void OnHardPrivacyModeChanged(bool enabled) override
    {
        hardPrivacyCount++;
        lastHardPrivacy = enabled;
    }

    int softLivestreamCount = 0;
    bool lastSoftLivestream = false;
    int softRecordingCount  = 0;
    bool lastSoftRecording  = false;
    int hardPrivacyCount    = 0;
    bool lastHardPrivacy    = false;
};

DefaultCameraAVStreamManagementDelegate::Config MakeDelegateConfig(PrivacyObserver * observer = nullptr)
{
    DefaultCameraAVStreamManagementDelegate::Config config;
    config.availableVideoStreams = {
        { 1,
          StreamUsageEnum::kLiveView,
          VideoCodecEnum::kH264,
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
        { 1, StreamUsageEnum::kLiveView, AudioCodecEnum::kOpus, 2, 48000, 64000, 24, 0 },
    };
    config.availableSnapshotStreams = {
        { 1,
          ImageCodecEnum::kJpeg,
          30,
          { 320, 240 },
          { 1280, 720 },
          90,
          0,
          false,
          false,
          MakeOptional(false),
          MakeOptional(false) },
    };
    config.privacyObserver = observer;
    return config;
}

CameraAVStreamManagementCluster::InitArguments MakeClusterArgs(CameraAVStreamManagementDelegate & delegate)
{
    static std::array<AudioCodecEnum, 1> audioCodecs = { AudioCodecEnum::kOpus };
    static std::array<uint32_t, 1> sampleRates       = { 48000 };
    static std::array<uint8_t, 1> bitDepths          = { 24 };
    static AudioCapabilitiesStruct audioCaps         = { 2, Span<AudioCodecEnum>(audioCodecs), Span<uint32_t>(sampleRates),
                                                         Span<uint8_t>(bitDepths) };

    return CameraAVStreamManagementCluster::InitArguments{
        .delegate                     = delegate,
        .endpointId                   = kTestEndpointId,
        .features                     = BitFlags<Feature>(Feature::kVideo, Feature::kAudio, Feature::kSnapshot, Feature::kPrivacy),
        .optionalAttrs                = BitFlags<OptionalAttribute>(OptionalAttribute::kHardPrivacyModeOn),
        .maxConcurrentEncoders        = 2,
        .maxEncodedPixelRate          = 1280 * 720 * 60,
        .videoSensorParams            = { 1280, 720, 60, Optional<uint16_t>() },
        .minViewPort                  = { 320, 240 },
        .rateDistortionTradeOffPoints = { { VideoCodecEnum::kH264, { 640, 480 }, 500000 } },
        .maxContentBufferSize         = 4096,
        .microphoneCapabilities       = audioCaps,
        .spkrCapabilities             = audioCaps,
        .snapshotCapabilities         = { { { 640, 480 }, 30, ImageCodecEnum::kJpeg, false, MakeOptional(false) } },
        .maxNetworkBandwidth          = 10000000,
        .supportedStreamUsages        = { StreamUsageEnum::kLiveView, StreamUsageEnum::kRecording },
        .streamUsagePriorities        = { StreamUsageEnum::kLiveView, StreamUsageEnum::kRecording },
        .defaultAttributeValues       = { .viewport = { 0, 0, 1280, 720 } },
    };
}

struct TestDefaultCameraAVStreamManagementDelegate : public ::testing::Test
{
    static void SetUpTestSuite() { ASSERT_SUCCESS(Platform::MemoryInit()); }
    static void TearDownTestSuite() { Platform::MemoryShutdown(); }

    TestDefaultCameraAVStreamManagementDelegate() :
        mDelegate(mMediaController, MakeDelegateConfig(&mPrivacyObserver)), mCluster(MakeClusterArgs(mDelegate)), mTester(mCluster)
    {}

    void SetUp() override { ASSERT_SUCCESS(mCluster.Startup(mTester.GetServerClusterContext())); }
    void TearDown() override { mCluster.Shutdown(ClusterShutdownType::kClusterShutdown); }

    Commands::VideoStreamAllocate::Type MakeVideoAllocReq(VideoCodecEnum codec = VideoCodecEnum::kH264)
    {
        Commands::VideoStreamAllocate::Type req;
        req.streamUsage      = StreamUsageEnum::kLiveView;
        req.videoCodec       = codec;
        req.minFrameRate     = 15;
        req.maxFrameRate     = 30;
        req.minResolution    = { 640, 480 };
        req.maxResolution    = { 1280, 720 };
        req.minBitRate       = 500000;
        req.maxBitRate       = 2000000;
        req.keyFrameInterval = 1000;
        return req;
    }

    FakeCameraMediaController mMediaController;
    RecordingPrivacyObserver mPrivacyObserver;
    DefaultCameraAVStreamManagementDelegate mDelegate;
    CameraAVStreamManagementCluster mCluster;
    ClusterTester mTester;
};

TEST_F(TestDefaultCameraAVStreamManagementDelegate, VideoAllocateReuseAndDeallocate)
{
    auto badReq = MakeVideoAllocReq(VideoCodecEnum::kHevc);
    EXPECT_EQ(mTester.Invoke(Commands::VideoStreamAllocate::Id, badReq).GetStatusCode(),
              ClusterStatusCode(Status::DynamicConstraintError));
    EXPECT_TRUE(mMediaController.startedVideoStreams.empty());
    EXPECT_EQ(mCluster.GetCurrentFrameRate(), 0u);

    auto req  = MakeVideoAllocReq();
    auto res1 = mTester.Invoke(Commands::VideoStreamAllocate::Id, req);
    ASSERT_TRUE(res1.IsSuccess());
    ASSERT_TRUE(res1.response.has_value());
    uint16_t streamId = res1.response->videoStreamID;
    EXPECT_EQ(streamId, 1u);
    EXPECT_EQ(mMediaController.startedVideoStreams.size(), 1u);
    EXPECT_EQ(mCluster.GetAllocatedVideoStreams().size(), 1u);
    EXPECT_EQ(mCluster.GetCurrentFrameRate(), 30u);

    // Reusable stream with narrower range triggers modification restart and syncs CurrentFrameRate.
    auto reuseReq          = req;
    reuseReq.maxResolution = { 640, 480 };
    reuseReq.maxFrameRate  = 24;
    auto res2              = mTester.Invoke(Commands::VideoStreamAllocate::Id, reuseReq);
    ASSERT_TRUE(res2.IsSuccess());
    ASSERT_TRUE(res2.response.has_value());
    EXPECT_EQ(res2.response->videoStreamID, streamId);
    EXPECT_EQ(mCluster.GetAllocatedVideoStreams().size(), 1u);
    EXPECT_EQ(mMediaController.stoppedVideoStreamIds.size(), 1u);
    EXPECT_EQ(mMediaController.startedVideoStreams.size(), 2u);
    EXPECT_EQ(mCluster.GetCurrentFrameRate(), 24u);

    Commands::VideoStreamDeallocate::Type deallocReq;
    deallocReq.videoStreamID = streamId;
    EXPECT_TRUE(mTester.Invoke(Commands::VideoStreamDeallocate::Id, deallocReq).IsSuccess());
    EXPECT_TRUE(mCluster.GetAllocatedVideoStreams().empty());
    EXPECT_EQ(mMediaController.stoppedVideoStreamIds.size(), 2u);
    EXPECT_EQ(mCluster.GetCurrentFrameRate(), 0u);
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, StartStreamErrorsPropagateAndDoNotCommit)
{
    mMediaController.startVideoResult = CHIP_ERROR_INTERNAL;
    auto vRes                         = mTester.Invoke(Commands::VideoStreamAllocate::Id, MakeVideoAllocReq());
    EXPECT_EQ(vRes.GetStatusCode(), ClusterStatusCode(Status::Failure));
    EXPECT_TRUE(mCluster.GetAllocatedVideoStreams().empty());

    mMediaController.startAudioResult = CHIP_ERROR_INTERNAL;
    Commands::AudioStreamAllocate::Type aReq;
    aReq.streamUsage  = StreamUsageEnum::kLiveView;
    aReq.audioCodec   = AudioCodecEnum::kOpus;
    aReq.channelCount = 1;
    aReq.sampleRate   = 48000;
    aReq.bitRate      = 32000;
    aReq.bitDepth     = 24;
    EXPECT_EQ(mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq).GetStatusCode(), ClusterStatusCode(Status::Failure));
    EXPECT_TRUE(mCluster.GetAllocatedAudioStreams().empty());

    mMediaController.startSnapshotResult = CHIP_ERROR_INTERNAL;
    Commands::SnapshotStreamAllocate::Type sReq;
    sReq.imageCodec    = ImageCodecEnum::kJpeg;
    sReq.maxFrameRate  = 30;
    sReq.minResolution = { 640, 480 };
    sReq.maxResolution = { 640, 480 };
    sReq.quality       = 80;
    EXPECT_EQ(mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq).GetStatusCode(), ClusterStatusCode(Status::Failure));
    EXPECT_TRUE(mCluster.GetAllocatedSnapshotStreams().empty());
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, SnapshotAllocateCaptureAndDeallocate)
{
    Commands::SnapshotStreamAllocate::Type sReq;
    sReq.imageCodec    = ImageCodecEnum::kJpeg;
    sReq.maxFrameRate  = 30;
    sReq.minResolution = { 640, 480 };
    sReq.maxResolution = { 640, 480 };
    sReq.quality       = 80;
    auto allocRes      = mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq);
    ASSERT_TRUE(allocRes.IsSuccess());
    ASSERT_TRUE(allocRes.response.has_value());
    uint16_t snapId = allocRes.response->snapshotStreamID;
    EXPECT_EQ(mMediaController.startedSnapshotStreams.size(), 1u);

    Commands::CaptureSnapshot::Type capReq;
    capReq.snapshotStreamID.SetNonNull(snapId);
    capReq.requestedResolution = { 640, 480 };
    auto capRes                = mTester.Invoke(Commands::CaptureSnapshot::Id, capReq);
    ASSERT_TRUE(capRes.IsSuccess());
    ASSERT_TRUE(capRes.response.has_value());
    EXPECT_EQ(capRes.response->imageCodec, ImageCodecEnum::kJpeg);
    EXPECT_EQ(capRes.response->data.size(), 4u);
    ASSERT_EQ(mMediaController.capturedStreamIds.size(), 1u);
    EXPECT_EQ(mMediaController.capturedStreamIds[0], std::make_optional(snapId));

    capReq.snapshotStreamID.SetNull();
    EXPECT_TRUE(mTester.Invoke(Commands::CaptureSnapshot::Id, capReq).IsSuccess());
    ASSERT_EQ(mMediaController.capturedStreamIds.size(), 2u);
    EXPECT_EQ(mMediaController.capturedStreamIds[1], std::nullopt);

    mMediaController.captureSnapshotResult = CHIP_ERROR_INTERNAL;
    EXPECT_EQ(mTester.Invoke(Commands::CaptureSnapshot::Id, capReq).GetStatusCode(), ClusterStatusCode(Status::Failure));

    Commands::SnapshotStreamDeallocate::Type deallocReq;
    deallocReq.snapshotStreamID = snapId;
    EXPECT_TRUE(mTester.Invoke(Commands::SnapshotStreamDeallocate::Id, deallocReq).IsSuccess());
    EXPECT_TRUE(mCluster.GetAllocatedSnapshotStreams().empty());
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, KeyFrameIntervalZeroAndAudioReuseMismatch)
{
    auto vReq             = MakeVideoAllocReq();
    vReq.keyFrameInterval = 0; // Spec-valid: no regular key-frames
    auto vRes             = mTester.Invoke(Commands::VideoStreamAllocate::Id, vReq);
    ASSERT_TRUE(vRes.IsSuccess());

    Commands::AudioStreamAllocate::Type aReq1;
    aReq1.streamUsage  = StreamUsageEnum::kLiveView;
    aReq1.audioCodec   = AudioCodecEnum::kOpus;
    aReq1.channelCount = 1;
    aReq1.sampleRate   = 48000;
    aReq1.bitRate      = 32000;
    aReq1.bitDepth     = 24;
    auto aRes1         = mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq1);
    ASSERT_TRUE(aRes1.IsSuccess());
    ASSERT_TRUE(aRes1.response.has_value());
    uint16_t audioId1 = aRes1.response->audioStreamID;

    // Identical audio params reuse the allocated stream.
    auto aResReuse = mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq1);
    ASSERT_TRUE(aResReuse.IsSuccess());
    ASSERT_TRUE(aResReuse.response.has_value());
    EXPECT_EQ(aResReuse.response->audioStreamID, audioId1);

    // Different audio channelCount must NOT reuse the 1-channel stream; with 1 slot it returns ResourceExhausted.
    auto aReq2         = aReq1;
    aReq2.channelCount = 2;
    EXPECT_EQ(mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq2).GetStatusCode(),
              ClusterStatusCode(Status::ResourceExhausted));

    // Bitrate exceeding template capability returns DynamicConstraintError.
    auto aReqTooHigh    = aReq1;
    aReqTooHigh.bitRate = 128000;
    EXPECT_EQ(mTester.Invoke(Commands::AudioStreamAllocate::Id, aReqTooHigh).GetStatusCode(),
              ClusterStatusCode(Status::DynamicConstraintError));
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, SnapshotFrameRateBoundsAndModifyNotification)
{
    // Slower than template max (15 <= 30) succeeds.
    Commands::SnapshotStreamAllocate::Type sReq;
    sReq.imageCodec    = ImageCodecEnum::kJpeg;
    sReq.maxFrameRate  = 15;
    sReq.minResolution = { 640, 480 };
    sReq.maxResolution = { 1280, 720 };
    sReq.quality       = 80;
    auto res1          = mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq);
    ASSERT_TRUE(res1.IsSuccess());
    ASSERT_TRUE(res1.response.has_value());

    // Narrowing maxResolution restarts snapshot stream in CameraMediaController.
    auto sReqNarrow          = sReq;
    sReqNarrow.maxResolution = { 640, 480 };
    auto res2                = mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReqNarrow);
    ASSERT_TRUE(res2.IsSuccess());
    ASSERT_TRUE(res2.response.has_value());
    EXPECT_EQ(res2.response->snapshotStreamID, res1.response->snapshotStreamID);
    EXPECT_EQ(mMediaController.stoppedSnapshotStreamIds.size(), 1u);
    EXPECT_EQ(mMediaController.startedSnapshotStreams.size(), 2u);

    // Requesting faster than template max fails.
    auto sReqFast         = sReq;
    sReqFast.maxFrameRate = 45;
    EXPECT_FALSE(mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReqFast).IsSuccess());

    // Direct VideoStreamModify / SnapshotStreamModify notify CameraMediaController.
    auto vRes = mTester.Invoke(Commands::VideoStreamAllocate::Id, MakeVideoAllocReq());
    ASSERT_TRUE(vRes.IsSuccess());
    ASSERT_TRUE(vRes.response.has_value());
    EXPECT_EQ(mDelegate.VideoStreamModify(vRes.response->videoStreamID, MakeOptional(true), MakeOptional(false)), Status::Success);
    ASSERT_EQ(mMediaController.modifiedVideoStreams.size(), 1u);
    EXPECT_EQ(mMediaController.modifiedVideoStreams[0].watermarkEnabled, std::make_optional(true));
    EXPECT_EQ(mMediaController.modifiedVideoStreams[0].osdEnabled, std::make_optional(false));

    EXPECT_EQ(mDelegate.SnapshotStreamModify(res1.response->snapshotStreamID, MakeOptional(false), MakeOptional(true)),
              Status::Success);
    ASSERT_EQ(mMediaController.modifiedSnapshotStreams.size(), 1u);
    EXPECT_EQ(mMediaController.modifiedSnapshotStreams[0].watermarkEnabled, std::make_optional(false));
    EXPECT_EQ(mMediaController.modifiedSnapshotStreams[0].osdEnabled, std::make_optional(true));
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, PrivacyObserverAndMediaControllerNotifications)
{
    // Startup loads persisted privacy attributes and notifies both media controller and observer.
    EXPECT_EQ(mPrivacyObserver.softLivestreamCount, 1);
    EXPECT_FALSE(mPrivacyObserver.lastSoftLivestream);
    EXPECT_EQ(mPrivacyObserver.softRecordingCount, 1);
    EXPECT_FALSE(mPrivacyObserver.lastSoftRecording);
    ASSERT_EQ(mMediaController.privacyUpdates.size(), 1u);
    EXPECT_FALSE(mMediaController.privacyUpdates.back().hardPrivacyModeOn);
    EXPECT_FALSE(mMediaController.privacyUpdates.back().softLivestreamPrivacyModeEnabled);
    EXPECT_FALSE(mMediaController.privacyUpdates.back().softRecordingPrivacyModeEnabled);

    EXPECT_TRUE(mTester.WriteAttribute(Attributes::SoftLivestreamPrivacyModeEnabled::Id, true).IsSuccess());
    EXPECT_EQ(mPrivacyObserver.softLivestreamCount, 2);
    EXPECT_TRUE(mPrivacyObserver.lastSoftLivestream);
    ASSERT_EQ(mMediaController.privacyUpdates.size(), 2u);
    EXPECT_TRUE(mMediaController.privacyUpdates.back().softLivestreamPrivacyModeEnabled);
    EXPECT_FALSE(mMediaController.privacyUpdates.back().softRecordingPrivacyModeEnabled);

    EXPECT_TRUE(mTester.WriteAttribute(Attributes::SoftRecordingPrivacyModeEnabled::Id, true).IsSuccess());
    EXPECT_EQ(mPrivacyObserver.softRecordingCount, 2);
    EXPECT_TRUE(mPrivacyObserver.lastSoftRecording);
    ASSERT_EQ(mMediaController.privacyUpdates.size(), 3u);
    EXPECT_TRUE(mMediaController.privacyUpdates.back().softLivestreamPrivacyModeEnabled);
    EXPECT_TRUE(mMediaController.privacyUpdates.back().softRecordingPrivacyModeEnabled);

    EXPECT_SUCCESS(mCluster.SetHardPrivacyModeOn(true));
    EXPECT_EQ(mPrivacyObserver.hardPrivacyCount, 2);
    EXPECT_TRUE(mPrivacyObserver.lastHardPrivacy);
    ASSERT_EQ(mMediaController.privacyUpdates.size(), 4u);
    EXPECT_TRUE(mMediaController.privacyUpdates.back().hardPrivacyModeOn);

    EXPECT_FALSE(mMediaController.changedAttributes.empty());
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, PersistentStreamsRestartOnStartup)
{
    ASSERT_TRUE(mTester.Invoke(Commands::VideoStreamAllocate::Id, MakeVideoAllocReq()).IsSuccess());

    Commands::AudioStreamAllocate::Type aReq;
    aReq.streamUsage  = StreamUsageEnum::kLiveView;
    aReq.audioCodec   = AudioCodecEnum::kOpus;
    aReq.channelCount = 1;
    aReq.sampleRate   = 48000;
    aReq.bitRate      = 32000;
    aReq.bitDepth     = 24;
    ASSERT_TRUE(mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq).IsSuccess());

    Commands::SnapshotStreamAllocate::Type sReq;
    sReq.imageCodec    = ImageCodecEnum::kJpeg;
    sReq.maxFrameRate  = 30;
    sReq.minResolution = { 640, 480 };
    sReq.maxResolution = { 640, 480 };
    sReq.quality       = 80;
    ASSERT_TRUE(mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq).IsSuccess());

    mCluster.Shutdown(ClusterShutdownType::kClusterShutdown);

    FakeCameraMediaController restartedMedia;
    DefaultCameraAVStreamManagementDelegate restartedDelegate(restartedMedia, MakeDelegateConfig());
    CameraAVStreamManagementCluster restartedCluster(MakeClusterArgs(restartedDelegate));
    ASSERT_SUCCESS(restartedCluster.Startup(mTester.GetServerClusterContext()));

    EXPECT_EQ(restartedMedia.startedVideoStreams.size(), 1u);
    EXPECT_EQ(restartedMedia.startedAudioStreams.size(), 1u);
    EXPECT_EQ(restartedMedia.startedSnapshotStreams.size(), 1u);
    EXPECT_EQ(restartedCluster.GetCurrentFrameRate(), 30u);
    // Media controller still receives privacy state on startup even when PrivacyObserver is null.
    EXPECT_EQ(restartedMedia.privacyUpdates.size(), 1u);

    restartedCluster.Shutdown(ClusterShutdownType::kClusterShutdown);
    // Restart original cluster so TearDown() shuts down cleanly.
    ASSERT_SUCCESS(mCluster.Startup(mTester.GetServerClusterContext()));
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, FailedRestoreKeepsStreamsAllocatedAndDeallocatable)
{
    auto vRes = mTester.Invoke(Commands::VideoStreamAllocate::Id, MakeVideoAllocReq());
    ASSERT_TRUE(vRes.IsSuccess());
    ASSERT_TRUE(vRes.response.has_value());
    uint16_t videoId = vRes.response->videoStreamID;

    Commands::AudioStreamAllocate::Type aReq;
    aReq.streamUsage  = StreamUsageEnum::kLiveView;
    aReq.audioCodec   = AudioCodecEnum::kOpus;
    aReq.channelCount = 1;
    aReq.sampleRate   = 48000;
    aReq.bitRate      = 32000;
    aReq.bitDepth     = 24;
    auto aRes         = mTester.Invoke(Commands::AudioStreamAllocate::Id, aReq);
    ASSERT_TRUE(aRes.IsSuccess());
    ASSERT_TRUE(aRes.response.has_value());
    uint16_t audioId = aRes.response->audioStreamID;

    Commands::SnapshotStreamAllocate::Type sReq;
    sReq.imageCodec    = ImageCodecEnum::kJpeg;
    sReq.maxFrameRate  = 30;
    sReq.minResolution = { 320, 240 };
    sReq.maxResolution = { 1280, 720 };
    sReq.quality       = 80;
    auto sRes          = mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq);
    ASSERT_TRUE(sRes.IsSuccess());
    ASSERT_TRUE(sRes.response.has_value());
    uint16_t snapshotId = sRes.response->snapshotStreamID;

    mCluster.Shutdown(ClusterShutdownType::kClusterShutdown);

    // Simulate media controller start failures on boot restore.
    FakeCameraMediaController failingMedia;
    failingMedia.startVideoResult    = CHIP_ERROR_INTERNAL;
    failingMedia.startAudioResult    = CHIP_ERROR_INTERNAL;
    failingMedia.startSnapshotResult = CHIP_ERROR_INTERNAL;
    failingMedia.stopSnapshotResult  = CHIP_ERROR_INTERNAL;
    DefaultCameraAVStreamManagementDelegate restartedDelegate(failingMedia, MakeDelegateConfig());
    CameraAVStreamManagementCluster restartedCluster(MakeClusterArgs(restartedDelegate));
    ClusterTester restartedTester(restartedCluster);
    ASSERT_SUCCESS(restartedCluster.Startup(mTester.GetServerClusterContext()));

    // Streams stay synchronized as allocated and can still be deallocated without calling Stop* on unstarted streams.
    Commands::VideoStreamDeallocate::Type vDealloc;
    vDealloc.videoStreamID = videoId;
    EXPECT_TRUE(restartedTester.Invoke(Commands::VideoStreamDeallocate::Id, vDealloc).IsSuccess());
    EXPECT_TRUE(failingMedia.stoppedVideoStreamIds.empty());

    Commands::AudioStreamDeallocate::Type aDealloc;
    aDealloc.audioStreamID = audioId;
    EXPECT_TRUE(restartedTester.Invoke(Commands::AudioStreamDeallocate::Id, aDealloc).IsSuccess());
    EXPECT_TRUE(failingMedia.stoppedAudioStreamIds.empty());

    Commands::SnapshotStreamDeallocate::Type sDealloc;
    sDealloc.snapshotStreamID = snapshotId;
    EXPECT_TRUE(restartedTester.Invoke(Commands::SnapshotStreamDeallocate::Id, sDealloc).IsSuccess());
    EXPECT_TRUE(failingMedia.stoppedSnapshotStreamIds.empty());

    restartedCluster.Shutdown(ClusterShutdownType::kClusterShutdown);
    // Restarting original cluster reloads empty persisted storage and resets mDelegate allocation flags.
    ASSERT_SUCCESS(mCluster.Startup(mTester.GetServerClusterContext()));
    auto vRealloc = mTester.Invoke(Commands::VideoStreamAllocate::Id, MakeVideoAllocReq());
    ASSERT_TRUE(vRealloc.IsSuccess());
    ASSERT_TRUE(vRealloc.response.has_value());
    EXPECT_EQ(vRealloc.response->videoStreamID, videoId);
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, SnapshotCapAndNarrowingRollbackAndStopFailure)
{
    // Allocate up to CHIP_CONFIG_MAX_NUM_CAMERA_SNAPSHOT_STREAMS distinct snapshot streams (varying quality so none reuse).
    uint16_t firstStreamId = 0;
    for (size_t i = 0; i < CHIP_CONFIG_MAX_NUM_CAMERA_SNAPSHOT_STREAMS; ++i)
    {
        Commands::SnapshotStreamAllocate::Type sReq;
        sReq.imageCodec    = ImageCodecEnum::kJpeg;
        sReq.maxFrameRate  = 30;
        sReq.minResolution = { 320, 240 };
        sReq.maxResolution = { 1280, 720 };
        sReq.quality       = static_cast<uint8_t>(10 + i);
        auto res           = mTester.Invoke(Commands::SnapshotStreamAllocate::Id, sReq);
        ASSERT_TRUE(res.IsSuccess());
        ASSERT_TRUE(res.response.has_value());
        if (i == 0)
        {
            firstStreamId = res.response->snapshotStreamID;
        }
    }

    // One more distinct snapshot stream must hit ResourceExhausted.
    Commands::SnapshotStreamAllocate::Type extraReq;
    extraReq.imageCodec    = ImageCodecEnum::kJpeg;
    extraReq.maxFrameRate  = 30;
    extraReq.minResolution = { 320, 240 };
    extraReq.maxResolution = { 1280, 720 };
    extraReq.quality       = static_cast<uint8_t>(10 + CHIP_CONFIG_MAX_NUM_CAMERA_SNAPSHOT_STREAMS);
    EXPECT_EQ(mTester.Invoke(Commands::SnapshotStreamAllocate::Id, extraReq).GetStatusCode(),
              ClusterStatusCode(Status::ResourceExhausted));

    // Snapshot narrowing restart failure stops old stream, attempts narrowed start, rolls back to {1280, 720}, and returns Failure.
    mMediaController.stoppedSnapshotStreamIds.clear();
    mMediaController.attemptedSnapshotStarts.clear();
    mMediaController.startedSnapshotStreams.clear();
    mMediaController.failNextStartSnapshotCount = 1;
    Commands::SnapshotStreamAllocate::Type narrowReq;
    narrowReq.imageCodec    = ImageCodecEnum::kJpeg;
    narrowReq.maxFrameRate  = 30;
    narrowReq.minResolution = { 320, 240 };
    narrowReq.maxResolution = { 640, 480 };
    narrowReq.quality       = 10;
    EXPECT_EQ(mTester.Invoke(Commands::SnapshotStreamAllocate::Id, narrowReq).GetStatusCode(), ClusterStatusCode(Status::Failure));
    ASSERT_EQ(mMediaController.stoppedSnapshotStreamIds.size(), 1u);
    EXPECT_EQ(mMediaController.stoppedSnapshotStreamIds[0], firstStreamId);
    ASSERT_EQ(mMediaController.attemptedSnapshotStarts.size(), 2u);
    EXPECT_EQ(mMediaController.attemptedSnapshotStarts[0].maxResolution.width, 640u);
    EXPECT_EQ(mMediaController.attemptedSnapshotStarts[1].maxResolution.width, 1280u);
    ASSERT_EQ(mMediaController.startedSnapshotStreams.size(), 1u);
    EXPECT_EQ(mMediaController.startedSnapshotStreams[0].maxResolution.width, 1280u);
    EXPECT_EQ(mCluster.GetAllocatedSnapshotStreams()[0].maxResolution.width, 1280u);

    // Stop failure keeps started snapshot stream allocated.
    mMediaController.stopSnapshotResult = CHIP_ERROR_INTERNAL;
    Commands::SnapshotStreamDeallocate::Type deallocReq;
    deallocReq.snapshotStreamID = firstStreamId;
    EXPECT_EQ(mTester.Invoke(Commands::SnapshotStreamDeallocate::Id, deallocReq).GetStatusCode(),
              ClusterStatusCode(Status::Failure));
    mMediaController.stopSnapshotResult = CHIP_NO_ERROR;
    EXPECT_TRUE(mTester.Invoke(Commands::SnapshotStreamDeallocate::Id, deallocReq).IsSuccess());
}

TEST_F(TestDefaultCameraAVStreamManagementDelegate, ValidateConfigurationRejectsInvalidDefaultBounds)
{
    FakeCameraMediaController media;
    DefaultCameraAVStreamManagementDelegate delegate(media, MakeDelegateConfig());

    auto badMicArgs                                      = MakeClusterArgs(delegate);
    badMicArgs.defaultAttributeValues.microphoneMinLevel = 50;
    badMicArgs.defaultAttributeValues.microphoneMaxLevel = 40;
    CameraAVStreamManagementCluster badMicCluster(std::move(badMicArgs));
    EXPECT_EQ(badMicCluster.Startup(mTester.GetServerClusterContext()), CHIP_ERROR_INVALID_ARGUMENT);

    auto badRotArgs = MakeClusterArgs(delegate);
    badRotArgs.features.Set(Feature::kImageControl);
    badRotArgs.optionalAttrs.Set(OptionalAttribute::kImageRotation);
    badRotArgs.defaultAttributeValues.imageRotation = 360;
    CameraAVStreamManagementCluster badRotCluster(std::move(badRotArgs));
    EXPECT_EQ(badRotCluster.Startup(mTester.GetServerClusterContext()), CHIP_ERROR_INVALID_ARGUMENT);
}

} // namespace
