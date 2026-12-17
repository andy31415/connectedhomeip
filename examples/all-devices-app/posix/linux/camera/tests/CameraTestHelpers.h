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
#pragma once

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementTypes.h>
#include <device/capabilities/camera-av-stream-management/MediaFrameSource.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <platform/KeyValueStoreManager.h>
#include <pw_unit_test/framework.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unistd.h>

namespace chip::app::Testing {

class RecordingMediaSink : public MediaFrameSink
{
public:
    void OnVideoFrame(const EncodedVideoFrame & frame) override
    {
        std::lock_guard<std::mutex> lock(mMutex);
        ++mVideoFrames;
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

private:
    mutable std::mutex mMutex;
    std::condition_variable mCv;
    uint32_t mVideoFrames         = 0;
    uint32_t mInvalidAnnexBFrames = 0;
    uint32_t mKeyframes           = 0;
    uint32_t mAudioFrames         = 0;
};

inline void ExpectValidJpeg(const Clusters::CameraAvStreamManagement::ImageSnapshot & snap, uint16_t expectedWidth,
                            uint16_t expectedHeight)
{
    EXPECT_EQ(snap.imageCodec, Clusters::CameraAvStreamManagement::ImageCodecEnum::kJpeg);
    EXPECT_EQ(snap.imageRes.width, expectedWidth);
    EXPECT_EQ(snap.imageRes.height, expectedHeight);
    ASSERT_GE(snap.data.size(), 256U);
    EXPECT_EQ(snap.data[0], 0xFF);
    EXPECT_EQ(snap.data[1], 0xD8);
    EXPECT_EQ(snap.data[snap.data.size() - 2], 0xFF);
    EXPECT_EQ(snap.data[snap.data.size() - 1], 0xD9);
}

class LinuxCameraTestFixture : public ::testing::Test
{
public:
    static void SetUpTestSuite()
    {
        ASSERT_SUCCESS(chip::Platform::MemoryInit());
        char kvsTemplate[] = "/tmp/test_linux_camera_kvs_XXXXXX";
        int fd             = mkstemp(kvsTemplate);
        ASSERT_GE(fd, 0);
        close(fd);
        sKvsPath = kvsTemplate;
        ASSERT_SUCCESS(DeviceLayer::PersistedStorage::KeyValueStoreMgrImpl().Init(sKvsPath.c_str()));
    }

    static void TearDownTestSuite()
    {
        if (!sKvsPath.empty())
        {
            unlink(sKvsPath.c_str());
            sKvsPath.clear();
        }
        chip::Platform::MemoryShutdown();
    }

private:
    inline static std::string sKvsPath;
};

} // namespace chip::app::Testing
