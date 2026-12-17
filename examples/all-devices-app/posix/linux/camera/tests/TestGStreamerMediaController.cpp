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

#include <GStreamerMediaController.h>
#include <LinuxCameraMediaController.h>
#include <LinuxCameraOptions.h>
#include <PlatformOptions.h>
#include <lib/support/CHIPArgParser.hpp>
#include <lib/support/logging/CHIPLogging.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <chrono>
#include <vector>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using chip::app::Testing::ExpectValidJpeg;
using chip::app::Testing::LinuxCameraTestFixture;
using chip::app::Testing::RecordingMediaSink;

using TestGStreamerMediaController = LinuxCameraTestFixture;

bool ParseOptions(std::initializer_list<const char *> args)
{
    ResetLinuxCameraOptions();
    chip::ArgParser::OptionSet * optionSets[] = { GetPlatformOptions(), nullptr };
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (const char * arg : args)
    {
        argv.push_back(const_cast<char *>(arg));
    }
    argv.push_back(nullptr);
    return chip::ArgParser::ParseArgs(argv[0], static_cast<int>(args.size()), argv.data(), optionSets);
}

TEST_F(TestGStreamerMediaController, ParsesGStreamerCliSources)
{
    EXPECT_TRUE(ParseOptions({ "all-devices-app", "--camera-source", "test", "--camera-audio-source", "test" }));
    EXPECT_EQ(GetLinuxCameraOptions().videoSource, "test");
    EXPECT_EQ(GetLinuxCameraOptions().audioSource, "test");

    EXPECT_TRUE(ParseOptions({ "all-devices-app", "--camera-source", "/dev/video0", "--camera-audio-source", "pulse" }));
    EXPECT_EQ(GetLinuxCameraOptions().videoSource, "/dev/video0");
    EXPECT_EQ(GetLinuxCameraOptions().audioSource, "pulse");

    EXPECT_FALSE(ParseOptions({ "all-devices-app", "--camera-source", "/dev/" }));
    ResetLinuxCameraOptions();
}

TEST_F(TestGStreamerMediaController, FactoryRespectsTestSourceAndExplicitMissingDeviceFails)
{
    if (!GStreamerMediaController::HasRequiredPlugins(/* requireAudio = */ true))
    {
        ChipLogProgress(AppServer, "Skipping GStreamer factory test: required GStreamer runtime plugins are not installed");
        return;
    }

    LinuxCameraOptions testOpts;
    testOpts.videoSource = "test";
    testOpts.audioSource = "test";

    auto media = CreateLinuxCameraMediaController(testOpts);
    ASSERT_NE(media, nullptr);

    ImageSnapshot snap;
    ASSERT_SUCCESS(media->CaptureSnapshot(std::nullopt, { 320, 240 }, snap));
    ExpectValidJpeg(snap, 320, 240);

    // Explicit V4L2 device path must not silently fall back to videotestsrc when the device is unavailable.
    GStreamerMediaController::Options missingOpts;
    missingOpts.videoSource = "/dev/nonexistent-matter-camera-device";
    missingOpts.audioSource = "none";
    GStreamerMediaController missingController(missingOpts);
    EXPECT_TRUE(missingController.IsUsingV4l2());

    ImageSnapshot missingSnap;
    EXPECT_NE(missingController.CaptureSnapshot(std::nullopt, { 320, 240 }, missingSnap), CHIP_NO_ERROR);

    VideoStreamStruct videoStream;
    videoStream.videoStreamID    = 1;
    videoStream.maxFrameRate     = 15;
    videoStream.maxResolution    = { 320, 240 };
    videoStream.maxBitRate       = 400000;
    videoStream.keyFrameInterval = 1000;
    EXPECT_NE(missingController.StartVideoStream(videoStream), CHIP_NO_ERROR);
}

TEST_F(TestGStreamerMediaController, SimulatedPipelineProducesH264OpusAndLiveTeeSnapshots)
{
    if (!GStreamerMediaController::HasRequiredPlugins(/* requireAudio = */ true))
    {
        ChipLogProgress(AppServer, "Skipping GStreamer pipeline test: required GStreamer runtime plugins are not installed");
        return;
    }

    GStreamerMediaController::Options opts;
    opts.videoSource = "test";
    opts.audioSource = "test";
    GStreamerMediaController controller(opts);

    EXPECT_FALSE(controller.IsUsingV4l2());

    // One-shot snapshot while no video stream is active.
    ImageSnapshot idleSnap;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, idleSnap));
    ExpectValidJpeg(idleSnap, 320, 240);

    RecordingMediaSink sink;
    controller.AddMediaSink(&sink);

    VideoStreamStruct videoStream;
    videoStream.videoStreamID        = 1;
    videoStream.maxFrameRate         = 15;
    videoStream.maxResolution        = { 320, 240 };
    videoStream.maxBitRate           = 400000;
    videoStream.keyFrameInterval     = 1000;
    videoStream.watermarkEnabled     = MakeOptional(false);
    videoStream.OSDEnabled           = MakeOptional(false);

    AudioStreamStruct audioStream;
    audioStream.audioStreamID = 2;
    audioStream.sampleRate    = 48000;
    audioStream.channelCount  = 1;
    audioStream.bitRate       = 32000;

    ASSERT_SUCCESS(controller.StartVideoStream(videoStream));
    ASSERT_SUCCESS(controller.StartAudioStream(audioStream));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::optional<uint16_t>(15));

    EXPECT_TRUE(sink.WaitForFrames(/* minVideo = */ 3, /* minKeyframes = */ 1, /* minAudio = */ 3, std::chrono::seconds(5)));
    EXPECT_EQ(sink.InvalidAnnexBFrames(), 0U);

    // Live-tee snapshot scaled from the running 320x240 stream.
    ImageSnapshot liveSnap;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 480, 360 }, liveSnap));
    ExpectValidJpeg(liveSnap, 480, 360);

    // Requesting a keyframe produces an additional IDR frame.
    const uint32_t keyframesBefore = sink.Keyframes();
    controller.RequestKeyframe(videoStream.videoStreamID);
    EXPECT_TRUE(sink.WaitForKeyframes(keyframesBefore + 1, std::chrono::seconds(5)));

    // Privacy mode toggles cleanly and still produces valid JPEG snapshots via the blackout path.
    PrivacyState privacyOn;
    privacyOn.hardPrivacyModeOn = true;
    controller.OnPrivacyModeChanged(privacyOn);

    ImageSnapshot privacySnap;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, privacySnap));
    ExpectValidJpeg(privacySnap, 320, 240);

    controller.OnPrivacyModeChanged(PrivacyState{});

    ImageSnapshot afterPrivacySnap;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, afterPrivacySnap));
    ExpectValidJpeg(afterPrivacySnap, 320, 240);

    EXPECT_SUCCESS(controller.StopVideoStream(videoStream.videoStreamID));
    EXPECT_SUCCESS(controller.StopAudioStream(audioStream.audioStreamID));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::optional<uint16_t>(0));

    controller.RemoveMediaSink(&sink);
}

} // namespace
