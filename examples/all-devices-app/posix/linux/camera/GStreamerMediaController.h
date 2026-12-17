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

#include <device/capabilities/camera-av-stream-management/MediaFrameDispatcher.h>
#include <device/capabilities/camera-av-stream-management/StreamingCameraMediaController.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

typedef struct _GstElement GstElement;

namespace chip::app {

/**
 * GStreamer-backed StreamingCameraMediaController supporting both USB V4L2 webcams and
 * synthetic videotestsrc/audiotestsrc streams through one unified pipeline.
 *
 * When a video stream is running, CaptureSnapshot() pulls a raw I420 frame from a leaky
 * tee branch and scales/encodes it to JPEG on demand at the requested resolution and quality,
 * avoiding both V4L2 EBUSY conflicts and continuous idle JPEG encoding.
 */
class GStreamerMediaController : public StreamingCameraMediaController
{
public:
    struct Options
    {
        /// "auto" (probe /dev/video*, fallback to videotestsrc), "test", or a V4L2 device path ("/dev/video0").
        std::string videoSource = "auto";
        /// "auto" (audiotestsrc), "test", "pulse", or "none".
        std::string audioSource = "auto";
    };

    GStreamerMediaController() : GStreamerMediaController(Options{}) {}
    explicit GStreamerMediaController(const Options & options);
    ~GStreamerMediaController() override;

    // CameraMediaController (Matter thread)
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

    // MediaFrameSource (thread-safe)
    void AddMediaSink(MediaFrameSink * sink) override;
    void RemoveMediaSink(MediaFrameSink * sink) override;
    void RequestKeyframe(std::optional<uint16_t> videoStreamId = std::nullopt) override;
    std::optional<VideoStreamFormat> GetVideoStreamFormat(std::optional<uint16_t> videoStreamId = std::nullopt) const override;

    // StreamingCameraMediaController
    CameraMediaCapabilities GetCapabilities() const override;

    bool IsUsingV4l2() const { return !mResolvedV4l2Device.empty(); }
    const std::string & ResolvedV4l2Device() const { return mResolvedV4l2Device; }

    /// Probes whether `path` is a V4L2 video capture device supporting streaming I/O.
    static bool ProbeV4l2CaptureDevice(const std::string & path);

    /// Scans /dev/video0..63 and returns the first usable V4L2 capture device path, if any.
    static std::optional<std::string> DiscoverV4l2CaptureDevice();

    /// Returns true if GStreamer initializes and all required pipeline plugins are installed.
    static bool HasRequiredPlugins(bool requireAudio);

private:
    struct VideoPipeline
    {
        uint16_t streamId         = 0;
        uint16_t width            = 0;
        uint16_t height           = 0;
        uint16_t fps              = 0;
        GstElement * pipeline     = nullptr;
        GstElement * encoder      = nullptr;
        GstElement * snapshotSink = nullptr;
    };

    struct AudioPipeline
    {
        uint16_t streamId     = 0;
        GstElement * pipeline = nullptr;
    };

    struct SnapshotStreamConfig
    {
        uint16_t streamId = 0;
        uint16_t width    = 640;
        uint16_t height   = 480;
        uint8_t quality   = 80;
    };

    struct CallbackCtx
    {
        GStreamerMediaController * self = nullptr;
        uint16_t streamId               = 0;
        std::chrono::steady_clock::time_point startTime;
    };

    void ResolveSource();
    bool AllowsV4l2Fallback() const;
    CHIP_ERROR BuildAndStartVideoPipeline(uint16_t streamId, uint16_t width, uint16_t height, uint16_t fps, uint32_t bitrate,
                                          uint32_t keyIntFrames, bool useV4l2, VideoPipeline & outPipeline);
    void StopVideoPipeline(VideoPipeline & vp);
    void StopAudioPipeline(AudioPipeline & ap);
    void StopVideoStreamIfRunning(uint16_t streamId);
    void StopAudioStreamIfRunning(uint16_t streamId);
    CHIP_ERROR CaptureOneShotSnapshot(uint16_t width, uint16_t height, uint8_t quality, bool useV4l2,
                                      Clusters::CameraAvStreamManagement::ImageSnapshot & outSnapshot);
    void DeliverVideoSample(uint16_t streamId, uint32_t ptsMs, ByteSpan data, bool isKeyframe);
    void DeliverAudioSample(uint16_t streamId, uint32_t ptsMs, ByteSpan data);

    const Options mOptions;
    std::string mResolvedV4l2Device;

    std::atomic<bool> mPrivacyActive{ false };

    // Lock order: mPipelineMutex is NEVER acquired inside GStreamer streaming callbacks, and
    // blocking GStreamer calls (gst_element_set_state, gst_element_send_event, pull_sample)
    // run outside mPipelineMutex using refcounted element handles.
    mutable std::mutex mPipelineMutex;
    std::vector<VideoPipeline> mVideoPipelines;
    std::vector<AudioPipeline> mAudioPipelines;
    std::vector<SnapshotStreamConfig> mSnapshotStreams;

    MediaFrameDispatcher mDispatcher;
};

} // namespace chip::app
