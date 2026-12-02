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

#include "CameraAvStreamManagementClusterWidget.h"

#include "DisplayBoard.h"
#include "DisplayNotificationHub.h"
#include "Ui.h"

#include <clusters/CameraAvStreamManagement/AttributeIds.h>
#include <clusters/CameraAvStreamManagement/Ids.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/StringBuilder.h>
#include <platform/CHIPDeviceLayer.h>

#include <atomic>
#include <memory>

namespace chip::app {

namespace {

using namespace Clusters::CameraAvStreamManagement;

struct AvsmWidgetState
{
    CameraAVStreamManagementCluster * cluster = nullptr;
    lv_obj_t * streamsLabel                   = nullptr;
    lv_obj_t * detailsLabel                   = nullptr;
    lv_obj_t * privacyLabel                   = nullptr;
    lv_obj_t * privacyBtn                     = nullptr;
    lv_obj_t * privacyBtnLabel                = nullptr;
    std::atomic<bool> alive{ true };
};

// Must be called on the CHIP thread with DisplayBoard::Lock() held.
void UpdateAvsmWidgetLocked(const AvsmWidgetState & state)
{
    auto & cluster      = *state.cluster;
    const auto & videos = cluster.GetAllocatedVideoStreams();
    const auto & audios = cluster.GetAllocatedAudioStreams();
    const auto & snaps  = cluster.GetAllocatedSnapshotStreams();

    StringBuilder<96> summary;
    summary.AddFormat("Video: %u  Snap: %u  Audio: %u", static_cast<unsigned int>(videos.size()),
                      static_cast<unsigned int>(snaps.size()), static_cast<unsigned int>(audios.size()));
    lv_label_set_text(state.streamsLabel, summary.c_str());

    const uint16_t currentFps = cluster.GetCurrentFrameRate();
    StringBuilder<160> details;
    if (videos.empty() && snaps.empty() && audios.empty())
    {
        const auto & sensor = cluster.GetVideoSensorParams();
        details.AddFormat("Sensor %ux%u @ %u fps (no active streams)", static_cast<unsigned int>(sensor.sensorWidth),
                          static_cast<unsigned int>(sensor.sensorHeight),
                          static_cast<unsigned int>(currentFps > 0 ? currentFps : sensor.maxFPS));
    }
    else
    {
        for (const auto & v : videos)
        {
            const uint16_t displayFps = currentFps > 0 ? currentFps : v.maxFrameRate;
            details.AddFormat("%sV#%u %ux%u @%ufps ref=%u", details.Empty() ? "" : "\n", static_cast<unsigned int>(v.videoStreamID),
                              static_cast<unsigned int>(v.maxResolution.width), static_cast<unsigned int>(v.maxResolution.height),
                              static_cast<unsigned int>(displayFps), static_cast<unsigned int>(v.referenceCount));
        }
        for (const auto & s : snaps)
        {
            details.AddFormat("%sS#%u %ux%u ref=%u", details.Empty() ? "" : "\n", static_cast<unsigned int>(s.snapshotStreamID),
                              static_cast<unsigned int>(s.maxResolution.width), static_cast<unsigned int>(s.maxResolution.height),
                              static_cast<unsigned int>(s.referenceCount));
        }
        for (const auto & a : audios)
        {
            details.AddFormat("%sA#%u %luHz %uch ref=%u", details.Empty() ? "" : "\n", static_cast<unsigned int>(a.audioStreamID),
                              static_cast<unsigned long>(a.sampleRate), static_cast<unsigned int>(a.channelCount),
                              static_cast<unsigned int>(a.referenceCount));
        }
    }
    lv_label_set_text(state.detailsLabel, details.c_str());

    if (state.privacyLabel != nullptr && state.privacyBtn != nullptr && state.privacyBtnLabel != nullptr)
    {
        const bool softPrivacy = cluster.GetSoftLivestreamPrivacyModeEnabled();
        const bool hardPrivacy = cluster.GetHardPrivacyModeOn();
        if (hardPrivacy)
        {
            lv_label_set_text_static(state.privacyLabel, "Privacy: HARD ON");
            lv_obj_set_style_text_color(state.privacyLabel, Ui::Danger(), LV_PART_MAIN);
        }
        else if (softPrivacy)
        {
            lv_label_set_text_static(state.privacyLabel, "Privacy: ON");
            lv_obj_set_style_text_color(state.privacyLabel, Ui::Warning(), LV_PART_MAIN);
        }
        else
        {
            lv_label_set_text_static(state.privacyLabel, "Privacy: OFF");
            lv_obj_set_style_text_color(state.privacyLabel, Ui::Success(), LV_PART_MAIN);
        }

        lv_label_set_text_static(state.privacyBtnLabel, softPrivacy ? "Resume" : "Mute Cam");
        if (hardPrivacy)
        {
            lv_obj_add_state(state.privacyBtn, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(state.privacyBtn, Ui::SurfaceRaised(), LV_PART_MAIN);
        }
        else
        {
            lv_obj_clear_state(state.privacyBtn, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(state.privacyBtn, softPrivacy ? Ui::Success() : Ui::Danger(), LV_PART_MAIN);
        }
    }
}

void RefreshAvsmWidgetOnChipThread(std::shared_ptr<AvsmWidgetState> * holder)
{
    std::unique_ptr<std::shared_ptr<AvsmWidgetState>> owned(holder);
    if (owned == nullptr || *owned == nullptr || !(*owned)->alive.load(std::memory_order_acquire))
    {
        return;
    }

    // Lock order matches DisplayNotificationHub::OnAttributeChanged (CHIP thread -> DisplayBoard::Lock).
    if (!DisplayBoard::Lock())
    {
        return;
    }
    if ((*owned)->alive.load(std::memory_order_acquire))
    {
        UpdateAvsmWidgetLocked(**owned);
    }
    DisplayBoard::Unlock();
}

} // namespace

lv_obj_t * CreateCameraAvStreamManagementClusterWidget(lv_obj_t * parent, CameraAVStreamManagementCluster & cluster)
{
    lv_obj_t * card = lv_obj_create(parent);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(card, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(card, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 4, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * streamsLabel = lv_label_create(card);
    lv_obj_set_style_text_font(streamsLabel, Ui::BodyFont(), LV_PART_MAIN);
    lv_obj_set_style_text_color(streamsLabel, Ui::Text(), LV_PART_MAIN);
    lv_label_set_text_static(streamsLabel, "Video: -  Snap: -  Audio: -");

    lv_obj_t * detailsLabel = lv_label_create(card);
    lv_obj_set_width(detailsLabel, LV_PCT(100));
    lv_obj_set_style_text_font(detailsLabel, Ui::CaptionFont(), LV_PART_MAIN);
    lv_obj_set_style_text_color(detailsLabel, Ui::TextMuted(), LV_PART_MAIN);
    lv_label_set_long_mode(detailsLabel, LV_LABEL_LONG_WRAP);
    lv_label_set_text_static(detailsLabel, "Loading stream state...");

    lv_obj_t * privacyLabel    = nullptr;
    lv_obj_t * privacyBtn      = nullptr;
    lv_obj_t * privacyBtnLabel = nullptr;

    if (cluster.HasFeature(Feature::kPrivacy))
    {
        lv_obj_t * privacyRow = lv_obj_create(card);
        lv_obj_remove_style_all(privacyRow);
        lv_obj_set_width(privacyRow, LV_PCT(100));
        lv_obj_set_height(privacyRow, 34);
        lv_obj_set_flex_flow(privacyRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(privacyRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(privacyRow, LV_OBJ_FLAG_SCROLLABLE);

        privacyLabel = lv_label_create(privacyRow);
        lv_label_set_text_static(privacyLabel, "Privacy: ...");

        privacyBtn = lv_button_create(privacyRow);
        lv_obj_set_width(privacyBtn, 104);
        lv_obj_set_height(privacyBtn, 30);
        lv_obj_set_flex_flow(privacyBtn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(privacyBtn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_all(privacyBtn, 2, LV_PART_MAIN);
        lv_obj_add_state(privacyBtn, LV_STATE_DISABLED);

        privacyBtnLabel = lv_label_create(privacyBtn);
        lv_obj_set_style_text_color(privacyBtnLabel, lv_color_white(), LV_PART_MAIN);
        lv_label_set_text_static(privacyBtnLabel, "...");

        lv_obj_add_event_cb(
            privacyBtn,
            [](lv_event_t * event) {
                auto * clusterPtr = static_cast<CameraAVStreamManagementCluster *>(lv_event_get_user_data(event));
                DeviceLayer::SystemLayer().ScheduleLambda([clusterPtr]() {
                    LogErrorOnFailure(
                        clusterPtr->SetSoftLivestreamPrivacyModeEnabled(!clusterPtr->GetSoftLivestreamPrivacyModeEnabled()));
                });
            },
            LV_EVENT_CLICKED, &cluster);
    }

    auto state             = std::make_shared<AvsmWidgetState>();
    state->cluster         = &cluster;
    state->streamsLabel    = streamsLabel;
    state->detailsLabel    = detailsLabel;
    state->privacyLabel    = privacyLabel;
    state->privacyBtn      = privacyBtn;
    state->privacyBtnLabel = privacyBtnLabel;

    auto * deleteHolder = new std::shared_ptr<AvsmWidgetState>(state);
    lv_obj_add_event_cb(
        card,
        [](lv_event_t * event) {
            auto * holder = static_cast<std::shared_ptr<AvsmWidgetState> *>(lv_event_get_user_data(event));
            if (holder != nullptr)
            {
                if (*holder != nullptr)
                {
                    (*holder)->alive.store(false, std::memory_order_release);
                }
                delete holder;
            }
        },
        LV_EVENT_DELETE, deleteHolder);

    // Defer initial cluster vector reads to the CHIP thread so the LVGL task never races with Matter mutations.
    auto * refreshHolder = new std::shared_ptr<AvsmWidgetState>(state);
    if (DeviceLayer::SystemLayer().ScheduleLambda([refreshHolder]() { RefreshAvsmWidgetOnChipThread(refreshHolder); }) !=
        CHIP_NO_ERROR)
    {
        delete refreshHolder;
    }

    const auto paths = cluster.GetPaths();
    if (!paths.empty())
    {
        DisplayNotificationHub::Instance().Subscribe(card, paths[0].mEndpointId, Clusters::CameraAvStreamManagement::Id,
                                                     [state](const ConcreteAttributePath & path) {
                                                         if (!state->alive.load(std::memory_order_acquire))
                                                         {
                                                             return;
                                                         }
                                                         switch (path.mAttributeId)
                                                         {
                                                         case Attributes::AllocatedVideoStreams::Id:
                                                         case Attributes::AllocatedAudioStreams::Id:
                                                         case Attributes::AllocatedSnapshotStreams::Id:
                                                         case Attributes::SoftLivestreamPrivacyModeEnabled::Id:
                                                         case Attributes::HardPrivacyModeOn::Id:
                                                         case Attributes::CurrentFrameRate::Id:
                                                             UpdateAvsmWidgetLocked(*state);
                                                             break;
                                                         default:
                                                             break;
                                                         }
                                                     });
    }

    return card;
}

} // namespace chip::app
