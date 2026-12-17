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

#include "LinuxCameraMediaController.h"
#include "LinuxCameraOptions.h"

#include <device/types/snapshot-camera/SnapshotCamera.h>

#include <memory>

namespace chip::app {

namespace LinuxCameraInternal {

struct LinuxSnapshotCameraBackends
{
    explicit LinuxSnapshotCameraBackends(const LinuxCameraOptions & options) :
        mediaController(CreateLinuxCameraMediaController(options))
    {}

    std::unique_ptr<StreamingCameraMediaController> mediaController;
};

} // namespace LinuxCameraInternal

/**
 * Linux Matter Snapshot Camera composing StreamingCameraMediaController onto SnapshotCamera.
 */
class LinuxSnapshotCamera : private LinuxCameraInternal::LinuxSnapshotCameraBackends, public SnapshotCamera
{
public:
    explicit LinuxSnapshotCamera(const LinuxCameraOptions & options = {});
    ~LinuxSnapshotCamera() override = default;
};

} // namespace chip::app
