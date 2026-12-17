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

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace chip::app {

/**
 * Pure-C++ simulated camera media controller with zero external media dependencies.
 *
 * Streams a looping 640x480 @ 15 fps Baseline H.264 test-bar animation and 48 kHz Opus
 * tone/silence packets to registered MediaFrameSinks, and generates animated baseline
 * JPEG test patterns for CaptureSnapshot(). Works on headless hosts with no webcam or GStreamer.
 */
class SimulatedAvMediaController : public StreamingCameraMediaController
{
public:
    struct Options
    {
        bool enableAudio = true;
    };

    SimulatedAvMediaController() : SimulatedAvMediaController(Options{}) {}
    explicit SimulatedAvMediaController(const Options & options);
    ~SimulatedAvMediaController() override;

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

    // MediaFrameSource
    void AddMediaSink(MediaFrameSink * sink) override;
    void RemoveMediaSink(MediaFrameSink * sink) override;
    void RequestKeyframe(std::optional<uint16_t> videoStreamId = std::nullopt) override;
    std::optional<VideoStreamFormat> GetVideoStreamFormat(std::optional<uint16_t> videoStreamId = std::nullopt) const override;

    // StreamingCameraMediaController
    CameraMediaCapabilities GetCapabilities() const override;

private:
    using Clock = std::chrono::steady_clock;

    struct ActiveVideoStream
    {
        uint16_t streamId          = 0;
        size_t frameIndex          = 0;
        bool keyframeRequested     = true;
        bool privacyFrameSent      = false;
        Clock::time_point nextTick = {};
        std::optional<uint32_t> lastPtsMs;
    };

    struct ActiveAudioStream
    {
        uint16_t streamId          = 0;
        size_t tickIndex           = 0;
        Clock::time_point nextTick = {};
        std::optional<uint32_t> lastPtsMs;
    };

    void EnsurePacerThreadStartedLocked();
    void TakePacerThreadLocked(std::thread & outThread);
    void StopPacerThread();
    void PacerLoop(uint64_t generation);

    const Options mOptions;
    const Clock::time_point mEpoch;

    MediaFrameDispatcher mDispatcher;

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    std::vector<ActiveVideoStream> mVideoStreams;
    std::vector<ActiveAudioStream> mAudioStreams;
    std::optional<uint32_t> mLastVideoPtsMs;
    std::optional<uint32_t> mLastAudioPtsMs;
    bool mPrivacyActive       = false;
    uint64_t mPacerGeneration = 0;
    uint64_t mStateVersion    = 0;
    uint32_t mCaptureCount    = 0;
    std::thread mPacerThread;
};

} // namespace chip::app
