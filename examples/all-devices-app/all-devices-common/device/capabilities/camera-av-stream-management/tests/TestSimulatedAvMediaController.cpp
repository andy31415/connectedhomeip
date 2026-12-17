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
#include <pw_unit_test/framework.h>

#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvMediaController.h>
#include <lib/support/tests/ExtraPwTestMacros.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters::CameraAvStreamManagement;

class RecordingMediaSink : public MediaFrameSink
{
public:
    void OnVideoFrame(const EncodedVideoFrame & frame) override
    {
        std::lock_guard<std::mutex> lock(mMutex);
        ++mVideoFrames;
        mLastVideoPtsMs = frame.ptsMs;
        if (frame.isKeyframe)
        {
            ++mKeyframes;
        }
        const bool hasStartCode = frame.data.size() >= 4 && frame.data[0] == 0x00 && frame.data[1] == 0x00 &&
            (frame.data[2] == 0x01 || (frame.data[2] == 0x00 && frame.data[3] == 0x01));
        if (!hasStartCode)
        {
            ++mInvalidAnnexBFrames;
        }
        mCv.notify_all();
    }

    void OnAudioFrame(const EncodedAudioFrame & frame) override
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!frame.data.empty())
        {
            ++mAudioFrames;
            mAudioPtsMs.push_back(frame.ptsMs);
        }
        mCv.notify_all();
    }

    bool WaitForFrames(uint32_t minVideo, uint32_t minKeyframes, uint32_t minAudio, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        return mCv.wait_for(lock, timeout, [&]() {
            return mVideoFrames >= minVideo && mKeyframes >= minKeyframes && mAudioFrames >= minAudio;
        });
    }

    bool WaitForKeyframes(uint32_t minKeyframes, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        return mCv.wait_for(lock, timeout, [&]() { return mKeyframes >= minKeyframes; });
    }

    uint32_t VideoFrames() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mVideoFrames;
    }

    uint32_t LastVideoPtsMs() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mLastVideoPtsMs;
    }

    uint32_t InvalidAnnexBFrames() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mInvalidAnnexBFrames;
    }

    uint32_t Keyframes() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mKeyframes;
    }

    std::vector<uint32_t> AudioPtsHistory() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mAudioPtsMs;
    }

private:
    mutable std::mutex mMutex;
    std::condition_variable mCv;
    uint32_t mVideoFrames         = 0;
    uint32_t mLastVideoPtsMs      = 0;
    uint32_t mInvalidAnnexBFrames = 0;
    uint32_t mKeyframes           = 0;
    uint32_t mAudioFrames         = 0;
    std::vector<uint32_t> mAudioPtsMs;
};

void ExpectValidJpeg(const ImageSnapshot & snap, uint16_t expectedWidth, uint16_t expectedHeight)
{
    EXPECT_EQ(snap.imageCodec, ImageCodecEnum::kJpeg);
    EXPECT_EQ(snap.imageRes.width, expectedWidth);
    EXPECT_EQ(snap.imageRes.height, expectedHeight);
    ASSERT_GE(snap.data.size(), 256U);
    EXPECT_EQ(snap.data[0], 0xFF);
    EXPECT_EQ(snap.data[1], 0xD8);
    EXPECT_EQ(snap.data[snap.data.size() - 2], 0xFF);
    EXPECT_EQ(snap.data[snap.data.size() - 1], 0xD9);
}

TEST(TestSimulatedAvMediaController, DeliversH264OpusAndSnapshots)
{
    SimulatedAvMediaController controller;
    RecordingMediaSink sink;
    controller.AddMediaSink(&sink);

    ImageSnapshot snap1;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, snap1));
    ExpectValidJpeg(snap1, 320, 240);

    ImageSnapshot snap2;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, snap2));
    ExpectValidJpeg(snap2, 320, 240);
    EXPECT_NE(snap1.data, snap2.data);

    VideoStreamStruct videoStream;
    videoStream.videoStreamID = 1;
    videoStream.maxResolution = { 640, 480 };
    videoStream.maxFrameRate  = 15;
    ASSERT_SUCCESS(controller.StartVideoStream(videoStream));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(15));

    AudioStreamStruct audioStream;
    audioStream.audioStreamID = 1;
    audioStream.sampleRate    = 48000;
    audioStream.channelCount  = 1;
    ASSERT_SUCCESS(controller.StartAudioStream(audioStream));

    EXPECT_TRUE(sink.WaitForFrames(/* minVideo = */ 3, /* minKeyframes = */ 1, /* minAudio = */ 3, std::chrono::seconds(2)));
    EXPECT_EQ(sink.InvalidAnnexBFrames(), 0U);

    const uint32_t keysBefore = sink.Keyframes();
    controller.RequestKeyframe(1);
    EXPECT_TRUE(sink.WaitForKeyframes(keysBefore + 1, std::chrono::seconds(2)));

    // Privacy mode switches snapshots to dark frames and emits a black privacy IDR frame.
    controller.OnPrivacyModeChanged(PrivacyState{ .softLivestreamPrivacyModeEnabled = true });
    ImageSnapshot privSnap;
    ASSERT_SUCCESS(controller.CaptureSnapshot(std::nullopt, { 320, 240 }, privSnap));
    ExpectValidJpeg(privSnap, 320, 240);
    EXPECT_NE(privSnap.data, snap1.data);

    controller.RemoveMediaSink(&sink);
    ASSERT_SUCCESS(controller.StopAudioStream(1));
    ASSERT_SUCCESS(controller.StopVideoStream(1));
    EXPECT_EQ(controller.GetActiveVideoFrameRate(), std::make_optional<uint16_t>(0));

    // Audio-disabled mode omits audio capabilities and rejects audio stream start/stop.
    SimulatedAvMediaController noAudio(SimulatedAvMediaController::Options{ .enableAudio = false });
    EXPECT_FALSE(noAudio.GetCapabilities().audio.has_value());
    EXPECT_EQ(noAudio.StartAudioStream(audioStream), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    EXPECT_EQ(noAudio.StopAudioStream(1), CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
}

TEST(TestSimulatedAvMediaController, PreservesMonotonicPtsAndLogicalAudioPacing)
{
    SimulatedAvMediaController controller;
    const CameraMediaCapabilities caps = controller.GetCapabilities();
    ASSERT_TRUE(caps.audio.has_value());
    // TC_AVSM_2_5 requests AudioStreamAllocate with bitRate=30000.
    EXPECT_GE(caps.audio->bitRate, 30000U);

    RecordingMediaSink sink;
    controller.AddMediaSink(&sink);

    VideoStreamStruct videoStream;
    videoStream.videoStreamID = 1;
    videoStream.maxResolution = { 640, 480 };
    videoStream.maxFrameRate  = 15;
    ASSERT_SUCCESS(controller.StartVideoStream(videoStream));
    ASSERT_TRUE(sink.WaitForFrames(/* minVideo = */ 2, /* minKeyframes = */ 1, /* minAudio = */ 0, std::chrono::seconds(2)));
    const uint32_t ptsBeforeStop    = sink.LastVideoPtsMs();
    const uint32_t framesBeforeStop = sink.VideoFrames();

    ASSERT_SUCCESS(controller.StopVideoStream(1));
    ASSERT_SUCCESS(controller.StartVideoStream(videoStream));
    ASSERT_TRUE(sink.WaitForFrames(framesBeforeStop + 1, /* minKeyframes = */ 2, /* minAudio = */ 0, std::chrono::seconds(2)));
    EXPECT_GT(sink.LastVideoPtsMs(), ptsBeforeStop);

    // Rapid RequestKeyframe() calls must not collapse the 20 ms audio pacing interval.
    AudioStreamStruct audioStream;
    audioStream.audioStreamID = 1;
    audioStream.sampleRate    = 48000;
    audioStream.channelCount  = 1;
    ASSERT_SUCCESS(controller.StartAudioStream(audioStream));
    ASSERT_TRUE(sink.WaitForFrames(framesBeforeStop + 1, /* minKeyframes = */ 2, /* minAudio = */ 2, std::chrono::seconds(2)));

    for (int i = 0; i < 5; ++i)
    {
        controller.RequestKeyframe(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(sink.WaitForFrames(framesBeforeStop + 1, /* minKeyframes = */ 3, /* minAudio = */ 6, std::chrono::seconds(2)));

    const std::vector<uint32_t> audioPts = sink.AudioPtsHistory();
    ASSERT_GE(audioPts.size(), 6U);
    for (size_t i = 1; i < audioPts.size(); ++i)
    {
        EXPECT_GE(audioPts[i] - audioPts[i - 1], 20U);
    }

    controller.RemoveMediaSink(&sink);
    ASSERT_SUCCESS(controller.StopAudioStream(1));
    ASSERT_SUCCESS(controller.StopVideoStream(1));
}

} // namespace
