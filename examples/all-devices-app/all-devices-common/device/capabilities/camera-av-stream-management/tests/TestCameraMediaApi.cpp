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

#include <device/capabilities/camera-av-stream-management/MediaFrameDispatcher.h>
#include <device/capabilities/camera-av-stream-management/SnapshotCapabilityConfig.h>
#include <device/capabilities/camera-av-stream-management/impl/LoggingCameraMediaController.h>
#include <device/capabilities/camera-av-stream-management/impl/TestPatternJpeg.h>
#include <lib/support/tests/ExtraPwTestMacros.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters::CameraAvStreamManagement;

TEST(TestCameraMediaApi, TestPatternJpegClampingSof0MarkersAndEntropyByteStuffing)
{
    auto verifyJpeg = [](const ImageSnapshot & snap, uint16_t expectedW, uint16_t expectedH) {
        EXPECT_EQ(snap.imageCodec, ImageCodecEnum::kJpeg);
        EXPECT_EQ(snap.imageRes.width, expectedW);
        EXPECT_EQ(snap.imageRes.height, expectedH);
        ASSERT_GE(snap.data.size(), 128U);
        EXPECT_EQ(snap.data[0], 0xFF);
        EXPECT_EQ(snap.data[1], 0xD8);
        EXPECT_EQ(snap.data[snap.data.size() - 2], 0xFF);
        EXPECT_EQ(snap.data[snap.data.size() - 1], 0xD9);

        // Locate SOF0 (0xFF 0xC0) and SOS (0xFF 0xDA) segments and verify byte stuffing in entropy scan.
        size_t pos   = 2;
        bool sawSof0 = false;
        bool sawSos  = false;
        while (pos + 4 <= snap.data.size() - 2)
        {
            ASSERT_EQ(snap.data[pos], 0xFF);
            const uint8_t marker = snap.data[pos + 1];
            const uint16_t segLen =
                static_cast<uint16_t>((static_cast<uint16_t>(snap.data[pos + 2]) << 8) | snap.data[pos + 3]);
            ASSERT_GE(segLen, 2U);
            ASSERT_LE(pos + 2 + segLen, snap.data.size() - 2);
            if (marker == 0xC0)
            {
                ASSERT_GE(segLen, 9U);
                const uint16_t sofH =
                    static_cast<uint16_t>((static_cast<uint16_t>(snap.data[pos + 5]) << 8) | snap.data[pos + 6]);
                const uint16_t sofW =
                    static_cast<uint16_t>((static_cast<uint16_t>(snap.data[pos + 7]) << 8) | snap.data[pos + 8]);
                EXPECT_EQ(sofW, expectedW);
                EXPECT_EQ(sofH, expectedH);
                sawSof0 = true;
            }
            pos += 2 + segLen;
            if (marker == 0xDA)
            {
                sawSos = true;
                break;
            }
        }
        EXPECT_TRUE(sawSof0);
        EXPECT_TRUE(sawSos);
        for (size_t i = pos; i + 1 < snap.data.size() - 2; ++i)
        {
            if (snap.data[i] == 0xFF)
            {
                EXPECT_EQ(snap.data[i + 1], 0x00);
                ++i;
            }
        }
    };

    ImageSnapshot snap;
    snap.imageCodec = ImageCodecEnum::kJpeg;
    snap.imageRes   = GenerateTestPatternJpeg(0, 0, /* frameIndex = */ 0, snap.data, /* privacyBlack = */ false);
    verifyJpeg(snap, 320, 240);

    snap.imageRes = GenerateTestPatternJpeg(16, 16, /* frameIndex = */ 1, snap.data, /* privacyBlack = */ false);
    verifyJpeg(snap, 64, 64);

    snap.imageRes = GenerateTestPatternJpeg(100, 100, /* frameIndex = */ std::numeric_limits<uint32_t>::max(), snap.data,
                                            /* privacyBlack = */ false);
    verifyJpeg(snap, 96, 96);

    snap.imageRes = GenerateTestPatternJpeg(4000, 3000, /* frameIndex = */ 2, snap.data, /* privacyBlack = */ false);
    verifyJpeg(snap, 1280, 720);

    ImageSnapshot privSnap;
    privSnap.imageCodec = ImageCodecEnum::kJpeg;
    privSnap.imageRes   = GenerateTestPatternJpeg(320, 240, /* frameIndex = */ 3, privSnap.data, /* privacyBlack = */ true);
    verifyJpeg(privSnap, 320, 240);
}

TEST(TestCameraMediaApi, MediaFrameDispatcherFansOutDeduplicatesAndBlocksRemoveSink)
{
    MediaFrameDispatcher dispatcher;
    EXPECT_FALSE(dispatcher.HasSinks());

    std::mutex mu;
    std::condition_variable cv;
    bool inCallback      = false;
    bool removeStarted   = false;
    bool releaseCallback = false;

    class BlockingSink : public MediaFrameSink
    {
    public:
        BlockingSink(std::mutex & m, std::condition_variable & c, bool & inCb, bool & releaseCb) :
            mMutex(m), mCv(c), mInCb(inCb), mReleaseCb(releaseCb)
        {}
        void OnVideoFrame(const EncodedVideoFrame &) override
        {
            ++videoCount;
            std::unique_lock<std::mutex> lock(mMutex);
            mInCb = true;
            mCv.notify_all();
            mCv.wait(lock, [this]() { return mReleaseCb; });
        }
        void OnAudioFrame(const EncodedAudioFrame &) override { ++audioCount; }
        std::atomic<uint32_t> videoCount{ 0 };
        std::atomic<uint32_t> audioCount{ 0 };

    private:
        std::mutex & mMutex;
        std::condition_variable & mCv;
        bool & mInCb;
        bool & mReleaseCb;
    };

    BlockingSink sink(mu, cv, inCallback, releaseCallback);
    dispatcher.AddSink(nullptr);
    EXPECT_FALSE(dispatcher.HasSinks());
    dispatcher.AddSink(&sink);
    dispatcher.AddSink(&sink);
    EXPECT_TRUE(dispatcher.HasSinks());

    const uint8_t kByte[] = { 0x01 };
    dispatcher.DispatchAudio(EncodedAudioFrame{ .streamId = 1, .ptsMs = 1, .data = ByteSpan(kByte) });
    EXPECT_EQ(sink.audioCount.load(), 1U);

    // Concurrent RemoveSink() must block until the in-flight OnVideoFrame() returns.
    std::thread producer([&]() {
        dispatcher.DispatchVideo(EncodedVideoFrame{ .streamId = 1, .ptsMs = 2, .data = ByteSpan(kByte), .isKeyframe = true });
    });

    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return inCallback; }));
    }

    std::atomic<bool> removeFinished{ false };
    std::thread remover([&]() {
        {
            std::lock_guard<std::mutex> lock(mu);
            removeStarted = true;
        }
        cv.notify_all();
        dispatcher.RemoveSink(&sink);
        removeFinished.store(true, std::memory_order_release);
    });

    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return removeStarted; }));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(removeFinished.load(std::memory_order_acquire));

    {
        std::lock_guard<std::mutex> lock(mu);
        releaseCallback = true;
    }
    cv.notify_all();

    producer.join();
    remover.join();
    EXPECT_TRUE(removeFinished.load(std::memory_order_acquire));
    EXPECT_FALSE(dispatcher.HasSinks());
    EXPECT_EQ(sink.videoCount.load(), 1U);
}

TEST(TestCameraMediaApi, LoggingCameraMediaControllerTracksMultipleVideoStreams)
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

TEST(TestCameraMediaApi, AppendSnapshotCapabilitiesMapsRangeAndHardwareFlags)
{
    CameraMediaCapabilities::Snapshot snap;
    snap.minWidth                = 320;
    snap.minHeight               = 240;
    snap.maxWidth                = 640;
    snap.maxHeight               = 480;
    snap.maxFps                  = 15;
    snap.quality                 = 85;
    snap.requiresEncodedPixels   = true;
    snap.requiresHardwareEncoder = true;

    std::vector<SnapshotCapabilitiesStruct> caps;
    std::vector<SnapshotStreamStruct> streams;
    AppendSnapshotCapabilities(snap, caps, streams);

    ASSERT_EQ(caps.size(), 2U);
    EXPECT_EQ(caps[0].resolution.width, 640U);
    EXPECT_EQ(caps[0].resolution.height, 480U);
    EXPECT_TRUE(caps[0].requiresEncodedPixels);
    ASSERT_TRUE(caps[0].requiresHardwareEncoder.HasValue());
    EXPECT_TRUE(caps[0].requiresHardwareEncoder.Value());
    EXPECT_EQ(caps[1].resolution.width, 320U);
    EXPECT_EQ(caps[1].resolution.height, 240U);

    ASSERT_EQ(streams.size(), 1U);
    EXPECT_EQ(streams[0].snapshotStreamID, 1U);
    EXPECT_EQ(streams[0].quality, 85U);
    EXPECT_TRUE(streams[0].encodedPixels);
    EXPECT_TRUE(streams[0].hardwareEncoder);
}

} // namespace
