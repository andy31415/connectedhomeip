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

#include <app_config/enabled_devices.h>

#if ALL_DEVICES_ENABLE_CAMERA
#include <app/clusters/camera-av-stream-management-server/CameraAVStreamManagementCluster.h>
#include <lvgl.h>

namespace chip::app {

/**
 * Creates a card displaying allocated AV streams, sensor rate, and interactive
 * livestream privacy controls for a CameraAVStreamManagementCluster.
 * Must be called while holding the LVGL lock.
 */
lv_obj_t *
CreateCameraAvStreamManagementClusterWidget(lv_obj_t * parent,
                                            Clusters::CameraAvStreamManagement::CameraAVStreamManagementCluster & cluster);

} // namespace chip::app
#endif // ALL_DEVICES_ENABLE_CAMERA
