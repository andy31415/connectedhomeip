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

#include <device/capabilities/camera-av-stream-management/MediaFrameSource.h>

#include <atomic>
#include <cstddef>
#include <mutex>
#include <vector>

namespace chip::app {

/**
 * Thread-safe MediaFrameSink registry and dispatcher.
 *
 * Lock contract: DispatchVideo() and DispatchAudio() hold an internal mutex across sink
 * callbacks so RemoveSink() blocks until any in-flight callback to that sink has returned.
 * Callers must not hold pipeline/control locks across Dispatch* if AddSink()/RemoveSink()
 * can be invoked under those locks, and sinks must not call AddSink()/RemoveSink() from
 * inside a callback.
 */
class MediaFrameDispatcher
{
public:
    void AddSink(MediaFrameSink * sink);
    void RemoveSink(MediaFrameSink * sink);
    void DispatchVideo(const EncodedVideoFrame & frame);
    void DispatchAudio(const EncodedAudioFrame & frame);
    bool HasSinks() const;

private:
    mutable std::mutex mMutex;
    std::vector<MediaFrameSink *> mSinks;
    std::atomic<size_t> mSinkCount{ 0 };
};

} // namespace chip::app
