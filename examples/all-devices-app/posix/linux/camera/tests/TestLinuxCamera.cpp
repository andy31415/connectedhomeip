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

#include "CameraTestHelpers.h"

#include <LinuxCamera.h>
#include <LinuxSnapshotCamera.h>
#include <app/server-cluster/testing/TestServerClusterContext.h>
#include <data-model-providers/codedriven/CodeDrivenDataModelProvider.h>
#include <device/capabilities/camera-av-stream-management/impl/SimulatedAvMediaController.h>
#include <devices/Types.h>
#include <lib/support/TimerDelegateMock.h>
#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::Clusters::CameraAvStreamManagement;
using chip::app::Testing::ExpectValidJpeg;
using chip::app::Testing::LinuxCameraTestFixture;

using TestLinuxCamera = LinuxCameraTestFixture;

TEST_F(TestLinuxCamera, ConfigFromBuildsCameraAndSnapshotConfigsFromCapabilities)
{
    SimulatedAvMediaController controller;
    const CameraMediaCapabilities caps = controller.GetCapabilities();

    const Camera::Config camCfg = Camera::ConfigFrom(caps);
    EXPECT_TRUE(camCfg.features.HasAll(Feature::kVideo, Feature::kAudio, Feature::kSnapshot, Feature::kPrivacy));
    EXPECT_EQ(camCfg.videoSensorParams.sensorWidth, 640U);
    EXPECT_EQ(camCfg.videoSensorParams.sensorHeight, 480U);
    EXPECT_EQ(camCfg.availableVideoStreams.size(), 1U);
    EXPECT_EQ(camCfg.availableAudioStreams.size(), 1U);
    EXPECT_EQ(camCfg.availableSnapshotStreams.size(), 1U);

    const SnapshotCamera::Config snapCfg = SnapshotCamera::ConfigFrom(caps);
    EXPECT_TRUE(snapCfg.features.HasAll(Feature::kSnapshot, Feature::kPrivacy));
    EXPECT_FALSE(snapCfg.features.HasAny(Feature::kVideo, Feature::kAudio));
    EXPECT_EQ(snapCfg.availableSnapshotStreams.size(), 1U);

    // Video+Snapshot only capabilities (e.g. --camera-audio-source=none) must omit kAudio.
    CameraMediaCapabilities videoOnlyCaps = caps;
    videoOnlyCaps.audio.reset();
    const Camera::Config videoOnlyCfg = Camera::ConfigFrom(videoOnlyCaps);
    EXPECT_TRUE(videoOnlyCfg.features.HasAll(Feature::kVideo, Feature::kSnapshot));
    EXPECT_FALSE(videoOnlyCfg.features.Has(Feature::kAudio));
    EXPECT_TRUE(videoOnlyCfg.availableAudioStreams.empty());
}

TEST_F(TestLinuxCamera, LinuxCameraFactoriesHonorOptions)
{
    LinuxCameraOptions mockNoAudio;
    mockNoAudio.videoSource = "mock";
    mockNoAudio.audioSource = "none";

    auto media = CreateLinuxCameraMediaController(mockNoAudio);
    ASSERT_NE(media, nullptr);
    EXPECT_FALSE(media->GetCapabilities().audio.has_value());

    ImageSnapshot snap;
    ASSERT_SUCCESS(media->CaptureSnapshot(std::nullopt, { 320, 240 }, snap));
    ExpectValidJpeg(snap, 320, 240);

    TimerDelegateMock timerDelegate;
    auto peerFactory = CreateLinuxPeerConnectionFactory(*media, timerDelegate);
    EXPECT_NE(peerFactory, nullptr);

    LinuxSnapshotCamera snapshotCamera(mockNoAudio);
    chip::Testing::TestServerClusterContext clusterContext;
    CodeDrivenDataModelProvider provider(clusterContext.StorageDelegate(), clusterContext.AttributePersistenceProvider());
    ASSERT_SUCCESS(snapshotCamera.Register(/* endpoint = */ 1, provider));

    ReadOnlyBufferBuilder<DataModel::DeviceTypeEntry> deviceTypes;
    ASSERT_SUCCESS(snapshotCamera.DeviceTypes(deviceTypes));
    const auto registeredTypes = deviceTypes.TakeBuffer();
    ASSERT_EQ(registeredTypes.size(), 1U);
    EXPECT_EQ(registeredTypes[0], Device::Type::kSnapshotCamera);
    snapshotCamera.Unregister(provider);

    const SnapshotCamera::Config snapCfg = SnapshotCamera::ConfigFrom(media->GetCapabilities());
    EXPECT_TRUE(snapCfg.features.Has(Feature::kSnapshot));
    EXPECT_FALSE(snapCfg.features.HasAny(Feature::kVideo, Feature::kAudio));

    const Camera::Config camCfg = Camera::ConfigFrom(media->GetCapabilities());
    EXPECT_TRUE(camCfg.features.HasAll(Feature::kVideo, Feature::kSnapshot));
    EXPECT_FALSE(camCfg.features.Has(Feature::kAudio));
}

} // namespace
