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

#include "CoreS3MediaController.h"

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include "bsp/m5stack_core_s3.h"

extern "C" {
#include "esp_h264_alloc.h"
}
#include "esp_h264_enc_param.h"
#include "esp_h264_enc_single.h"
#include "esp_h264_enc_single_sw.h"
#include "esp_h264_types.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_common.h"
#include "esp_jpeg_enc.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <memory>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

namespace chip::app {

using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace {

constexpr size_t kV4l2BufferCount      = 2;
constexpr uint32_t kVideoTaskStackSize = 20480;
constexpr UBaseType_t kVideoTaskPrio   = 3;
constexpr BaseType_t kVideoTaskCore    = 1;
constexpr uint8_t kFallbackJpegQuality = 30;
constexpr uint8_t kMinJpegQuality      = 10;
constexpr uint8_t kMaxJpegQuality      = 95;
constexpr uint32_t kMinVideoBitrateBps = 32000;
constexpr uint8_t kMaxH264Gop             = 250;
constexpr suseconds_t kDqbufTimeoutUs     = 500000;
constexpr size_t kMaxSnapshotPayloadBytes = kMaxSnapshotImageSize;

struct V4l2DeviceSession
{
    int fd = -1;
    std::array<void *, kV4l2BufferCount> buffers = {};
    std::array<size_t, kV4l2BufferCount> lengths = {};
    size_t bufferCount                           = 0;
    bool streaming                               = false;

    V4l2DeviceSession()                                      = default;
    V4l2DeviceSession(const V4l2DeviceSession &)             = delete;
    V4l2DeviceSession & operator=(const V4l2DeviceSession &) = delete;
    ~V4l2DeviceSession() { Close(); }

    void Close()
    {
        if (streaming && fd >= 0)
        {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            ioctl(fd, VIDIOC_STREAMOFF, &type);
            streaming = false;
        }
        for (size_t i = 0; i < bufferCount; ++i)
        {
            if (buffers[i] != nullptr && buffers[i] != MAP_FAILED)
            {
                munmap(buffers[i], lengths[i]);
            }
            buffers[i] = nullptr;
            lengths[i] = 0;
        }
        bufferCount = 0;
        if (fd >= 0)
        {
            close(fd);
            fd = -1;
        }
    }
};

CHIP_ERROR OpenV4l2YuyvDevice(V4l2DeviceSession & session, const char * devicePath)
{
    session.Close();

    int fd = open(devicePath, O_RDONLY);
    if (fd < 0)
    {
        ChipLogError(Camera, "CoreS3MediaController: open(%s) failed: errno=%d", devicePath, errno);
        return CHIP_ERROR_INTERNAL;
    }
    session.fd = fd;

    // Bound VIDIOC_DQBUF wait time so StopVideoStream cannot block forever on a stalled sensor.
    struct timeval dqbufTimeout = {};
    dqbufTimeout.tv_sec         = 0;
    dqbufTimeout.tv_usec        = kDqbufTimeoutUs;
    if (ioctl(fd, VIDIOC_S_DQBUF_TIMEOUT, &dqbufTimeout) != 0)
    {
        ChipLogError(Camera, "CoreS3MediaController: VIDIOC_S_DQBUF_TIMEOUT failed: errno=%d", errno);
    }

    struct v4l2_format fmt  = {};
    fmt.type                = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width       = CoreS3MediaController::kVideoWidth;
    fmt.fmt.pix.height      = CoreS3MediaController::kVideoHeight;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) != 0)
    {
        ChipLogError(Camera, "CoreS3MediaController: VIDIOC_S_FMT failed: errno=%d", errno);
        session.Close();
        return CHIP_ERROR_INTERNAL;
    }
    if (fmt.fmt.pix.width != CoreS3MediaController::kVideoWidth || fmt.fmt.pix.height != CoreS3MediaController::kVideoHeight ||
        fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV)
    {
        ChipLogError(Camera, "CoreS3MediaController: unexpected V4L2 format %lux%lu fourcc=0x%08lx",
                     static_cast<unsigned long>(fmt.fmt.pix.width), static_cast<unsigned long>(fmt.fmt.pix.height),
                     static_cast<unsigned long>(fmt.fmt.pix.pixelformat));
        session.Close();
        return CHIP_ERROR_INTERNAL;
    }

    struct v4l2_requestbuffers req = {};
    req.count                      = kV4l2BufferCount;
    req.type                       = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory                     = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count == 0 || req.count > session.buffers.size())
    {
        ChipLogError(Camera, "CoreS3MediaController: VIDIOC_REQBUFS failed: count=%lu errno=%d",
                     static_cast<unsigned long>(req.count), errno);
        session.Close();
        return CHIP_ERROR_INTERNAL;
    }

    session.bufferCount = req.count;

    for (uint32_t i = 0; i < req.count; ++i)
    {
        struct v4l2_buffer buf = {};
        buf.type               = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory             = V4L2_MEMORY_MMAP;
        buf.index              = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &buf) != 0)
        {
            ChipLogError(Camera, "CoreS3MediaController: VIDIOC_QUERYBUF(%lu) failed: errno=%d", static_cast<unsigned long>(i),
                         errno);
            session.Close();
            return CHIP_ERROR_INTERNAL;
        }
        if (buf.length < CoreS3MediaController::kYuyvFrameBytes)
        {
            ChipLogError(Camera, "CoreS3MediaController: V4L2 buffer %lu too small (%lu < %u)", static_cast<unsigned long>(i),
                         static_cast<unsigned long>(buf.length), static_cast<unsigned int>(CoreS3MediaController::kYuyvFrameBytes));
            session.Close();
            return CHIP_ERROR_INTERNAL;
        }

        void * mapped = mmap(nullptr, buf.length, PROT_READ, MAP_SHARED, fd, buf.m.offset);
        if (mapped == MAP_FAILED || mapped == nullptr)
        {
            ChipLogError(Camera, "CoreS3MediaController: mmap(%lu) failed: errno=%d", static_cast<unsigned long>(i), errno);
            session.Close();
            return CHIP_ERROR_NO_MEMORY;
        }
        session.buffers[i] = mapped;
        session.lengths[i] = buf.length;

        if (ioctl(fd, VIDIOC_QBUF, &buf) != 0)
        {
            ChipLogError(Camera, "CoreS3MediaController: VIDIOC_QBUF(%lu) failed: errno=%d", static_cast<unsigned long>(i), errno);
            session.Close();
            return CHIP_ERROR_INTERNAL;
        }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0)
    {
        ChipLogError(Camera, "CoreS3MediaController: VIDIOC_STREAMON failed: errno=%d", errno);
        session.Close();
        return CHIP_ERROR_INTERNAL;
    }
    session.streaming = true;
    return CHIP_NO_ERROR;
}

struct JpegAlignDeleter
{
    void operator()(uint8_t * ptr) const
    {
        if (ptr != nullptr)
        {
            jpeg_free_align(ptr);
        }
    }
};

struct HeapCapsDeleter
{
    void operator()(uint8_t * ptr) const
    {
        if (ptr != nullptr)
        {
            heap_caps_free(ptr);
        }
    }
};

} // namespace

CoreS3MediaController::~CoreS3MediaController()
{
    std::lock_guard<std::mutex> lock(mStreamMutex);
    mActiveVideoStreams.clear();
    mActiveSnapshotStreams.clear();
    StopCaptureTaskLocked();

    std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
    if (mLatestYuyvFrame != nullptr)
    {
        heap_caps_free(mLatestYuyvFrame);
        mLatestYuyvFrame = nullptr;
        mLatestYuyvValid = false;
        mLatestYuyvValidAtomic.store(false, std::memory_order_release);
    }
}

void CoreS3MediaController::OnPrivacyModeChanged(const PrivacyState & privacy)
{
    const bool blocked = privacy.hardPrivacyModeOn || privacy.softLivestreamPrivacyModeEnabled;
    const bool prev    = mPrivacyBlocked.exchange(blocked, std::memory_order_acq_rel);
    if (blocked)
    {
        std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
        mLatestYuyvValid = false;
        mLatestYuyvValidAtomic.store(false, std::memory_order_release);
        mFrameCacheCv.notify_all();
    }
    else if (prev)
    {
        RequestKeyframe();
    }
}

std::optional<uint16_t> CoreS3MediaController::GetActiveVideoFrameRate() const
{
    return mCurrentFrameRate.load(std::memory_order_acquire);
}

void CoreS3MediaController::AddMediaSink(MediaFrameSink * sink)
{
    VerifyOrReturn(sink != nullptr);
    mDispatcher.AddSink(sink);
    RequestKeyframe(std::nullopt);
}

void CoreS3MediaController::RemoveMediaSink(MediaFrameSink * sink)
{
    mDispatcher.RemoveSink(sink);
}

void CoreS3MediaController::RequestKeyframe(std::optional<uint16_t> /* videoStreamId */)
{
    mKeyframeRequested.store(true, std::memory_order_release);
}

std::optional<VideoStreamFormat> CoreS3MediaController::GetVideoStreamFormat(std::optional<uint16_t> /* videoStreamId */) const
{
    return VideoStreamFormat{
        .width  = kVideoWidth,
        .height = kVideoHeight,
        .fps    = mActiveVideoFps.load(std::memory_order_acquire),
    };
}

CameraMediaCapabilities CoreS3MediaController::GetCapabilities() const
{
    const uint32_t minRate = kTargetBitrate >= 100000 ? 100000 : kTargetBitrate;
    // Account for a video stream up to sensor maxFPS plus headroom for concurrent snapshot capture.
    const uint32_t maxPixelRate = static_cast<uint32_t>(kVideoWidth) * kVideoHeight * kSensorFps * 2;

    CameraMediaCapabilities caps;
    caps.video = CameraMediaCapabilities::Video{
        .sensorWidth              = kVideoWidth,
        .sensorHeight             = kVideoHeight,
        .minWidth                 = kVideoWidth,
        .minHeight                = kVideoHeight,
        .maxFps                   = kSensorFps,
        .minBitRate               = std::min<uint32_t>(50000, kTargetBitrate),
        .maxBitRate               = std::max<uint32_t>(kTargetBitrate, 1000000),
        .keyFrameIntervalMs       = 4000,
        .rateDistortionMinBitRate = minRate,
    };
    caps.snapshot = CameraMediaCapabilities::Snapshot{
        .minWidth                = kVideoWidth,
        .minHeight               = kVideoHeight,
        .maxWidth                = kVideoWidth,
        .maxHeight               = kVideoHeight,
        .maxFps                  = kSensorFps,
        .quality                 = CONFIG_ALL_DEVICES_CAMERA_JPEG_QUALITY,
        .requiresEncodedPixels   = false,
        .requiresHardwareEncoder = false,
    };
    caps.maxEncodedPixelRate    = maxPixelRate;
    caps.supportsPrivacy        = true;
    caps.supportsRecordingUsage = false;
    caps.maxContentBufferSize   = 4096;
    caps.maxNetworkBandwidth    = 2000000;
    return caps;
}

void CoreS3MediaController::ApplyActiveVideoConfigLocked()
{
    if (mActiveVideoStreams.empty())
    {
        return;
    }
    const ActiveVideoStream & active = mActiveVideoStreams.back();
    mConfigFps.store(active.fps, std::memory_order_release);
    mConfigGop.store(active.gop, std::memory_order_release);
    mConfigBitrate.store(active.bitrate, std::memory_order_release);
    mConfigDirty.store(true, std::memory_order_release);
    mActiveVideoFps.store(active.fps, std::memory_order_release);
    mCurrentFrameRate.store(active.fps, std::memory_order_release);
}

void CoreS3MediaController::UpdateDispatchVideoStreamIdLocked()
{
    const int32_t id = (mActiveVideoStreams.size() == 1) ? static_cast<int32_t>(mActiveVideoStreams.front().id) : -1;
    mDispatchVideoStreamId.store(id, std::memory_order_release);
}

void CoreS3MediaController::DispatchVideoFrame(uint32_t ptsMs, const uint8_t * data, size_t size, bool isKeyframe)
{
    const int32_t rawId = mDispatchVideoStreamId.load(std::memory_order_acquire);
    mDispatcher.DispatchVideo(EncodedVideoFrame{
        .streamId   = (rawId >= 0) ? std::make_optional(static_cast<uint16_t>(rawId)) : std::nullopt,
        .ptsMs      = ptsMs,
        .data       = ByteSpan(data, size),
        .isKeyframe = isKeyframe,
    });
}

uint8_t CoreS3MediaController::ResolveSnapshotQuality(std::optional<uint16_t> streamId)
{
    if (streamId.has_value())
    {
        std::lock_guard<std::mutex> lock(mStreamMutex);
        for (const auto & stream : mActiveSnapshotStreams)
        {
            if (stream.id == *streamId)
            {
                return stream.quality;
            }
        }
    }
    return CONFIG_ALL_DEVICES_CAMERA_JPEG_QUALITY;
}

CHIP_ERROR CoreS3MediaController::EnsureCameraBspStartedLocked()
{
    if (mCameraBspStarted)
    {
        return CHIP_NO_ERROR;
    }

    bsp_camera_cfg_t camCfg = {};
    esp_err_t err           = bsp_camera_start(&camCfg);
    if (err != ESP_OK)
    {
        ChipLogError(Camera, "CoreS3MediaController: bsp_camera_start failed: %d", static_cast<int>(err));
        return CHIP_ERROR_INTERNAL;
    }
    mCameraBspStarted = true;
    return CHIP_NO_ERROR;
}

CHIP_ERROR CoreS3MediaController::StartVideoStream(const VideoStreamStruct & stream)
{
    std::lock_guard<std::mutex> lock(mStreamMutex);

    const uint16_t maxFps     = std::clamp<uint16_t>(stream.maxFrameRate, 1, kSensorFps);
    const uint16_t minFps     = std::clamp<uint16_t>(stream.minFrameRate, 1, maxFps);
    const uint8_t targetFps   = static_cast<uint8_t>(std::clamp<uint16_t>(kTargetFps, minFps, maxFps));
    const uint32_t maxBitrate = std::max<uint32_t>(stream.minBitRate, stream.maxBitRate);
    const uint32_t targetRate =
        std::max<uint32_t>(kMinVideoBitrateBps, std::clamp<uint32_t>(kTargetBitrate, stream.minBitRate, maxBitrate));

    // esp_h264_enc_sw_new() requires gop > 0; map keyFrameInterval == 0 (no periodic keyframes)
    // to the largest uint8_t-safe GOP supported by OpenH264.
    uint8_t normalGop = kMaxH264Gop;
    if (stream.keyFrameInterval > 0)
    {
        const uint32_t gopFrames = (static_cast<uint32_t>(stream.keyFrameInterval) * targetFps + 500) / 1000;
        normalGop                = static_cast<uint8_t>(std::clamp<uint32_t>(gopFrames, 1, kMaxH264Gop));
    }

    const ActiveVideoStream streamCfg{
        .id      = stream.videoStreamID,
        .fps     = targetFps,
        .gop     = normalGop,
        .bitrate = targetRate,
    };

    auto existingIt = std::find_if(mActiveVideoStreams.begin(), mActiveVideoStreams.end(),
                                   [id = stream.videoStreamID](const ActiveVideoStream & s) { return s.id == id; });
    const bool inserted          = (existingIt == mActiveVideoStreams.end());
    ActiveVideoStream prevConfig = {};
    if (inserted)
    {
        mActiveVideoStreams.push_back(streamCfg);
    }
    else
    {
        prevConfig  = *existingIt;
        *existingIt = streamCfg;
    }

    // Publish encoder settings and dispatch stream ID before starting capture so early frames
    // carry the right ID and encoder config.
    mConfigFps.store(targetFps, std::memory_order_release);
    mConfigGop.store(normalGop, std::memory_order_release);
    mConfigBitrate.store(targetRate, std::memory_order_release);
    mConfigDirty.store(true, std::memory_order_release);
    UpdateDispatchVideoStreamIdLocked();

    CHIP_ERROR err = EnsureCaptureStartedLocked();
    if (err != CHIP_NO_ERROR)
    {
        if (inserted)
        {
            mActiveVideoStreams.erase(
                std::remove_if(mActiveVideoStreams.begin(), mActiveVideoStreams.end(),
                               [id = stream.videoStreamID](const ActiveVideoStream & s) { return s.id == id; }),
                mActiveVideoStreams.end());
        }
        else
        {
            *existingIt = prevConfig;
        }
        UpdateDispatchVideoStreamIdLocked();
        ApplyActiveVideoConfigLocked();
        return err;
    }

    mActiveVideoFps.store(targetFps, std::memory_order_release);
    mCurrentFrameRate.store(targetFps, std::memory_order_release);

    RequestKeyframe(stream.videoStreamID);
    ChipLogProgress(Camera, "CoreS3MediaController: Started video stream %u (%u fps, %lu bps, gop %u)", stream.videoStreamID,
                    targetFps, static_cast<unsigned long>(targetRate), normalGop);
    return CHIP_NO_ERROR;
}

CHIP_ERROR CoreS3MediaController::StopVideoStream(uint16_t streamId)
{
    std::lock_guard<std::mutex> lock(mStreamMutex);

    mActiveVideoStreams.erase(std::remove_if(mActiveVideoStreams.begin(), mActiveVideoStreams.end(),
                                             [streamId](const ActiveVideoStream & s) { return s.id == streamId; }),
                              mActiveVideoStreams.end());
    if (mActiveVideoStreams.empty())
    {
        // Stop capture before clearing mDispatchVideoStreamId so trailing in-flight frames
        // do not switch to wildcard broadcast (std::nullopt) during teardown.
        StopCaptureTaskLocked();
        UpdateDispatchVideoStreamIdLocked();
        mActiveVideoFps.store(kTargetFps, std::memory_order_release);
        mCurrentFrameRate.store(0, std::memory_order_release);
    }
    else
    {
        UpdateDispatchVideoStreamIdLocked();
        ApplyActiveVideoConfigLocked();
    }

    ChipLogProgress(Camera, "CoreS3MediaController: Stopped video stream %u", streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR CoreS3MediaController::StartAudioStream(const AudioStreamStruct & stream)
{
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
}

CHIP_ERROR CoreS3MediaController::StopAudioStream(uint16_t streamId)
{
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
}

CHIP_ERROR CoreS3MediaController::StartSnapshotStream(const SnapshotStreamStruct & stream)
{
    std::lock_guard<std::mutex> lock(mStreamMutex);
    const uint8_t quality = std::clamp<uint8_t>(stream.quality, kMinJpegQuality, kMaxJpegQuality);
    for (auto & existing : mActiveSnapshotStreams)
    {
        if (existing.id == stream.snapshotStreamID)
        {
            existing.quality = quality;
            return CHIP_NO_ERROR;
        }
    }
    mActiveSnapshotStreams.push_back(ActiveSnapshotStream{ .id = stream.snapshotStreamID, .quality = quality });
    return CHIP_NO_ERROR;
}

CHIP_ERROR CoreS3MediaController::StopSnapshotStream(uint16_t streamId)
{
    std::lock_guard<std::mutex> lock(mStreamMutex);
    mActiveSnapshotStreams.erase(std::remove_if(mActiveSnapshotStreams.begin(), mActiveSnapshotStreams.end(),
                                                [streamId](const ActiveSnapshotStream & s) { return s.id == streamId; }),
                                 mActiveSnapshotStreams.end());
    return CHIP_NO_ERROR;
}

CHIP_ERROR CoreS3MediaController::EnsureCaptureStartedLocked()
{
    if (mCaptureTask.IsRunning())
    {
        return CHIP_NO_ERROR;
    }

    {
        std::lock_guard<std::mutex> camLock(mCameraMutex);
        ReturnErrorOnFailure(EnsureCameraBspStartedLocked());
    }

    {
        std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
        if (mLatestYuyvFrame == nullptr)
        {
            mLatestYuyvFrame = static_cast<uint8_t *>(heap_caps_malloc(kYuyvFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            VerifyOrReturnError(mLatestYuyvFrame != nullptr, CHIP_ERROR_NO_MEMORY);
        }
        mLatestYuyvValid = false;
        mLatestYuyvValidAtomic.store(false, std::memory_order_release);
    }

    mCaptureInitSem = xSemaphoreCreateBinary();
    if (mCaptureInitSem == nullptr)
    {
        return CHIP_ERROR_NO_MEMORY;
    }

    mCaptureInitError = CHIP_ERROR_INTERNAL;
    mCaptureRunning.store(true, std::memory_order_release);
    CHIP_ERROR startErr =
        mCaptureTask.Start("cam_h264", kVideoTaskStackSize, kVideoTaskPrio, kVideoTaskCore, CaptureTaskEntry, this);
    if (startErr != CHIP_NO_ERROR)
    {
        mCaptureRunning.store(false, std::memory_order_release);
        StopCaptureTaskLocked();
        return startErr;
    }

    // Wait for V4L2, PSRAM buffers, and OpenH264 setup so startup failures propagate to StartVideoStream.
    xSemaphoreTake(mCaptureInitSem, portMAX_DELAY);
    if (mCaptureInitError != CHIP_NO_ERROR)
    {
        CHIP_ERROR initErr = mCaptureInitError;
        StopCaptureTaskLocked();
        return initErr;
    }

    return CHIP_NO_ERROR;
}

void CoreS3MediaController::StopCaptureTaskLocked()
{
    if (mCaptureTask.IsRunning())
    {
        mCaptureRunning.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
            mFrameCacheCv.notify_all();
        }
        mCaptureTask.JoinAndFree();
    }

    if (mCaptureInitSem != nullptr)
    {
        vSemaphoreDelete(mCaptureInitSem);
        mCaptureInitSem = nullptr;
    }

    std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
    mLatestYuyvValid = false;
    mLatestYuyvValidAtomic.store(false, std::memory_order_release);
    mFrameCacheCv.notify_all();
}

void CoreS3MediaController::CaptureTaskEntry(void * arg)
{
    static_cast<CoreS3MediaController *>(arg)->RunCaptureLoop();
}

void CoreS3MediaController::RunCaptureLoop()
{
    V4l2DeviceSession v4l2;
    esp_h264_enc_handle_t encoder      = nullptr;
    esp_h264_enc_param_sw_handle_t prm = nullptr;
    bool encoderOpened                 = false;
    uint8_t * rawYuyvBuf               = nullptr;
    uint8_t * encodedBuf               = nullptr;
    uint32_t rawYuyvBufSize            = 0;
    uint32_t encodedBufSize            = 0;

    auto cleanup = [&]() {
        if (encoder != nullptr)
        {
            if (encoderOpened)
            {
                esp_h264_enc_close(encoder);
                encoderOpened = false;
            }
            esp_h264_enc_del(encoder);
            encoder = nullptr;
        }
        if (encodedBuf != nullptr)
        {
            esp_h264_free(encodedBuf);
            encodedBuf = nullptr;
        }
        if (rawYuyvBuf != nullptr)
        {
            esp_h264_free(rawYuyvBuf);
            rawYuyvBuf = nullptr;
        }
        v4l2.Close();
    };

    auto failInit = [&](CHIP_ERROR err) {
        cleanup();
        mCaptureInitError = err;
        mCaptureRunning.store(false, std::memory_order_release);
        xSemaphoreGive(mCaptureInitSem);
    };

    rawYuyvBuf = static_cast<uint8_t *>(esp_h264_aligned_malloc(16, 1, kYuyvFrameBytes, &rawYuyvBufSize, ESP_H264_MEM_SPIRAM));
    encodedBuf = static_cast<uint8_t *>(esp_h264_aligned_malloc(16, 1, kYuyvFrameBytes, &encodedBufSize, ESP_H264_MEM_SPIRAM));
    if (rawYuyvBuf == nullptr || encodedBuf == nullptr)
    {
        ChipLogError(Camera, "CoreS3MediaController: Failed to allocate PSRAM video buffers");
        failInit(CHIP_ERROR_NO_MEMORY);
        return;
    }

    mConfigDirty.store(false, std::memory_order_release);
    uint8_t targetFps      = std::max<uint8_t>(1, mConfigFps.load(std::memory_order_acquire));
    uint8_t normalGop      = std::clamp<uint8_t>(mConfigGop.load(std::memory_order_acquire), 1, kMaxH264Gop);
    uint32_t targetBitrate = std::max<uint32_t>(kMinVideoBitrateBps, mConfigBitrate.load(std::memory_order_acquire));
    int64_t intervalUs     = 1000000LL / targetFps;

    esp_h264_enc_cfg_sw_t encCfg = {};
    encCfg.pic_type              = ESP_H264_RAW_FMT_YUYV;
    encCfg.gop                   = normalGop;
    encCfg.fps                   = targetFps;
    encCfg.res.width             = kVideoWidth;
    encCfg.res.height            = kVideoHeight;
    encCfg.rc.bitrate            = targetBitrate;
    encCfg.rc.qp_min             = 20;
    encCfg.rc.qp_max             = 40;

    if (esp_h264_enc_sw_new(&encCfg, &encoder) != ESP_H264_ERR_OK ||
        esp_h264_enc_sw_get_param_hd(encoder, &prm) != ESP_H264_ERR_OK || esp_h264_enc_open(encoder) != ESP_H264_ERR_OK)
    {
        ChipLogError(Camera, "CoreS3MediaController: Failed to open H.264 SW encoder");
        failInit(CHIP_ERROR_INTERNAL);
        return;
    }
    encoderOpened = true;

    CHIP_ERROR v4l2Err = CHIP_NO_ERROR;
    {
        std::lock_guard<std::mutex> camLock(mCameraMutex);
        v4l2Err = OpenV4l2YuyvDevice(v4l2, BSP_CAMERA_DEVICE);
    }
    if (v4l2Err != CHIP_NO_ERROR)
    {
        failInit(v4l2Err);
        return;
    }

    mCaptureInitError = CHIP_NO_ERROR;
    xSemaphoreGive(mCaptureInitSem);

    int64_t nextEncodeUs = esp_timer_get_time();
    bool forcedIdrGop    = false;

    while (mCaptureRunning.load(std::memory_order_acquire))
    {
        struct v4l2_buffer buf = {};
        buf.type               = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory             = V4L2_MEMORY_MMAP;
        if (ioctl(v4l2.fd, VIDIOC_DQBUF, &buf) != 0)
        {
            if (!mCaptureRunning.load(std::memory_order_acquire))
            {
                break;
            }
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(10)));
            continue;
        }

        const bool frameOk = (buf.flags & V4L2_BUF_FLAG_DONE) != 0 && buf.bytesused >= kYuyvFrameBytes &&
            buf.index < v4l2.bufferCount && v4l2.buffers[buf.index] != nullptr && v4l2.lengths[buf.index] >= kYuyvFrameBytes;
        const bool privacyBlocked = mPrivacyBlocked.load(std::memory_order_acquire);
        const int64_t nowUs       = esp_timer_get_time();
        const bool shouldEncode   = frameOk && !privacyBlocked && (nowUs >= nextEncodeUs);
        const bool needCache      = frameOk && !privacyBlocked && !mLatestYuyvValidAtomic.load(std::memory_order_acquire);

        if (shouldEncode || needCache)
        {
            memcpy(rawYuyvBuf, v4l2.buffers[buf.index], kYuyvFrameBytes);
        }

        // Return the MMAP buffer immediately so the DVP DMA does not stall during SW encode.
        if (ioctl(v4l2.fd, VIDIOC_QBUF, &buf) != 0)
        {
            ChipLogError(Camera, "CoreS3MediaController: VIDIOC_QBUF(%lu) failed: errno=%d", static_cast<unsigned long>(buf.index),
                         errno);
        }

        if (!frameOk || privacyBlocked)
        {
            continue;
        }

        if (shouldEncode || needCache)
        {
            std::lock_guard<std::mutex> cacheLock(mFrameCacheMutex);
            if (mLatestYuyvFrame != nullptr && !mPrivacyBlocked.load(std::memory_order_acquire))
            {
                memcpy(mLatestYuyvFrame, rawYuyvBuf, kYuyvFrameBytes);
                mLatestYuyvValid = true;
                mLatestYuyvValidAtomic.store(true, std::memory_order_release);
                mFrameCacheCv.notify_all();
            }
        }

        if (!shouldEncode)
        {
            continue;
        }

        if (mConfigDirty.exchange(false, std::memory_order_acq_rel))
        {
            targetFps     = std::max<uint8_t>(1, mConfigFps.load(std::memory_order_acquire));
            normalGop     = std::clamp<uint8_t>(mConfigGop.load(std::memory_order_acquire), 1, kMaxH264Gop);
            targetBitrate = std::max<uint32_t>(kMinVideoBitrateBps, mConfigBitrate.load(std::memory_order_acquire));
            intervalUs    = 1000000LL / targetFps;
            if (prm != nullptr)
            {
                esp_h264_enc_set_fps(prm, targetFps);
                esp_h264_enc_set_bitrate(prm, targetBitrate);
                if (!forcedIdrGop)
                {
                    esp_h264_enc_set_gop(prm, normalGop);
                }
            }
        }

        nextEncodeUs = (nowUs >= nextEncodeUs + intervalUs) ? (nowUs + intervalUs) : (nextEncodeUs + intervalUs);

        if (!mDispatcher.HasSinks())
        {
            continue;
        }

        if (mPrivacyBlocked.load(std::memory_order_acquire))
        {
            continue;
        }

        // OpenH264 SW encoder returns ESP_H264_ERR_UNSUPPORTED for esp_h264_enc_force_idr();
        // temporarily setting GOP = 1 forces the next frame to be an IDR with SPS/PPS.
        if (!forcedIdrGop && prm != nullptr && mKeyframeRequested.exchange(false, std::memory_order_acq_rel))
        {
            if (esp_h264_enc_set_gop(prm, 1) == ESP_H264_ERR_OK)
            {
                forcedIdrGop = true;
            }
            else
            {
                mKeyframeRequested.store(true, std::memory_order_release);
            }
        }

        esp_h264_enc_in_frame_t inFrame   = {};
        inFrame.raw_data.buffer           = rawYuyvBuf;
        inFrame.raw_data.len              = kYuyvFrameBytes;
        inFrame.pts                       = static_cast<uint32_t>(nowUs / 1000);
        esp_h264_enc_out_frame_t outFrame = {};
        outFrame.raw_data.buffer          = encodedBuf;
        outFrame.raw_data.len             = encodedBufSize;

        esp_h264_err_t encErr = esp_h264_enc_process(encoder, &inFrame, &outFrame);
        if (encErr == ESP_H264_ERR_OK && outFrame.frame_type != ESP_H264_FRAME_TYPE_INVALID && outFrame.length > 0 &&
            outFrame.length <= outFrame.raw_data.len)
        {
            const bool isIdr = (outFrame.frame_type == ESP_H264_FRAME_TYPE_IDR);
            if (forcedIdrGop && isIdr && prm != nullptr)
            {
                esp_h264_enc_set_gop(prm, normalGop);
                forcedIdrGop = false;
            }
            if (!mPrivacyBlocked.load(std::memory_order_acquire))
            {
                DispatchVideoFrame(static_cast<uint32_t>(nowUs / 1000), outFrame.raw_data.buffer, outFrame.length, isIdr);
            }
        }
        else if (encErr != ESP_H264_ERR_OK || outFrame.length > outFrame.raw_data.len)
        {
            ChipLogError(Camera, "CoreS3MediaController: H.264 encode failed: err=%d len=%lu (cap=%lu)", static_cast<int>(encErr),
                         static_cast<unsigned long>(outFrame.length), static_cast<unsigned long>(outFrame.raw_data.len));
        }

        // Yield one tick when SW encoding falls behind target FPS so Core 1 IDLE does not starve.
        if (esp_timer_get_time() >= nextEncodeUs)
        {
            vTaskDelay(1);
        }
    }

    {
        std::lock_guard<std::mutex> camLock(mCameraMutex);
        cleanup();
    }
}

CHIP_ERROR CoreS3MediaController::CaptureSingleYuyvFrame(uint8_t * destBuf, size_t destSize)
{
    VerifyOrReturnError(destBuf != nullptr && destSize >= kYuyvFrameBytes, CHIP_ERROR_INVALID_ARGUMENT);

    // When the capture loop is active it owns /dev/video2 exclusively; wait for its cached frame
    // rather than opening a second handle on the V4L2 device.
    {
        std::unique_lock<std::mutex> cacheLock(mFrameCacheMutex);
        if (mCaptureRunning.load(std::memory_order_acquire))
        {
            const bool ready = mFrameCacheCv.wait_for(cacheLock, std::chrono::milliseconds(1000), [&]() {
                return !mCaptureRunning.load(std::memory_order_acquire) || (mLatestYuyvValid && mLatestYuyvFrame != nullptr) ||
                    mPrivacyBlocked.load(std::memory_order_acquire);
            });

            if (mPrivacyBlocked.load(std::memory_order_acquire))
            {
                return CHIP_ERROR_INCORRECT_STATE;
            }
            if (mCaptureRunning.load(std::memory_order_acquire))
            {
                VerifyOrReturnError(ready && mLatestYuyvValid && mLatestYuyvFrame != nullptr, CHIP_ERROR_TIMEOUT);
                memcpy(destBuf, mLatestYuyvFrame, kYuyvFrameBytes);
                return CHIP_NO_ERROR;
            }
        }
    }

    std::lock_guard<std::mutex> camLock(mCameraMutex);
    ReturnErrorOnFailure(EnsureCameraBspStartedLocked());

    V4l2DeviceSession v4l2;
    ReturnErrorOnFailure(OpenV4l2YuyvDevice(v4l2, BSP_CAMERA_DEVICE));

    // Discard the first frame so DMA/sensor synchronization settles, then keep the second.
    bool captured = false;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        struct v4l2_buffer buf = {};
        buf.type               = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory             = V4L2_MEMORY_MMAP;
        if (ioctl(v4l2.fd, VIDIOC_DQBUF, &buf) != 0)
        {
            break;
        }

        const bool valid = (buf.flags & V4L2_BUF_FLAG_DONE) != 0 && buf.bytesused >= kYuyvFrameBytes &&
            buf.index < v4l2.bufferCount && v4l2.buffers[buf.index] != nullptr && v4l2.lengths[buf.index] >= kYuyvFrameBytes;
        if (attempt >= 1 && valid)
        {
            memcpy(destBuf, v4l2.buffers[buf.index], kYuyvFrameBytes);
            captured = true;
        }

        if (ioctl(v4l2.fd, VIDIOC_QBUF, &buf) != 0)
        {
            ChipLogError(Camera, "CoreS3MediaController: snapshot VIDIOC_QBUF(%lu) failed: errno=%d",
                         static_cast<unsigned long>(buf.index), errno);
        }
        if (captured)
        {
            break;
        }
    }

    v4l2.Close();
    return captured ? CHIP_NO_ERROR : CHIP_ERROR_INTERNAL;
}

CHIP_ERROR CoreS3MediaController::CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                                                  ImageSnapshot & outSnapshot)
{
    if (mPrivacyBlocked.load(std::memory_order_acquire))
    {
        return CHIP_ERROR_INCORRECT_STATE;
    }

    std::unique_ptr<uint8_t, JpegAlignDeleter> alignedYuyv(static_cast<uint8_t *>(jpeg_calloc_align(kYuyvFrameBytes, 16)));
    VerifyOrReturnError(alignedYuyv != nullptr, CHIP_ERROR_NO_MEMORY);

    constexpr size_t kOutBufSize = std::max<size_t>(static_cast<size_t>(kVideoWidth) * kVideoHeight, 65536);
    std::unique_ptr<uint8_t, HeapCapsDeleter> jpegOut(
        static_cast<uint8_t *>(heap_caps_malloc(kOutBufSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    VerifyOrReturnError(jpegOut != nullptr, CHIP_ERROR_NO_MEMORY);

    ReturnErrorOnFailure(CaptureSingleYuyvFrame(alignedYuyv.get(), kYuyvFrameBytes));

    jpeg_enc_config_t cfg   = DEFAULT_JPEG_ENC_CONFIG();
    cfg.width               = kVideoWidth;
    cfg.height              = kVideoHeight;
    cfg.src_type            = JPEG_PIXEL_FORMAT_YCbYCr;
    cfg.subsampling         = JPEG_SUBSAMPLE_420;
    cfg.quality             = ResolveSnapshotQuality(streamId);
    cfg.rotate              = JPEG_ROTATE_0D;
    cfg.task_enable         = false;
    jpeg_enc_handle_t enc   = nullptr;
    int jpegBytes           = 0;
    jpeg_error_t jpegStatus = jpeg_enc_open(&cfg, &enc);
    if (jpegStatus == JPEG_ERR_OK && enc != nullptr)
    {
        jpegStatus = jpeg_enc_process(enc, alignedYuyv.get(), static_cast<int>(kYuyvFrameBytes), jpegOut.get(),
                                      static_cast<int>(kOutBufSize), &jpegBytes);
        if (jpegStatus == JPEG_ERR_OK && jpegBytes > 0 && static_cast<size_t>(jpegBytes) > kMaxSnapshotPayloadBytes &&
            cfg.quality > kFallbackJpegQuality)
        {
            if (jpeg_enc_set_quality(enc, kFallbackJpegQuality) == JPEG_ERR_OK)
            {
                cfg.quality = kFallbackJpegQuality;
                jpegStatus  = jpeg_enc_process(enc, alignedYuyv.get(), static_cast<int>(kYuyvFrameBytes), jpegOut.get(),
                                               static_cast<int>(kOutBufSize), &jpegBytes);
            }
        }
        jpeg_enc_close(enc);
    }

    alignedYuyv.reset();

    if (jpegStatus != JPEG_ERR_OK || jpegBytes <= 0 || static_cast<size_t>(jpegBytes) > kOutBufSize)
    {
        ChipLogError(Camera, "CoreS3MediaController: JPEG encode failed: status=%d bytes=%d", static_cast<int>(jpegStatus),
                     jpegBytes);
        return CHIP_ERROR_INTERNAL;
    }

    outSnapshot.data.assign(jpegOut.get(), jpegOut.get() + jpegBytes);
    outSnapshot.imageRes   = { kVideoWidth, kVideoHeight };
    outSnapshot.imageCodec = ImageCodecEnum::kJpeg;

    ChipLogProgress(Camera, "CoreS3MediaController: Captured JPEG snapshot (%d bytes, q=%u)", jpegBytes, cfg.quality);
    return CHIP_NO_ERROR;
}

} // namespace chip::app
