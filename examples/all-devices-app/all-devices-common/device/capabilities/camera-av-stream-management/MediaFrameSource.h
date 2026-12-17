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

#include <lib/support/Span.h>

#include <cstdint>
#include <optional>

namespace chip::app {

/**
 * One encoded H.264 Annex-B video access unit.
 *
 * `streamId` identifies the AVSM video stream, or `std::nullopt` when produced by a single
 * shared encoder feeding multiple allocated streams.
 * `data` is non-owning and valid only for the duration of MediaFrameSink::OnVideoFrame().
 */
struct EncodedVideoFrame
{
    std::optional<uint16_t> streamId;
    uint32_t ptsMs = 0;
    ByteSpan data;
    bool isKeyframe = false;
};

/**
 * One encoded Opus audio frame.
 *
 * `streamId` identifies the AVSM audio stream, or `std::nullopt` when produced by a single
 * shared encoder feeding multiple allocated streams.
 * `data` is non-owning and valid only for the duration of MediaFrameSink::OnAudioFrame().
 */
struct EncodedAudioFrame
{
    std::optional<uint16_t> streamId;
    uint32_t ptsMs = 0;
    ByteSpan data;
};

/**
 * Active or default video stream dimensions and frame rate.
 */
struct VideoStreamFormat
{
    uint16_t width  = 0;
    uint16_t height = 0;
    uint16_t fps    = 0;
};

/**
 * Receiver for encoded media frames produced by a MediaFrameSource.
 *
 * Callbacks may run on a capture, encoding, or pacing thread. Implementations must be
 * thread-safe, non-blocking, and must not call AddMediaSink() or RemoveMediaSink()
 * synchronously from inside a callback.
 */
class MediaFrameSink
{
public:
    virtual ~MediaFrameSink() = default;

    virtual void OnVideoFrame(const EncodedVideoFrame & frame) {}
    virtual void OnAudioFrame(const EncodedAudioFrame & frame) {}
};

/**
 * Platform-agnostic data-plane interface between a camera media pipeline and WebRTC peer connections.
 */
class MediaFrameSource
{
public:
    virtual ~MediaFrameSource() = default;

    /// Registers a sink to receive encoded video/audio frames. Safe to call from any thread.
    virtual void AddMediaSink(MediaFrameSink * sink) = 0;

    /// Unregisters a sink. Safe to call from any thread. Blocks until any in-flight callback
    /// to `sink` returns so the caller may destroy `sink` immediately after this returns.
    virtual void RemoveMediaSink(MediaFrameSink * sink) = 0;

    /// Requests an immediate keyframe (IDR + SPS/PPS) for `videoStreamId`
    /// (`std::nullopt` requests a keyframe for all active video streams).
    /// Safe to call from any thread.
    virtual void RequestKeyframe(std::optional<uint16_t> videoStreamId = std::nullopt) = 0;

    /// Returns format info for `videoStreamId` (`std::nullopt` = primary active or default video
    /// stream), if known by the source. Safe to call from any thread.
    virtual std::optional<VideoStreamFormat> GetVideoStreamFormat(std::optional<uint16_t> videoStreamId = std::nullopt) const
    {
        return std::nullopt;
    }
};

} // namespace chip::app
