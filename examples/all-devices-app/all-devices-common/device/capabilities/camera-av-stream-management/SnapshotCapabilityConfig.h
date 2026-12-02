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

#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementTypes.h>
#include <device/capabilities/camera-av-stream-management/CameraMediaCapabilities.h>

#include <vector>

namespace chip::app {

/// Maps a static snapshot capability descriptor into AVSM snapshot capabilities and default stream template.
inline void AppendSnapshotCapabilities(
    const CameraMediaCapabilities::Snapshot & snapshot,
    std::vector<Clusters::CameraAvStreamManagement::SnapshotCapabilitiesStruct> & outCapabilities,
    std::vector<Clusters::CameraAvStreamManagement::SnapshotStreamStruct> & outAvailableStreams)
{
    using namespace Clusters::CameraAvStreamManagement;

    auto makeSnapshotCap = [&](uint16_t width, uint16_t height) {
        SnapshotCapabilitiesStruct snapCap;
        snapCap.resolution            = { width, height };
        snapCap.maxFrameRate          = snapshot.maxFps;
        snapCap.imageCodec            = ImageCodecEnum::kJpeg;
        snapCap.requiresEncodedPixels = snapshot.requiresEncodedPixels;
        if (snapshot.requiresHardwareEncoder.has_value())
        {
            snapCap.requiresHardwareEncoder.SetValue(*snapshot.requiresHardwareEncoder);
        }
        return snapCap;
    };

    outCapabilities.push_back(makeSnapshotCap(snapshot.maxWidth, snapshot.maxHeight));
    if (snapshot.minWidth > 0 && snapshot.minHeight > 0 &&
        (snapshot.minWidth != snapshot.maxWidth || snapshot.minHeight != snapshot.maxHeight))
    {
        outCapabilities.push_back(makeSnapshotCap(snapshot.minWidth, snapshot.minHeight));
    }

    SnapshotStreamStruct snapStream;
    snapStream.snapshotStreamID = 1;
    snapStream.imageCodec       = ImageCodecEnum::kJpeg;
    snapStream.frameRate        = snapshot.maxFps;
    snapStream.minResolution    = { snapshot.minWidth, snapshot.minHeight };
    snapStream.maxResolution    = { snapshot.maxWidth, snapshot.maxHeight };
    snapStream.quality          = snapshot.quality;
    snapStream.encodedPixels    = snapshot.requiresEncodedPixels;
    snapStream.hardwareEncoder  = snapshot.requiresEncodedPixels && snapshot.requiresHardwareEncoder.value_or(false);
    outAvailableStreams.push_back(snapStream);
}

} // namespace chip::app
