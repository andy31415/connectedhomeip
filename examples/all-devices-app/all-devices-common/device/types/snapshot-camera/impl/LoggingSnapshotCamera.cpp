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
#include <device/types/snapshot-camera/impl/LoggingSnapshotCamera.h>

#include <cstdint>

using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip {
namespace app {

namespace {

constexpr uint32_t kDefaultMaxContentBufferSize = 4096;
constexpr uint32_t kDefaultMaxNetworkBandwidth  = 10000000;
constexpr uint16_t kDefaultSnapshotMinWidth     = 320;
constexpr uint16_t kDefaultSnapshotMinHeight    = 240;
constexpr uint16_t kDefaultSnapshotWidth        = 640;
constexpr uint16_t kDefaultSnapshotHeight       = 480;
constexpr uint16_t kDefaultSnapshotMaxFrameRate = 30;

} // namespace

SnapshotCamera::Config LoggingSnapshotCamera::DefaultConfig()
{
    Config config;
    config.features                 = BitFlags<Feature>(Feature::kSnapshot);
    config.maxContentBufferSize     = kDefaultMaxContentBufferSize;
    config.maxNetworkBandwidth      = kDefaultMaxNetworkBandwidth;
    config.snapshotCapabilities     = { { { kDefaultSnapshotWidth, kDefaultSnapshotHeight },
                                          kDefaultSnapshotMaxFrameRate,
                                          ImageCodecEnum::kJpeg,
                                          false,
                                          NullOptional } };
    config.supportedStreamUsages    = { StreamUsageEnum::kLiveView };
    config.streamUsagePriorities    = { StreamUsageEnum::kLiveView };
    config.availableSnapshotStreams = {
        { 1,
          ImageCodecEnum::kJpeg,
          kDefaultSnapshotMaxFrameRate,
          { kDefaultSnapshotMinWidth, kDefaultSnapshotMinHeight },
          { kDefaultSnapshotWidth, kDefaultSnapshotHeight },
          90,
          0,
          false,
          false,
          MakeOptional(false),
          MakeOptional(false) },
    };
    return config;
}

LoggingSnapshotCamera::LoggingSnapshotCamera(const Config & config) :
    LoggingCameraMediaController("SnapshotCamera", LoggingCameraMediaController::Mode::kSnapshotOnly),
    SnapshotCamera(Context{ *this }, config)
{}

} // namespace app
} // namespace chip
