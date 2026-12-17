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
#include <device/capabilities/camera-av-stream-management/MediaFrameDispatcher.h>

#include <algorithm>

namespace chip::app {

void MediaFrameDispatcher::AddSink(MediaFrameSink * sink)
{
    if (sink == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    if (std::find(mSinks.begin(), mSinks.end(), sink) == mSinks.end())
    {
        mSinks.push_back(sink);
        mSinkCount.store(mSinks.size(), std::memory_order_release);
    }
}

void MediaFrameDispatcher::RemoveSink(MediaFrameSink * sink)
{
    if (sink == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    mSinks.erase(std::remove(mSinks.begin(), mSinks.end(), sink), mSinks.end());
    mSinkCount.store(mSinks.size(), std::memory_order_release);
}

void MediaFrameDispatcher::DispatchVideo(const EncodedVideoFrame & frame)
{
    std::lock_guard<std::mutex> lock(mMutex);
    for (MediaFrameSink * sink : mSinks)
    {
        sink->OnVideoFrame(frame);
    }
}

void MediaFrameDispatcher::DispatchAudio(const EncodedAudioFrame & frame)
{
    std::lock_guard<std::mutex> lock(mMutex);
    for (MediaFrameSink * sink : mSinks)
    {
        sink->OnAudioFrame(frame);
    }
}

bool MediaFrameDispatcher::HasSinks() const
{
    return mSinkCount.load(std::memory_order_acquire) != 0;
}

} // namespace chip::app
