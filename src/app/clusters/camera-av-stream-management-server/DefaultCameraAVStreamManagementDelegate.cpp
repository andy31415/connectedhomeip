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

#include <app/MessageDef/StatusIB.h>
#include <app/clusters/camera-av-stream-management-server/DefaultCameraAVStreamManagementDelegate.h>
#include <clusters/CameraAvStreamManagement/Ids.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>

#include <algorithm>
#include <limits>
#include <optional>

using chip::Protocols::InteractionModel::Status;

namespace chip {
namespace app {
namespace Clusters {
namespace CameraAvStreamManagement {

namespace {

std::optional<bool> ToStdOptional(const Optional<bool> & opt)
{
    return opt.HasValue() ? std::make_optional(opt.Value()) : std::nullopt;
}

} // namespace

DefaultCameraAVStreamManagementDelegate::DefaultCameraAVStreamManagementDelegate(CameraMediaController & mediaController,
                                                                                 Config config) :
    mMediaController(mediaController), mPrivacyObserver(config.privacyObserver),
    mSnapshotTemplates(std::move(config.availableSnapshotStreams))
{
    mVideoStreams.reserve(config.availableVideoStreams.size());
    for (const auto & stream : config.availableVideoStreams)
    {
        mVideoStreams.push_back({ stream, false, false });
    }

    mAudioStreams.reserve(config.availableAudioStreams.size());
    for (const auto & stream : config.availableAudioStreams)
    {
        mAudioStreams.push_back({ stream, false, false });
    }
}

DefaultCameraAVStreamManagementDelegate::~DefaultCameraAVStreamManagementDelegate()
{
    Shutdown();
}

void DefaultCameraAVStreamManagementDelegate::Shutdown()
{
    for (auto & entry : mVideoStreams)
    {
        if (entry.isStarted)
        {
            LogErrorOnFailure(mMediaController.StopVideoStream(entry.params.videoStreamID));
            entry.isStarted = false;
        }
        entry.isAllocated = false;
    }

    for (auto & entry : mAudioStreams)
    {
        if (entry.isStarted)
        {
            LogErrorOnFailure(mMediaController.StopAudioStream(entry.params.audioStreamID));
            entry.isStarted = false;
        }
        entry.isAllocated = false;
    }

    for (uint16_t streamId : mStartedSnapshotStreamIds)
    {
        LogErrorOnFailure(mMediaController.StopSnapshotStream(streamId));
    }
    mStartedSnapshotStreamIds.clear();
}

bool DefaultCameraAVStreamManagementDelegate::IsSnapshotStreamStarted(uint16_t streamId) const
{
    return std::find(mStartedSnapshotStreamIds.begin(), mStartedSnapshotStreamIds.end(), streamId) !=
        mStartedSnapshotStreamIds.end();
}

void DefaultCameraAVStreamManagementDelegate::MarkSnapshotStreamStarted(uint16_t streamId)
{
    if (!IsSnapshotStreamStarted(streamId))
    {
        mStartedSnapshotStreamIds.push_back(streamId);
    }
}

void DefaultCameraAVStreamManagementDelegate::MarkSnapshotStreamStopped(uint16_t streamId)
{
    mStartedSnapshotStreamIds.erase(std::remove(mStartedSnapshotStreamIds.begin(), mStartedSnapshotStreamIds.end(), streamId),
                                    mStartedSnapshotStreamIds.end());
}

bool DefaultCameraAVStreamManagementDelegate::IsVideoStreamCompatible(const VideoStreamStruct & candidate,
                                                                      const VideoStreamStruct & requested)
{
    return candidate.videoCodec == requested.videoCodec && candidate.minFrameRate <= requested.minFrameRate &&
        candidate.maxFrameRate >= requested.maxFrameRate && candidate.minResolution.width <= requested.minResolution.width &&
        candidate.minResolution.height <= requested.minResolution.height &&
        candidate.maxResolution.width >= requested.maxResolution.width &&
        candidate.maxResolution.height >= requested.maxResolution.height && candidate.minBitRate <= requested.minBitRate &&
        candidate.maxBitRate >= requested.maxBitRate && requested.keyFrameInterval <= kMaxKeyFrameIntervalMaxValue;
}

bool DefaultCameraAVStreamManagementDelegate::IsAudioStreamCompatible(const AudioStreamStruct & candidate,
                                                                      const AudioStreamStruct & requested)
{
    return candidate.audioCodec == requested.audioCodec && candidate.channelCount >= requested.channelCount &&
        candidate.sampleRate >= requested.sampleRate && candidate.bitRate >= requested.bitRate &&
        candidate.bitDepth >= requested.bitDepth;
}

bool DefaultCameraAVStreamManagementDelegate::IsAudioStreamReusable(const AudioStreamStruct & allocated,
                                                                    const AudioStreamStruct & requested)
{
    return allocated.audioCodec == requested.audioCodec && allocated.channelCount == requested.channelCount &&
        allocated.sampleRate == requested.sampleRate && allocated.bitRate == requested.bitRate &&
        allocated.bitDepth == requested.bitDepth;
}

bool DefaultCameraAVStreamManagementDelegate::IsSnapshotStreamCompatible(const SnapshotStreamStruct & candidate,
                                                                         const SnapshotStreamAllocateArgs & requested)
{
    return candidate.imageCodec == requested.imageCodec && candidate.frameRate >= requested.maxFrameRate &&
        candidate.minResolution.width <= requested.minResolution.width &&
        candidate.minResolution.height <= requested.minResolution.height &&
        candidate.maxResolution.width >= requested.maxResolution.width &&
        candidate.maxResolution.height >= requested.maxResolution.height;
}

PrivacyState DefaultCameraAVStreamManagementDelegate::BuildPrivacyState(const CameraAVStreamManagementCluster & cluster)
{
    return PrivacyState{
        .hardPrivacyModeOn                = cluster.GetHardPrivacyModeOn(),
        .softLivestreamPrivacyModeEnabled = cluster.GetSoftLivestreamPrivacyModeEnabled(),
        .softRecordingPrivacyModeEnabled  = cluster.GetSoftRecordingPrivacyModeEnabled(),
    };
}

void DefaultCameraAVStreamManagementDelegate::SyncCurrentFrameRate()
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    if (cluster == nullptr || !cluster->HasFeature(Feature::kVideo))
    {
        return;
    }

    std::optional<uint16_t> fps = mMediaController.GetActiveVideoFrameRate();
    if (fps.has_value())
    {
        LogErrorOnFailure(cluster->SetCurrentFrameRate(fps.value()));
    }
}

Status DefaultCameraAVStreamManagementDelegate::VideoStreamAllocate(const VideoStreamStruct & allocateArgs, uint16_t & outStreamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnValue(cluster != nullptr, Status::Failure);

    const bool supported = std::any_of(mVideoStreams.begin(), mVideoStreams.end(), [&](const VideoEntry & entry) {
        return IsVideoStreamCompatible(entry.params, allocateArgs);
    });
    if (!supported)
    {
        return Status::DynamicConstraintError;
    }

    std::optional<uint16_t> reusableStreamId = cluster->GetReusableVideoStreamId(allocateArgs);
    if (reusableStreamId.has_value())
    {
        outStreamID = reusableStreamId.value();
        return Status::Success;
    }

    for (auto & entry : mVideoStreams)
    {
        if (entry.isAllocated || !IsVideoStreamCompatible(entry.params, allocateArgs))
        {
            continue;
        }

        uint64_t candidateEncodedPixelRate =
            static_cast<uint64_t>(allocateArgs.maxFrameRate) * allocateArgs.maxResolution.height * allocateArgs.maxResolution.width;
        if (candidateEncodedPixelRate > std::numeric_limits<uint32_t>::max() ||
            !cluster->IsResourceAvailableForStreamAllocation(static_cast<uint32_t>(candidateEncodedPixelRate),
                                                             /* encoderRequired = */ true))
        {
            return Status::ResourceExhausted;
        }

        VideoStreamStruct streamToStart = allocateArgs;
        streamToStart.videoStreamID     = entry.params.videoStreamID;
        CHIP_ERROR err                  = mMediaController.StartVideoStream(streamToStart);
        if (err != CHIP_NO_ERROR)
        {
            ChipLogError(Camera, "AVSM delegate: StartVideoStream(%u) failed: %" CHIP_ERROR_FORMAT, streamToStart.videoStreamID,
                         err.Format());
            return Status::Failure;
        }

        entry.isAllocated = true;
        entry.isStarted   = true;
        outStreamID       = entry.params.videoStreamID;
        SyncCurrentFrameRate();
        return Status::Success;
    }

    return Status::ResourceExhausted;
}

void DefaultCameraAVStreamManagementDelegate::OnVideoStreamAllocated(const VideoStreamStruct & allocatedStream,
                                                                     StreamAllocationAction action)
{
    auto it = std::find_if(mVideoStreams.begin(), mVideoStreams.end(),
                           [&](const VideoEntry & entry) { return entry.params.videoStreamID == allocatedStream.videoStreamID; });

    switch (action)
    {
    case StreamAllocationAction::kNewAllocation:
        // VideoStreamAllocate already starts newly allocated streams so errors propagate to the caller.
        if (it != mVideoStreams.end() && !it->isStarted)
        {
            CHIP_ERROR err = mMediaController.StartVideoStream(allocatedStream);
            if (err == CHIP_NO_ERROR)
            {
                it->isStarted = true;
                SyncCurrentFrameRate();
            }
            else
            {
                ChipLogError(Camera, "AVSM delegate: StartVideoStream(%u) failed: %" CHIP_ERROR_FORMAT,
                             allocatedStream.videoStreamID, err.Format());
            }
        }
        break;

    case StreamAllocationAction::kModification:
        if (it != mVideoStreams.end() && it->isAllocated)
        {
            if (it->isStarted)
            {
                CHIP_ERROR stopErr = mMediaController.StopVideoStream(allocatedStream.videoStreamID);
                if (stopErr != CHIP_NO_ERROR)
                {
                    ChipLogError(Camera, "AVSM delegate: StopVideoStream(%u) during modify failed: %" CHIP_ERROR_FORMAT,
                                 allocatedStream.videoStreamID, stopErr.Format());
                }
            }
            CHIP_ERROR startErr = mMediaController.StartVideoStream(allocatedStream);
            if (startErr != CHIP_NO_ERROR)
            {
                ChipLogError(Camera, "AVSM delegate: StartVideoStream(%u) during modify failed: %" CHIP_ERROR_FORMAT,
                             allocatedStream.videoStreamID, startErr.Format());
                it->isStarted = false;
            }
            else
            {
                it->isStarted = true;
            }
            SyncCurrentFrameRate();
        }
        break;

    case StreamAllocationAction::kReuse:
        break;
    }
}

Status DefaultCameraAVStreamManagementDelegate::VideoStreamModify(uint16_t streamID, Optional<bool> waterMarkEnabled,
                                                                  Optional<bool> osdEnabled)
{
    for (auto & entry : mVideoStreams)
    {
        if (entry.params.videoStreamID == streamID && entry.isAllocated)
        {
            CHIP_ERROR err =
                mMediaController.OnVideoStreamModified(streamID, ToStdOptional(waterMarkEnabled), ToStdOptional(osdEnabled));
            if (err != CHIP_NO_ERROR)
            {
                ChipLogError(Camera, "AVSM delegate: OnVideoStreamModified(%u) failed: %" CHIP_ERROR_FORMAT, streamID,
                             err.Format());
                return err.IsIMStatus() ? StatusIB(err).mStatus : Status::Failure;
            }
            return Status::Success;
        }
    }

    return Status::NotFound;
}

Status DefaultCameraAVStreamManagementDelegate::VideoStreamDeallocate(uint16_t streamID)
{
    for (auto & entry : mVideoStreams)
    {
        if (entry.params.videoStreamID == streamID && entry.isAllocated)
        {
            if (entry.isStarted)
            {
                CHIP_ERROR err = mMediaController.StopVideoStream(streamID);
                if (err != CHIP_NO_ERROR)
                {
                    ChipLogError(Camera, "AVSM delegate: StopVideoStream(%u) failed: %" CHIP_ERROR_FORMAT, streamID, err.Format());
                    return Status::Failure;
                }
            }
            entry.isAllocated = false;
            entry.isStarted   = false;
            SyncCurrentFrameRate();
            return Status::Success;
        }
    }

    return Status::NotFound;
}

Status DefaultCameraAVStreamManagementDelegate::AudioStreamAllocate(const AudioStreamStruct & allocateArgs, uint16_t & outStreamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnValue(cluster != nullptr, Status::Failure);

    const bool supported = std::any_of(mAudioStreams.begin(), mAudioStreams.end(), [&](const AudioEntry & entry) {
        return IsAudioStreamCompatible(entry.params, allocateArgs);
    });
    if (!supported)
    {
        return Status::DynamicConstraintError;
    }

    for (const auto & allocated : cluster->GetAllocatedAudioStreams())
    {
        if (IsAudioStreamReusable(allocated, allocateArgs))
        {
            outStreamID = allocated.audioStreamID;
            return Status::Success;
        }
    }

    for (auto & entry : mAudioStreams)
    {
        if (entry.isAllocated || !IsAudioStreamCompatible(entry.params, allocateArgs))
        {
            continue;
        }

        AudioStreamStruct streamToStart = allocateArgs;
        streamToStart.audioStreamID     = entry.params.audioStreamID;
        CHIP_ERROR err                  = mMediaController.StartAudioStream(streamToStart);
        if (err != CHIP_NO_ERROR)
        {
            ChipLogError(Camera, "AVSM delegate: StartAudioStream(%u) failed: %" CHIP_ERROR_FORMAT, streamToStart.audioStreamID,
                         err.Format());
            return Status::Failure;
        }
        entry.isAllocated = true;
        entry.isStarted   = true;
        outStreamID       = entry.params.audioStreamID;
        return Status::Success;
    }

    return Status::ResourceExhausted;
}

Status DefaultCameraAVStreamManagementDelegate::AudioStreamDeallocate(uint16_t streamID)
{
    for (auto & entry : mAudioStreams)
    {
        if (entry.params.audioStreamID == streamID && entry.isAllocated)
        {
            if (entry.isStarted)
            {
                CHIP_ERROR err = mMediaController.StopAudioStream(streamID);
                if (err != CHIP_NO_ERROR)
                {
                    ChipLogError(Camera, "AVSM delegate: StopAudioStream(%u) failed: %" CHIP_ERROR_FORMAT, streamID, err.Format());
                    return Status::Failure;
                }
            }
            entry.isAllocated = false;
            entry.isStarted   = false;
            return Status::Success;
        }
    }

    return Status::NotFound;
}

CHIP_ERROR DefaultCameraAVStreamManagementDelegate::AllocateNextSnapshotStreamId(uint16_t & outStreamId) const
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    const auto & allocatedSnapshots = cluster->GetAllocatedSnapshotStreams();
    VerifyOrReturnError(allocatedSnapshots.size() < CHIP_CONFIG_MAX_NUM_CAMERA_SNAPSHOT_STREAMS, CHIP_ERROR_NO_MEMORY);
    auto isUsed                     = [&](uint16_t id) {
        return std::any_of(allocatedSnapshots.begin(), allocatedSnapshots.end(),
                           [id](const SnapshotStreamStruct & s) { return s.snapshotStreamID == id; });
    };

    for (const auto & tmpl : mSnapshotTemplates)
    {
        if (!isUsed(tmpl.snapshotStreamID))
        {
            outStreamId = tmpl.snapshotStreamID;
            return CHIP_NO_ERROR;
        }
    }

    for (uint32_t candidate = 0; candidate <= std::numeric_limits<uint16_t>::max(); ++candidate)
    {
        uint16_t id = static_cast<uint16_t>(candidate);
        if (!isUsed(id))
        {
            outStreamId = id;
            return CHIP_NO_ERROR;
        }
    }

    return CHIP_ERROR_NO_MEMORY;
}

Status DefaultCameraAVStreamManagementDelegate::SnapshotStreamAllocate(const SnapshotStreamAllocateArgs & allocateArgs,
                                                                       uint16_t & outStreamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnValue(cluster != nullptr, Status::Failure);

    const bool supported =
        std::any_of(mSnapshotTemplates.begin(), mSnapshotTemplates.end(),
                    [&](const SnapshotStreamStruct & tmpl) { return IsSnapshotStreamCompatible(tmpl, allocateArgs); });
    if (!supported)
    {
        return Status::DynamicConstraintError;
    }

    std::optional<uint16_t> reusableStreamId = cluster->GetReusableSnapshotStreamId(allocateArgs);
    if (reusableStreamId.has_value())
    {
        outStreamID = reusableStreamId.value();
        for (const auto & existing : cluster->GetAllocatedSnapshotStreams())
        {
            if (existing.snapshotStreamID == outStreamID)
            {
                SnapshotStreamStruct updated = existing;
                updated.minResolution.width  = std::max(existing.minResolution.width, allocateArgs.minResolution.width);
                updated.minResolution.height = std::max(existing.minResolution.height, allocateArgs.minResolution.height);
                updated.maxResolution.width  = std::min(existing.maxResolution.width, allocateArgs.maxResolution.width);
                updated.maxResolution.height = std::min(existing.maxResolution.height, allocateArgs.maxResolution.height);

                const bool resolutionChanged = (updated.minResolution.width != existing.minResolution.width ||
                                                updated.minResolution.height != existing.minResolution.height ||
                                                updated.maxResolution.width != existing.maxResolution.width ||
                                                updated.maxResolution.height != existing.maxResolution.height);
                if (resolutionChanged)
                {
                    if (IsSnapshotStreamStarted(outStreamID))
                    {
                        if (mMediaController.StopSnapshotStream(outStreamID) != CHIP_NO_ERROR)
                        {
                            return Status::Failure;
                        }
                        MarkSnapshotStreamStopped(outStreamID);
                    }
                    if (mMediaController.StartSnapshotStream(updated) != CHIP_NO_ERROR)
                    {
                        if (mMediaController.StartSnapshotStream(existing) == CHIP_NO_ERROR)
                        {
                            MarkSnapshotStreamStarted(outStreamID);
                        }
                        else
                        {
                            ChipLogError(Camera, "AVSM delegate: rollback StartSnapshotStream(%u) failed", outStreamID);
                        }
                        return Status::Failure;
                    }
                    MarkSnapshotStreamStarted(outStreamID);
                }
                break;
            }
        }
        return Status::Success;
    }

    uint64_t candidateEncodedPixelRate = 0;
    bool encoderRequired               = false;
    if (allocateArgs.encodedPixels)
    {
        candidateEncodedPixelRate =
            static_cast<uint64_t>(allocateArgs.maxFrameRate) * allocateArgs.maxResolution.height * allocateArgs.maxResolution.width;
        encoderRequired = allocateArgs.hardwareEncoder;
    }

    if (candidateEncodedPixelRate > std::numeric_limits<uint32_t>::max() ||
        !cluster->IsResourceAvailableForStreamAllocation(static_cast<uint32_t>(candidateEncodedPixelRate), encoderRequired))
    {
        return Status::ResourceExhausted;
    }

    uint16_t newStreamId = 0;
    if (AllocateNextSnapshotStreamId(newStreamId) != CHIP_NO_ERROR)
    {
        return Status::ResourceExhausted;
    }

    SnapshotStreamStruct newStream;
    newStream.snapshotStreamID = newStreamId;
    newStream.imageCodec       = allocateArgs.imageCodec;
    newStream.frameRate        = allocateArgs.maxFrameRate;
    newStream.minResolution    = allocateArgs.minResolution;
    newStream.maxResolution    = allocateArgs.maxResolution;
    newStream.quality          = allocateArgs.quality;
    newStream.referenceCount   = 0;
    newStream.encodedPixels    = allocateArgs.encodedPixels;
    newStream.hardwareEncoder  = allocateArgs.hardwareEncoder;
    newStream.watermarkEnabled = allocateArgs.watermarkEnabled;
    newStream.OSDEnabled       = allocateArgs.OSDEnabled;

    CHIP_ERROR err = mMediaController.StartSnapshotStream(newStream);
    if (err != CHIP_NO_ERROR)
    {
        ChipLogError(Camera, "AVSM delegate: StartSnapshotStream(%u) failed: %" CHIP_ERROR_FORMAT, newStreamId, err.Format());
        return Status::Failure;
    }

    MarkSnapshotStreamStarted(newStreamId);
    outStreamID = newStreamId;
    return Status::Success;
}

Status DefaultCameraAVStreamManagementDelegate::SnapshotStreamModify(uint16_t streamID, Optional<bool> waterMarkEnabled,
                                                                     Optional<bool> osdEnabled)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnValue(cluster != nullptr, Status::Failure);

    const auto & allocated = cluster->GetAllocatedSnapshotStreams();
    auto it                = std::find_if(allocated.begin(), allocated.end(),
                                          [streamID](const SnapshotStreamStruct & s) { return s.snapshotStreamID == streamID; });
    if (it == allocated.end())
    {
        return Status::NotFound;
    }

    CHIP_ERROR err =
        mMediaController.OnSnapshotStreamModified(streamID, ToStdOptional(waterMarkEnabled), ToStdOptional(osdEnabled));
    if (err != CHIP_NO_ERROR)
    {
        ChipLogError(Camera, "AVSM delegate: OnSnapshotStreamModified(%u) failed: %" CHIP_ERROR_FORMAT, streamID, err.Format());
        return err.IsIMStatus() ? StatusIB(err).mStatus : Status::Failure;
    }
    return Status::Success;
}

Status DefaultCameraAVStreamManagementDelegate::SnapshotStreamDeallocate(uint16_t streamID)
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnValue(cluster != nullptr, Status::Failure);

    const auto & allocated = cluster->GetAllocatedSnapshotStreams();
    auto it                = std::find_if(allocated.begin(), allocated.end(),
                                          [streamID](const SnapshotStreamStruct & s) { return s.snapshotStreamID == streamID; });
    if (it == allocated.end())
    {
        return Status::NotFound;
    }

    if (IsSnapshotStreamStarted(streamID))
    {
        CHIP_ERROR err = mMediaController.StopSnapshotStream(streamID);
        if (err != CHIP_NO_ERROR)
        {
            ChipLogError(Camera, "AVSM delegate: StopSnapshotStream(%u) failed: %" CHIP_ERROR_FORMAT, streamID, err.Format());
            return Status::Failure;
        }
        MarkSnapshotStreamStopped(streamID);
    }

    return Status::Success;
}

void DefaultCameraAVStreamManagementDelegate::OnStreamUsagePrioritiesChanged()
{
    // CameraAVStreamManagementCluster::SetStreamUsagePriorities also calls OnAttributeChanged(StreamUsagePriorities::Id).
}

void DefaultCameraAVStreamManagementDelegate::OnAttributeChanged(AttributeId attributeId)
{
    mMediaController.OnAttributeChanged(attributeId);

    auto * cluster = GetCameraAVStreamManagementCluster();
    if (cluster == nullptr)
    {
        return;
    }

    switch (attributeId)
    {
    case Attributes::SoftLivestreamPrivacyModeEnabled::Id:
        mMediaController.OnPrivacyModeChanged(BuildPrivacyState(*cluster));
        if (mPrivacyObserver != nullptr)
        {
            mPrivacyObserver->OnSoftLivestreamPrivacyModeChanged(cluster->GetSoftLivestreamPrivacyModeEnabled());
        }
        break;
    case Attributes::SoftRecordingPrivacyModeEnabled::Id:
        mMediaController.OnPrivacyModeChanged(BuildPrivacyState(*cluster));
        if (mPrivacyObserver != nullptr)
        {
            mPrivacyObserver->OnSoftRecordingPrivacyModeChanged(cluster->GetSoftRecordingPrivacyModeEnabled());
        }
        break;
    case Attributes::HardPrivacyModeOn::Id:
        mMediaController.OnPrivacyModeChanged(BuildPrivacyState(*cluster));
        if (mPrivacyObserver != nullptr)
        {
            mPrivacyObserver->OnHardPrivacyModeChanged(cluster->GetHardPrivacyModeOn());
        }
        break;
    default:
        break;
    }
}

Status DefaultCameraAVStreamManagementDelegate::CaptureSnapshot(DataModel::Nullable<uint16_t> streamID,
                                                                const VideoResolutionStruct & resolution,
                                                                ImageSnapshot & outImageSnapshot)
{
    std::optional<uint16_t> optStreamId = streamID.IsNull() ? std::nullopt : std::make_optional(streamID.Value());
    CHIP_ERROR err                      = mMediaController.CaptureSnapshot(optStreamId, resolution, outImageSnapshot);
    if (err != CHIP_NO_ERROR)
    {
        return err.IsIMStatus() ? StatusIB(err).mStatus : Status::Failure;
    }
    return Status::Success;
}

void DefaultCameraAVStreamManagementDelegate::NotifyLoadedPrivacyAttributes()
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    if (cluster == nullptr)
    {
        return;
    }

    const bool hasPrivacy     = cluster->HasFeature(Feature::kPrivacy);
    const bool hasHardPrivacy = cluster->SupportsOptAttr(OptionalAttribute::kHardPrivacyModeOn);
    if (!hasPrivacy && !hasHardPrivacy)
    {
        return;
    }

    if (hasPrivacy)
    {
        mMediaController.OnAttributeChanged(Attributes::SoftLivestreamPrivacyModeEnabled::Id);
        mMediaController.OnAttributeChanged(Attributes::SoftRecordingPrivacyModeEnabled::Id);
    }
    if (hasHardPrivacy)
    {
        mMediaController.OnAttributeChanged(Attributes::HardPrivacyModeOn::Id);
    }

    mMediaController.OnPrivacyModeChanged(BuildPrivacyState(*cluster));

    if (mPrivacyObserver != nullptr)
    {
        if (hasPrivacy)
        {
            mPrivacyObserver->OnSoftLivestreamPrivacyModeChanged(cluster->GetSoftLivestreamPrivacyModeEnabled());
            mPrivacyObserver->OnSoftRecordingPrivacyModeChanged(cluster->GetSoftRecordingPrivacyModeEnabled());
        }
        if (hasHardPrivacy)
        {
            mPrivacyObserver->OnHardPrivacyModeChanged(cluster->GetHardPrivacyModeOn());
        }
    }
}

CHIP_ERROR DefaultCameraAVStreamManagementDelegate::PersistentAttributesLoadedCallback()
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    VerifyOrReturnError(cluster != nullptr, CHIP_ERROR_INCORRECT_STATE);

    // Stop any previously started streams and clear stale allocation flags before reloading from storage.
    Shutdown();

    NotifyLoadedPrivacyAttributes();

    CHIP_ERROR firstErr = CHIP_NO_ERROR;
    auto recordError    = [&](CHIP_ERROR err) {
        if (firstErr == CHIP_NO_ERROR)
        {
            firstErr = err;
        }
    };

    for (const auto & persistedStream : cluster->GetAllocatedVideoStreams())
    {
        auto it = std::find_if(mVideoStreams.begin(), mVideoStreams.end(), [&](const VideoEntry & entry) {
            return entry.params.videoStreamID == persistedStream.videoStreamID;
        });
        if (it == mVideoStreams.end())
        {
            ChipLogError(Camera, "AVSM delegate: persisted video stream %u not in configured streams",
                         persistedStream.videoStreamID);
            recordError(CHIP_ERROR_NOT_FOUND);
            continue;
        }
        // Keep isAllocated synchronized with the cluster's persisted list even if hardware restart fails,
        // so the stream remains deallocatable and its ID cannot be reissued.
        it->isAllocated = true;
        CHIP_ERROR err  = mMediaController.StartVideoStream(persistedStream);
        if (err == CHIP_NO_ERROR)
        {
            it->isStarted = true;
        }
        else
        {
            it->isStarted = false;
            ChipLogError(Camera, "AVSM delegate: failed to restore video stream %u: %" CHIP_ERROR_FORMAT,
                         persistedStream.videoStreamID, err.Format());
            recordError(err);
        }
    }
    SyncCurrentFrameRate();

    for (const auto & persistedStream : cluster->GetAllocatedAudioStreams())
    {
        auto it = std::find_if(mAudioStreams.begin(), mAudioStreams.end(), [&](const AudioEntry & entry) {
            return entry.params.audioStreamID == persistedStream.audioStreamID;
        });
        if (it == mAudioStreams.end())
        {
            ChipLogError(Camera, "AVSM delegate: persisted audio stream %u not in configured streams",
                         persistedStream.audioStreamID);
            recordError(CHIP_ERROR_NOT_FOUND);
            continue;
        }
        it->isAllocated = true;
        CHIP_ERROR err  = mMediaController.StartAudioStream(persistedStream);
        if (err == CHIP_NO_ERROR)
        {
            it->isStarted = true;
        }
        else
        {
            it->isStarted = false;
            ChipLogError(Camera, "AVSM delegate: failed to restore audio stream %u: %" CHIP_ERROR_FORMAT,
                         persistedStream.audioStreamID, err.Format());
            recordError(err);
        }
    }

    for (const auto & persistedStream : cluster->GetAllocatedSnapshotStreams())
    {
        CHIP_ERROR err = mMediaController.StartSnapshotStream(persistedStream);
        if (err == CHIP_NO_ERROR)
        {
            MarkSnapshotStreamStarted(persistedStream.snapshotStreamID);
        }
        else
        {
            ChipLogError(Camera, "AVSM delegate: failed to restore snapshot stream %u: %" CHIP_ERROR_FORMAT,
                         persistedStream.snapshotStreamID, err.Format());
            recordError(err);
        }
    }

    return firstErr;
}

const std::vector<VideoStreamStruct> & DefaultCameraAVStreamManagementDelegate::GetAllocatedVideoStreams() const
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    if (cluster == nullptr)
    {
        static const std::vector<VideoStreamStruct> kEmptyVideoStreams;
        return kEmptyVideoStreams;
    }
    return cluster->GetAllocatedVideoStreams();
}

const std::vector<AudioStreamStruct> & DefaultCameraAVStreamManagementDelegate::GetAllocatedAudioStreams() const
{
    auto * cluster = GetCameraAVStreamManagementCluster();
    if (cluster == nullptr)
    {
        static const std::vector<AudioStreamStruct> kEmptyAudioStreams;
        return kEmptyAudioStreams;
    }
    return cluster->GetAllocatedAudioStreams();
}

} // namespace CameraAvStreamManagement
} // namespace Clusters
} // namespace app
} // namespace chip
