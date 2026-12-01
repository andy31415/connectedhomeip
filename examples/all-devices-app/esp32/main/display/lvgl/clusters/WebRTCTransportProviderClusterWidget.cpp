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

#include "WebRTCTransportProviderClusterWidget.h"

#if ALL_DEVICES_ENABLE_CAMERA
#include "DisplayBoard.h"
#include "DisplayNotificationHub.h"
#include "Ui.h"

#include <clusters/WebRTCTransportProvider/AttributeIds.h>
#include <clusters/WebRTCTransportProvider/Ids.h>
#include <lib/support/StringBuilder.h>
#include <lib/support/logging/CHIPLogging.h>
#include <platform/CHIPDeviceLayer.h>

#include <atomic>
#include <memory>
#include <new>

namespace chip::app {

namespace {

using namespace Clusters::WebRTCTransportProvider;

struct WebRTCWidgetState
{
    WebRTCTransportProviderCluster * cluster = nullptr;
    lv_obj_t * statusLabel                   = nullptr;
    lv_obj_t * sessionsLabel                 = nullptr;
    std::atomic<bool> alive{ true };
};

// Must be called on the CHIP thread with DisplayBoard::Lock() held.
void UpdateWebRTCDisplayLocked(const WebRTCWidgetState & state)
{
    const auto sessions = state.cluster->GetCurrentSessions();
    if (sessions.empty())
    {
        lv_label_set_text_static(state.statusLabel, "WebRTC: IDLE");
        lv_obj_set_style_text_color(state.statusLabel, Ui::TextMuted(), LV_PART_MAIN);
        lv_label_set_text_static(state.sessionsLabel, "No active WebRTC sessions");
        return;
    }

    StringBuilder<48> header;
    header.AddFormat("WebRTC: ACTIVE (%u)", static_cast<unsigned int>(sessions.size()));
    lv_label_set_text(state.statusLabel, header.c_str());
    lv_obj_set_style_text_color(state.statusLabel, Ui::Success(), LV_PART_MAIN);

    StringBuilder<160> details;
    for (const auto & session : sessions)
    {
        const size_t vCount =
            session.videoStreams.HasValue() ? session.videoStreams.Value().size() : (session.videoStreamID.IsNull() ? 0 : 1);
        const size_t aCount =
            session.audioStreams.HasValue() ? session.audioStreams.Value().size() : (session.audioStreamID.IsNull() ? 0 : 1);
        details.AddFormat("%ss#%u  peer 0x" ChipLogFormatX64 "  V:%u A:%u", details.Empty() ? "" : "\n",
                          static_cast<unsigned int>(session.id), ChipLogValueX64(session.peerNodeID),
                          static_cast<unsigned int>(vCount), static_cast<unsigned int>(aCount));
    }
    lv_label_set_text(state.sessionsLabel, details.c_str());
}

void RefreshWebRTCWidgetOnChipThread(std::shared_ptr<WebRTCWidgetState> * holder)
{
    std::unique_ptr<std::shared_ptr<WebRTCWidgetState>> owned(holder);
    if (owned == nullptr || *owned == nullptr || !(*owned)->alive.load(std::memory_order_acquire))
    {
        return;
    }

    if (!DisplayBoard::Lock())
    {
        return;
    }
    if ((*owned)->alive.load(std::memory_order_acquire))
    {
        UpdateWebRTCDisplayLocked(**owned);
    }
    DisplayBoard::Unlock();
}

} // namespace

lv_obj_t * CreateWebRTCTransportProviderClusterWidget(lv_obj_t * parent, WebRTCTransportProviderCluster & cluster)
{
    lv_obj_t * card = lv_obj_create(parent);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(card, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(card, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 4, LV_PART_MAIN);
#if LVGL_VERSION_MAJOR > 9 || (LVGL_VERSION_MAJOR == 9 && LVGL_VERSION_MINOR >= 6)
    lv_obj_set_scrollable(card, false);
#else
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
#endif

    lv_obj_t * statusLabel = lv_label_create(card);
    lv_obj_set_style_text_font(statusLabel, Ui::BodyFont(), LV_PART_MAIN);
    lv_obj_set_style_text_color(statusLabel, Ui::TextMuted(), LV_PART_MAIN);
    lv_label_set_text_static(statusLabel, "WebRTC: ...");

    lv_obj_t * sessionsLabel = lv_label_create(card);
    lv_obj_set_width(sessionsLabel, LV_PCT(100));
    lv_obj_set_style_text_font(sessionsLabel, Ui::CaptionFont(), LV_PART_MAIN);
    lv_obj_set_style_text_color(sessionsLabel, Ui::TextMuted(), LV_PART_MAIN);
    lv_label_set_long_mode(sessionsLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text_static(sessionsLabel, "Loading sessions...");

    auto state           = std::make_shared<WebRTCWidgetState>();
    state->cluster       = &cluster;
    state->statusLabel   = statusLabel;
    state->sessionsLabel = sessionsLabel;

    auto * deleteHolder = new (std::nothrow) std::shared_ptr<WebRTCWidgetState>(state);
    if (deleteHolder != nullptr)
    {
        lv_obj_add_event_cb(
            card,
            [](lv_event_t * event) {
                auto * holder = static_cast<std::shared_ptr<WebRTCWidgetState> *>(lv_event_get_user_data(event));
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

        auto * refreshHolder = new (std::nothrow) std::shared_ptr<WebRTCWidgetState>(state);
        if (refreshHolder != nullptr)
        {
            if (DeviceLayer::SystemLayer().ScheduleLambda([refreshHolder]() { RefreshWebRTCWidgetOnChipThread(refreshHolder); }) !=
                CHIP_NO_ERROR)
            {
                delete refreshHolder;
            }
        }
    }

    const auto paths = cluster.GetPaths();
    if (!paths.empty())
    {
        DisplayNotificationHub::Instance().Subscribe(card, paths[0].mEndpointId, Clusters::WebRTCTransportProvider::Id,
                                                     [state](const ConcreteAttributePath & path) {
                                                         if (state->alive.load(std::memory_order_acquire) &&
                                                             path.mAttributeId == Attributes::CurrentSessions::Id)
                                                         {
                                                             UpdateWebRTCDisplayLocked(*state);
                                                         }
                                                     });
    }

    return card;
}

} // namespace chip::app
#endif // ALL_DEVICES_ENABLE_CAMERA
