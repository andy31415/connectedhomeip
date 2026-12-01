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
#include <device/capabilities/camera-av-stream-management/impl/LoggingAVStreamManagementDelegate.h>

#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <iterator>

using namespace chip::app::Clusters::CameraAvStreamManagement;
using chip::Protocols::InteractionModel::Status;

namespace chip {
namespace app {

namespace {

// Minimal valid 1x1 JPEG image returned by CaptureSnapshot().
constexpr uint8_t kDummyJpegImage[] = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
    0xFF, 0xDB, 0x00, 0x43, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x01, 0x00, 0x01, 0x03, 0x01,
    0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
    0x0B, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xF2, 0x8A, 0x28, 0xFF, 0xD9,
};

} // namespace

Status LoggingAVStreamManagementDelegate::VideoStreamAllocate(const VideoStreamStruct & allocateArgs, uint16_t & outStreamID)
{
    if (mSnapshotOnly)
    {
        return Status::UnsupportedCommand;
    }

    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    if (auto reusableId = cluster->GetReusableVideoStreamId(allocateArgs); reusableId.has_value())
    {
        outStreamID = *reusableId;
        return Status::Success;
    }

    uint32_t candidatePixelRate =
        static_cast<uint32_t>(allocateArgs.maxFrameRate) * allocateArgs.maxResolution.width * allocateArgs.maxResolution.height;
    if (!cluster->IsResourceAvailableForStreamAllocation(candidatePixelRate, /* encoderRequired = */ true))
    {
        return Status::ResourceExhausted;
    }

    outStreamID = mNextVideoStreamId++;
    ChipLogProgress(AppServer, "%s: Allocated video stream %u (%ux%u @ %ufps)", mLogTag, outStreamID,
                    allocateArgs.maxResolution.width, allocateArgs.maxResolution.height, allocateArgs.maxFrameRate);
    return Status::Success;
}

void LoggingAVStreamManagementDelegate::OnVideoStreamAllocated(const VideoStreamStruct & allocatedStream,
                                                               StreamAllocationAction action)
{
    if (mSnapshotOnly)
    {
        return;
    }
    ChipLogProgress(AppServer, "%s: Video stream %u ready (action=%u)", mLogTag, allocatedStream.videoStreamID,
                    static_cast<unsigned>(action));
}

Status LoggingAVStreamManagementDelegate::VideoStreamModify(uint16_t streamID, Optional<bool> waterMarkEnabled,
                                                            Optional<bool> osdEnabled)
{
    if (mSnapshotOnly)
    {
        return Status::UnsupportedCommand;
    }

    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedVideoStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [streamID](const VideoStreamStruct & s) { return s.videoStreamID == streamID; });
    VerifyOrReturnError(found, Status::NotFound);

    ChipLogProgress(AppServer, "%s: Modified video stream %u", mLogTag, streamID);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::VideoStreamDeallocate(uint16_t streamID)
{
    if (mSnapshotOnly)
    {
        return Status::UnsupportedCommand;
    }

    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedVideoStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [streamID](const VideoStreamStruct & s) { return s.videoStreamID == streamID; });
    VerifyOrReturnError(found, Status::NotFound);

    ChipLogProgress(AppServer, "%s: Deallocated video stream %u", mLogTag, streamID);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::AudioStreamAllocate(const AudioStreamStruct & allocateArgs, uint16_t & outStreamID)
{
    if (mSnapshotOnly)
    {
        return Status::UnsupportedCommand;
    }

    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & micCaps = cluster->GetMicrophoneCapabilities();
    if (allocateArgs.channelCount > micCaps.maxNumberOfChannels)
    {
        return Status::DynamicConstraintError;
    }

    bool codecSupported = std::any_of(micCaps.supportedCodecs.begin(), micCaps.supportedCodecs.end(),
                                      [&](AudioCodecEnum codec) { return codec == allocateArgs.audioCodec; });
    bool rateSupported  = std::any_of(micCaps.supportedSampleRates.begin(), micCaps.supportedSampleRates.end(),
                                      [&](uint32_t rate) { return rate == allocateArgs.sampleRate; });
    bool depthSupported = std::any_of(micCaps.supportedBitDepths.begin(), micCaps.supportedBitDepths.end(),
                                      [&](uint8_t depth) { return depth == allocateArgs.bitDepth; });
    if (!codecSupported || !rateSupported || !depthSupported)
    {
        return Status::DynamicConstraintError;
    }

    outStreamID = mNextAudioStreamId++;
    ChipLogProgress(AppServer, "%s: Allocated audio stream %u", mLogTag, outStreamID);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::AudioStreamDeallocate(uint16_t streamID)
{
    if (mSnapshotOnly)
    {
        return Status::UnsupportedCommand;
    }

    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedAudioStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [streamID](const AudioStreamStruct & s) { return s.audioStreamID == streamID; });
    VerifyOrReturnError(found, Status::NotFound);

    ChipLogProgress(AppServer, "%s: Deallocated audio stream %u", mLogTag, streamID);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::SnapshotStreamAllocate(const SnapshotStreamAllocateArgs & allocateArgs,
                                                                 uint16_t & outStreamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    if (auto reusableId = cluster->GetReusableSnapshotStreamId(allocateArgs); reusableId.has_value())
    {
        outStreamID = *reusableId;
        ChipLogProgress(AppServer, "%s: Reusing snapshot stream %u", mLogTag, outStreamID);
        return Status::Success;
    }

    if (allocateArgs.encodedPixels)
    {
        uint32_t candidatePixelRate =
            static_cast<uint32_t>(allocateArgs.maxFrameRate) * allocateArgs.maxResolution.width * allocateArgs.maxResolution.height;
        if (!cluster->IsResourceAvailableForStreamAllocation(candidatePixelRate, allocateArgs.hardwareEncoder))
        {
            return Status::ResourceExhausted;
        }
    }

    outStreamID = mNextSnapshotStreamId++;
    ChipLogProgress(AppServer, "%s: Allocated snapshot stream %u (%ux%u @ %ufps)", mLogTag, outStreamID,
                    allocateArgs.maxResolution.width, allocateArgs.maxResolution.height, allocateArgs.maxFrameRate);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::SnapshotStreamModify(uint16_t streamID, Optional<bool> waterMarkEnabled,
                                                               Optional<bool> osdEnabled)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedSnapshotStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [streamID](const SnapshotStreamStruct & s) { return s.snapshotStreamID == streamID; });
    VerifyOrReturnError(found, Status::NotFound);

    ChipLogProgress(AppServer, "%s: Modified snapshot stream %u", mLogTag, streamID);
    return Status::Success;
}

Status LoggingAVStreamManagementDelegate::SnapshotStreamDeallocate(uint16_t streamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedSnapshotStreams();
    bool found           = std::any_of(streams.begin(), streams.end(),
                                       [streamID](const SnapshotStreamStruct & s) { return s.snapshotStreamID == streamID; });
    VerifyOrReturnError(found, Status::NotFound);

    ChipLogProgress(AppServer, "%s: Deallocated snapshot stream %u", mLogTag, streamID);
    return Status::Success;
}

void LoggingAVStreamManagementDelegate::OnStreamUsagePrioritiesChanged()
{
    ChipLogProgress(AppServer, "%s: StreamUsagePriorities changed", mLogTag);
}

void LoggingAVStreamManagementDelegate::OnAttributeChanged(AttributeId attributeId)
{
    ChipLogProgress(AppServer, "%s: Attribute changed " ChipLogFormatMEI, mLogTag, ChipLogValueMEI(attributeId));
}

Status LoggingAVStreamManagementDelegate::CaptureSnapshot(const DataModel::Nullable<uint16_t> streamID,
                                                          const VideoResolutionStruct & resolution,
                                                          ImageSnapshot & outImageSnapshot)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, Status::Failure);

    const auto & streams = cluster->GetAllocatedSnapshotStreams();
    VerifyOrReturnError(!streams.empty(), Status::NotFound);

    const SnapshotStreamStruct * targetStream = &streams.front();
    if (!streamID.IsNull())
    {
        auto it = std::find_if(streams.begin(), streams.end(),
                               [id = streamID.Value()](const SnapshotStreamStruct & s) { return s.snapshotStreamID == id; });
        VerifyOrReturnError(it != streams.end(), Status::NotFound);
        targetStream = &(*it);
    }

    outImageSnapshot.imageCodec = targetStream->imageCodec;
    outImageSnapshot.imageRes   = resolution;
    outImageSnapshot.data.assign(std::begin(kDummyJpegImage), std::end(kDummyJpegImage));

    ChipLogProgress(AppServer, "%s: Captured dummy snapshot (%ux%u, %u bytes)", mLogTag, outImageSnapshot.imageRes.width,
                    outImageSnapshot.imageRes.height, static_cast<unsigned>(outImageSnapshot.data.size()));
    return Status::Success;
}

CHIP_ERROR LoggingAVStreamManagementDelegate::PersistentAttributesLoadedCallback()
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_NO_ERROR);

    if (!mSnapshotOnly)
    {
        for (const auto & stream : cluster->GetAllocatedVideoStreams())
        {
            if (stream.videoStreamID >= mNextVideoStreamId)
            {
                mNextVideoStreamId = static_cast<uint16_t>(stream.videoStreamID + 1);
            }
        }
        for (const auto & stream : cluster->GetAllocatedAudioStreams())
        {
            if (stream.audioStreamID >= mNextAudioStreamId)
            {
                mNextAudioStreamId = static_cast<uint16_t>(stream.audioStreamID + 1);
            }
        }
    }
    for (const auto & stream : cluster->GetAllocatedSnapshotStreams())
    {
        if (stream.snapshotStreamID >= mNextSnapshotStreamId)
        {
            mNextSnapshotStreamId = static_cast<uint16_t>(stream.snapshotStreamID + 1);
        }
    }
    return CHIP_NO_ERROR;
}

const std::vector<VideoStreamStruct> & LoggingAVStreamManagementDelegate::GetAllocatedVideoStreams() const
{
    if (!mSnapshotOnly)
    {
        if (auto * cluster = GetCameraAVStreamManagementCluster(); cluster != nullptr)
        {
            return cluster->GetAllocatedVideoStreams();
        }
    }
    static const std::vector<VideoStreamStruct> kEmptyVideoStreams;
    return kEmptyVideoStreams;
}

const std::vector<AudioStreamStruct> & LoggingAVStreamManagementDelegate::GetAllocatedAudioStreams() const
{
    if (!mSnapshotOnly)
    {
        if (auto * cluster = GetCameraAVStreamManagementCluster(); cluster != nullptr)
        {
            return cluster->GetAllocatedAudioStreams();
        }
    }
    static const std::vector<AudioStreamStruct> kEmptyAudioStreams;
    return kEmptyAudioStreams;
}

} // namespace app
} // namespace chip
