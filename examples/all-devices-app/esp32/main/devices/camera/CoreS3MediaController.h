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

#include "Esp32PeerConnection.h"
#include "sdkconfig.h"

#include <app/clusters/camera-av-stream-management-server/CameraMediaController.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lib/core/CHIPError.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace chip::app {

/**
 * @brief M5Stack CoreS3 camera capture and software H.264 / JPEG media controller.
 *
 * Captures 320x240 YUYV frames from the onboard GC0308 sensor via V4L2,
 * encodes Annex-B H.264 video for active WebRTC sinks on a dedicated PSRAM-backed
 * FreeRTOS task, and encodes JPEG frames on demand for CaptureSnapshot.
 */
class CoreS3MediaController : public Clusters::CameraAvStreamManagement::CameraMediaController, public Esp32VideoSource
{
public:
    static constexpr uint16_t kVideoWidth    = 320;
    static constexpr uint16_t kVideoHeight   = 240;
    static constexpr size_t kYuyvFrameBytes  = static_cast<size_t>(kVideoWidth) * kVideoHeight * 2;
    static constexpr uint16_t kSensorFps     = 20;
    static constexpr uint16_t kTargetFps     = CONFIG_ALL_DEVICES_CAMERA_FPS;
    static constexpr uint32_t kTargetBitrate = CONFIG_ALL_DEVICES_CAMERA_BITRATE_BPS;

    CoreS3MediaController() = default;
    ~CoreS3MediaController() override;

    // Esp32VideoSource
    void AddVideoSink(Esp32VideoFrameSink * sink) override;
    void RemoveVideoSink(Esp32VideoFrameSink * sink) override;
    void RequestKeyframe() override;
    uint16_t GetVideoWidth() const override { return kVideoWidth; }
    uint16_t GetVideoHeight() const override { return kVideoHeight; }
    uint16_t GetActiveVideoFps() const override { return mActiveVideoFps.load(std::memory_order_acquire); }

    // CameraMediaController (called on the Matter thread)
    CHIP_ERROR StartVideoStream(const Clusters::CameraAvStreamManagement::VideoStreamStruct & stream) override;
    CHIP_ERROR StopVideoStream(uint16_t streamId) override;
    CHIP_ERROR StartAudioStream(const Clusters::CameraAvStreamManagement::AudioStreamStruct & stream) override;
    CHIP_ERROR StopAudioStream(uint16_t streamId) override;
    CHIP_ERROR StartSnapshotStream(const Clusters::CameraAvStreamManagement::SnapshotStreamStruct & stream) override;
    CHIP_ERROR StopSnapshotStream(uint16_t streamId) override;
    CHIP_ERROR CaptureSnapshot(std::optional<uint16_t> streamId,
                               const Clusters::CameraAvStreamManagement::VideoResolutionStruct & resolution,
                               Clusters::CameraAvStreamManagement::ImageSnapshot & outSnapshot) override;
    void OnPrivacyModeChanged(const Clusters::CameraAvStreamManagement::PrivacyState & privacy) override;
    std::optional<uint16_t> GetActiveVideoFrameRate() const override;

private:
    struct ActiveSnapshotStream
    {
        uint16_t id     = 0;
        uint8_t quality = CONFIG_ALL_DEVICES_CAMERA_JPEG_QUALITY;
    };

    CHIP_ERROR EnsureCaptureStartedLocked();
    void StopCaptureTaskLocked();
    CHIP_ERROR CaptureSingleYuyvFrame(uint8_t * destBuf, size_t destSize);
    CHIP_ERROR EnsureCameraBspStartedLocked();
    void DispatchVideoFrame(uint32_t ptsMs, const uint8_t * data, size_t size, bool isKeyframe);
    uint8_t ResolveSnapshotQuality(std::optional<uint16_t> streamId);

    static void CaptureTaskEntry(void * arg);
    void RunCaptureLoop();

    std::atomic<bool> mPrivacyBlocked{ false };
    std::atomic<bool> mKeyframeRequested{ true };

    // Active video encoder parameters updated on Matter thread and read by capture task.
    std::atomic<uint16_t> mActiveVideoFps{ kTargetFps };
    std::atomic<uint16_t> mCurrentFrameRate{ 0 };
    std::atomic<uint8_t> mConfigFps{ static_cast<uint8_t>(kTargetFps) };
    std::atomic<uint8_t> mConfigGop{ 32 };
    std::atomic<uint32_t> mConfigBitrate{ kTargetBitrate };
    std::atomic<bool> mConfigDirty{ false };

    std::mutex mStreamMutex;
    std::vector<uint16_t> mActiveVideoStreams;
    std::vector<ActiveSnapshotStream> mActiveSnapshotStreams;

    // Task lifecycle for video capture + H.264 encode
    std::atomic<bool> mCaptureRunning{ false };
    CHIP_ERROR mCaptureInitError      = CHIP_NO_ERROR;
    TaskHandle_t mCaptureTaskHandle   = nullptr;
    StackType_t * mCaptureTaskStack   = nullptr;
    StaticTask_t * mCaptureTaskTcb    = nullptr;
    SemaphoreHandle_t mCaptureInitSem = nullptr;
    SemaphoreHandle_t mCaptureDoneSem = nullptr;

    // Serializes BSP/V4L2 access between video task teardown and on-demand snapshot capture.
    std::mutex mCameraMutex;
    bool mCameraBspStarted = false;

    // Latest YUYV frame cached in PSRAM while the video task is running so CaptureSnapshot
    // does not contend for /dev/video2.
    std::mutex mFrameCacheMutex;
    std::condition_variable mFrameCacheCv;
    uint8_t * mLatestYuyvFrame = nullptr;
    bool mLatestYuyvValid      = false;
    std::atomic<bool> mLatestYuyvValidAtomic{ false };
    std::atomic<uint32_t> mSnapshotWaiters{ 0 };

    // Protected sinks list. Lock order: mSinksMutex must always be acquired before any sink lock.
    std::mutex mSinksMutex;
    std::vector<Esp32VideoFrameSink *> mSinks;
};

} // namespace chip::app
