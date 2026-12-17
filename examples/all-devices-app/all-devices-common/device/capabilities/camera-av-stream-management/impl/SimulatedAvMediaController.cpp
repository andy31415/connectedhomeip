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
#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvMediaController.h>

#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvClips.h>
#include <device/capabilities/camera-av-stream-management/impl/TestPatternJpeg.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <chrono>

using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip::app {

namespace {

constexpr uint16_t kMinViewportWidth   = 320;
constexpr uint16_t kMinViewportHeight  = 240;
constexpr uint32_t kMinBitRate         = 100000;
constexpr uint32_t kMaxBitRate         = 2000000;
constexpr uint16_t kKeyFrameIntervalMs = 1000;
// Advertise a 64 kbps ceiling so standard Opus AudioStreamAllocate requests (30-64 kbps)
// succeed while streaming the pre-encoded 24 kbps packets.
constexpr uint32_t kAudioBitRate         = 64000;
constexpr uint32_t kMaxContentBufferSize = 4096;
constexpr uint32_t kMaxNetworkBandwidth  = 10000000;
constexpr size_t kAudioCycleTicks        = 100; // 2.0 s at 20 ms/tick (0.2 s tone + 1.8 s silence)

uint32_t NextMonotonicPtsMs(uint32_t nowPtsMs, std::optional<uint32_t> & lastPtsMs)
{
    uint32_t out = nowPtsMs;
    if (lastPtsMs.has_value() && static_cast<int32_t>(out - *lastPtsMs) <= 0)
    {
        out = *lastPtsMs + 1U;
    }
    lastPtsMs = out;
    return out;
}

} // namespace

SimulatedAvMediaController::SimulatedAvMediaController(const Options & options) : mOptions(options), mEpoch(Clock::now()) {}

SimulatedAvMediaController::~SimulatedAvMediaController()
{
    StopPacerThread();
}

void SimulatedAvMediaController::EnsurePacerThreadStartedLocked()
{
    ++mStateVersion;
    if (mPacerThread.joinable())
    {
        mCv.notify_all();
        return;
    }
    const uint64_t generation = ++mPacerGeneration;
    mPacerThread              = std::thread(&SimulatedAvMediaController::PacerLoop, this, generation);
}

void SimulatedAvMediaController::TakePacerThreadLocked(std::thread & outThread)
{
    ++mPacerGeneration;
    ++mStateVersion;
    if (mPacerThread.joinable())
    {
        outThread = std::move(mPacerThread);
    }
    mCv.notify_all();
}

void SimulatedAvMediaController::StopPacerThread()
{
    std::thread threadToJoin;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        TakePacerThreadLocked(threadToJoin);
    }
    if (threadToJoin.joinable())
    {
        threadToJoin.join();
    }
}

CHIP_ERROR SimulatedAvMediaController::StartVideoStream(const VideoStreamStruct & stream)
{
    {
        std::lock_guard<std::mutex> lock(mMutex);
        const auto now = Clock::now();
        auto it        = std::find_if(mVideoStreams.begin(), mVideoStreams.end(),
                                      [id = stream.videoStreamID](const ActiveVideoStream & entry) { return entry.streamId == id; });
        if (it != mVideoStreams.end())
        {
            it->frameIndex        = 0;
            it->keyframeRequested = true;
            it->privacyFrameSent  = false;
            it->nextTick          = now;
        }
        else
        {
            mVideoStreams.push_back(ActiveVideoStream{
                .streamId          = stream.videoStreamID,
                .frameIndex        = 0,
                .keyframeRequested = true,
                .privacyFrameSent  = false,
                .nextTick          = now,
                .lastPtsMs         = mLastVideoPtsMs,
            });
        }
        EnsurePacerThreadStartedLocked();
    }

    ChipLogProgress(AppServer, "SimulatedAvMediaController: started video stream %u (%ux%u @ %ufps)", stream.videoStreamID,
                    SimulatedAvClips::kVideoWidth, SimulatedAvClips::kVideoHeight, SimulatedAvClips::kVideoFps);
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::StopVideoStream(uint16_t streamId)
{
    std::thread threadToJoin;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mVideoStreams.erase(std::remove_if(mVideoStreams.begin(), mVideoStreams.end(),
                                           [streamId](const ActiveVideoStream & entry) { return entry.streamId == streamId; }),
                            mVideoStreams.end());
        if (mVideoStreams.empty() && mAudioStreams.empty())
        {
            TakePacerThreadLocked(threadToJoin);
        }
        else
        {
            ++mStateVersion;
            mCv.notify_all();
        }
    }
    if (threadToJoin.joinable())
    {
        threadToJoin.join();
    }
    ChipLogProgress(AppServer, "SimulatedAvMediaController: stopped video stream %u", streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::StartAudioStream(const AudioStreamStruct & stream)
{
    if (!mOptions.enableAudio)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        const auto now = Clock::now();
        auto it        = std::find_if(mAudioStreams.begin(), mAudioStreams.end(),
                                      [id = stream.audioStreamID](const ActiveAudioStream & entry) { return entry.streamId == id; });
        if (it != mAudioStreams.end())
        {
            it->tickIndex = 0;
            it->nextTick  = now;
        }
        else
        {
            mAudioStreams.push_back(ActiveAudioStream{
                .streamId  = stream.audioStreamID,
                .tickIndex = 0,
                .nextTick  = now,
                .lastPtsMs = mLastAudioPtsMs,
            });
        }
        EnsurePacerThreadStartedLocked();
    }

    ChipLogProgress(AppServer, "SimulatedAvMediaController: started audio stream %u (%lu Hz)", stream.audioStreamID,
                    static_cast<unsigned long>(SimulatedAvClips::kAudioSampleRate));
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::StopAudioStream(uint16_t streamId)
{
    if (!mOptions.enableAudio)
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }

    std::thread threadToJoin;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mAudioStreams.erase(std::remove_if(mAudioStreams.begin(), mAudioStreams.end(),
                                           [streamId](const ActiveAudioStream & entry) { return entry.streamId == streamId; }),
                            mAudioStreams.end());
        if (mVideoStreams.empty() && mAudioStreams.empty())
        {
            TakePacerThreadLocked(threadToJoin);
        }
        else
        {
            ++mStateVersion;
            mCv.notify_all();
        }
    }
    if (threadToJoin.joinable())
    {
        threadToJoin.join();
    }
    ChipLogProgress(AppServer, "SimulatedAvMediaController: stopped audio stream %u", streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::StartSnapshotStream(const SnapshotStreamStruct & stream)
{
    ChipLogProgress(AppServer, "SimulatedAvMediaController: started snapshot stream %u (%ux%u)", stream.snapshotStreamID,
                    stream.maxResolution.width, stream.maxResolution.height);
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::StopSnapshotStream(uint16_t streamId)
{
    ChipLogProgress(AppServer, "SimulatedAvMediaController: stopped snapshot stream %u", streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR SimulatedAvMediaController::CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                                                       ImageSnapshot & outSnapshot)
{
    uint32_t frameIdx = 0;
    bool privacy      = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        frameIdx = mCaptureCount++;
        privacy  = mPrivacyActive;
    }

    outSnapshot.imageCodec = ImageCodecEnum::kJpeg;
    outSnapshot.imageRes   = GenerateTestPatternJpeg(resolution.width, resolution.height, frameIdx, outSnapshot.data, privacy);
    ChipLogProgress(AppServer, "SimulatedAvMediaController: captured %ux%u JPEG snapshot (%u bytes)", outSnapshot.imageRes.width,
                    outSnapshot.imageRes.height, static_cast<unsigned int>(outSnapshot.data.size()));
    return CHIP_NO_ERROR;
}

void SimulatedAvMediaController::OnPrivacyModeChanged(const PrivacyState & privacy)
{
    std::lock_guard<std::mutex> lock(mMutex);
    const bool active = privacy.hardPrivacyModeOn || privacy.softLivestreamPrivacyModeEnabled;
    if (active != mPrivacyActive)
    {
        mPrivacyActive = active;
        const auto now = Clock::now();
        for (auto & v : mVideoStreams)
        {
            v.keyframeRequested = true;
            v.privacyFrameSent  = false;
            v.nextTick          = std::min(v.nextTick, now);
        }
        ++mStateVersion;
        mCv.notify_all();
        ChipLogProgress(AppServer, "SimulatedAvMediaController: privacy mode %s", active ? "ON" : "OFF");
    }
}

std::optional<uint16_t> SimulatedAvMediaController::GetActiveVideoFrameRate() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    return mVideoStreams.empty() ? static_cast<uint16_t>(0) : SimulatedAvClips::kVideoFps;
}

void SimulatedAvMediaController::AddMediaSink(MediaFrameSink * sink)
{
    if (sink == nullptr)
    {
        return;
    }
    mDispatcher.AddSink(sink);
    RequestKeyframe(std::nullopt);
}

void SimulatedAvMediaController::RemoveMediaSink(MediaFrameSink * sink)
{
    mDispatcher.RemoveSink(sink);
}

void SimulatedAvMediaController::RequestKeyframe(std::optional<uint16_t> videoStreamId)
{
    std::lock_guard<std::mutex> lock(mMutex);
    const auto now = Clock::now();
    bool matched   = false;
    for (auto & v : mVideoStreams)
    {
        if (!videoStreamId.has_value() || v.streamId == *videoStreamId)
        {
            v.keyframeRequested = true;
            v.privacyFrameSent  = false;
            v.nextTick          = std::min(v.nextTick, now);
            matched             = true;
        }
    }
    if (matched)
    {
        ++mStateVersion;
        mCv.notify_all();
    }
}

std::optional<VideoStreamFormat> SimulatedAvMediaController::GetVideoStreamFormat(std::optional<uint16_t> /* videoStreamId */) const
{
    return VideoStreamFormat{
        .width  = SimulatedAvClips::kVideoWidth,
        .height = SimulatedAvClips::kVideoHeight,
        .fps    = SimulatedAvClips::kVideoFps,
    };
}

void SimulatedAvMediaController::PacerLoop(uint64_t generation)
{
    constexpr auto kVideoInterval =
        std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(1000000000LL / SimulatedAvClips::kVideoFps));
    constexpr auto kAudioInterval =
        std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(SimulatedAvClips::kAudioFrameMs));

    const ByteSpan bitstream = SimulatedAvClips::VideoBitstream();
    const auto aus           = SimulatedAvClips::VideoAccessUnits();
    const ByteSpan privIdr   = SimulatedAvClips::PrivacyBlackKeyframe();
    const size_t toneCount   = SimulatedAvClips::ToneOpusPacketCount();
    const ByteSpan silence   = SimulatedAvClips::SilenceOpusPacket();

    std::vector<EncodedVideoFrame> pendingVideos;
    std::vector<EncodedAudioFrame> pendingAudios;

    while (true)
    {
        pendingVideos.clear();
        pendingAudios.clear();

        {
            std::unique_lock<std::mutex> lock(mMutex);
            if (mPacerGeneration != generation)
            {
                break;
            }

            const auto now             = Clock::now();
            bool hasNextWake           = false;
            Clock::time_point nextWake = now;
            for (const auto & v : mVideoStreams)
            {
                if (!hasNextWake || v.nextTick < nextWake)
                {
                    nextWake    = v.nextTick;
                    hasNextWake = true;
                }
            }
            for (const auto & a : mAudioStreams)
            {
                if (!hasNextWake || a.nextTick < nextWake)
                {
                    nextWake    = a.nextTick;
                    hasNextWake = true;
                }
            }
            if (!hasNextWake)
            {
                nextWake = now + std::chrono::milliseconds(50);
            }

            if (nextWake > now)
            {
                const uint64_t seenVersion = mStateVersion;
                mCv.wait_until(lock, nextWake,
                               [this, generation, seenVersion]() { return mPacerGeneration != generation || mStateVersion != seenVersion; });
                if (mPacerGeneration != generation)
                {
                    break;
                }
                continue;
            }

            const bool privacy = mPrivacyActive;

            for (auto & v : mVideoStreams)
            {
                if (now < v.nextTick)
                {
                    continue;
                }
                const Clock::time_point tickTime = v.nextTick;
                v.nextTick += kVideoInterval;
                if (v.nextTick < now)
                {
                    v.nextTick = now + kVideoInterval;
                }
                const uint32_t tickPtsMs =
                    static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(tickTime - mEpoch).count());

                if (privacy)
                {
                    if (!v.privacyFrameSent || v.keyframeRequested || (v.frameIndex % SimulatedAvClips::kVideoFps) == 0)
                    {
                        const uint32_t ptsMs = NextMonotonicPtsMs(tickPtsMs, v.lastPtsMs);
                        if (!mLastVideoPtsMs.has_value() || ptsMs > *mLastVideoPtsMs)
                        {
                            mLastVideoPtsMs = ptsMs;
                        }
                        pendingVideos.push_back({ v.streamId, ptsMs, privIdr, true });
                        v.privacyFrameSent  = true;
                        v.keyframeRequested = false;
                    }
                    v.frameIndex = (v.frameIndex + 1) % aus.size();
                }
                else
                {
                    if (v.keyframeRequested)
                    {
                        v.frameIndex        = 0;
                        v.keyframeRequested = false;
                    }
                    const auto & au      = aus[v.frameIndex];
                    const uint32_t ptsMs = NextMonotonicPtsMs(tickPtsMs, v.lastPtsMs);
                    if (!mLastVideoPtsMs.has_value() || ptsMs > *mLastVideoPtsMs)
                    {
                        mLastVideoPtsMs = ptsMs;
                    }
                    pendingVideos.push_back({ v.streamId, ptsMs, bitstream.SubSpan(au.offset, au.size), au.isKeyframe });
                    v.frameIndex = (v.frameIndex + 1) % aus.size();
                }
            }

            for (auto & a : mAudioStreams)
            {
                if (now < a.nextTick)
                {
                    continue;
                }
                const Clock::time_point tickTime = a.nextTick;
                a.nextTick += kAudioInterval;
                if (a.nextTick < now)
                {
                    a.nextTick = now + kAudioInterval;
                }
                const uint32_t tickPtsMs =
                    static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(tickTime - mEpoch).count());
                const size_t pos     = a.tickIndex % kAudioCycleTicks;
                a.tickIndex++;
                const ByteSpan pkt   = (!privacy && pos < toneCount) ? SimulatedAvClips::ToneOpusPacket(pos) : silence;
                const uint32_t ptsMs = NextMonotonicPtsMs(tickPtsMs, a.lastPtsMs);
                if (!mLastAudioPtsMs.has_value() || ptsMs > *mLastAudioPtsMs)
                {
                    mLastAudioPtsMs = ptsMs;
                }
                pendingAudios.push_back({ a.streamId, ptsMs, pkt });
            }
        }

        if (mDispatcher.HasSinks())
        {
            for (const auto & pv : pendingVideos)
            {
                mDispatcher.DispatchVideo(pv);
            }
            for (const auto & pa : pendingAudios)
            {
                mDispatcher.DispatchAudio(pa);
            }
        }
    }
}

CameraMediaCapabilities SimulatedAvMediaController::GetCapabilities() const
{
    CameraMediaCapabilities caps;
    caps.video = CameraMediaCapabilities::Video{
        .sensorWidth        = SimulatedAvClips::kVideoWidth,
        .sensorHeight       = SimulatedAvClips::kVideoHeight,
        .minWidth           = kMinViewportWidth,
        .minHeight          = kMinViewportHeight,
        .maxFps             = SimulatedAvClips::kVideoFps,
        .minBitRate         = kMinBitRate,
        .maxBitRate         = kMaxBitRate,
        .keyFrameIntervalMs = kKeyFrameIntervalMs,
    };
    if (mOptions.enableAudio)
    {
        caps.audio = CameraMediaCapabilities::Audio{
            .sampleRate = SimulatedAvClips::kAudioSampleRate,
            .bitRate    = kAudioBitRate,
            .channels   = 1,
            .bitDepth   = 16,
        };
    }
    caps.snapshot = CameraMediaCapabilities::Snapshot{
        .minWidth  = kMinViewportWidth,
        .minHeight = kMinViewportHeight,
        .maxWidth  = SimulatedAvClips::kVideoWidth,
        .maxHeight = SimulatedAvClips::kVideoHeight,
        .maxFps    = SimulatedAvClips::kVideoFps,
        .quality   = 80,
    };
    caps.supportsPrivacy        = true;
    caps.supportsRecordingUsage = true;
    caps.maxContentBufferSize   = kMaxContentBufferSize;
    caps.maxNetworkBandwidth    = kMaxNetworkBandwidth;
    return caps;
}

} // namespace chip::app
