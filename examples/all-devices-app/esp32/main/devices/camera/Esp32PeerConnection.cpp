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

#include "Esp32PeerConnection.h"

#include <esp_heap_caps.h>
#include <esp_peer_default.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>
#include <platform/CHIPDeviceLayer.h>
#include <protocols/interaction_model/StatusCode.h>

#include <algorithm>
#include <cstring>
#include <new>

namespace chip::app {

namespace {

constexpr uint32_t kPeerLoopStackSize   = 16384;
constexpr UBaseType_t kPeerLoopTaskPrio = 3;
constexpr BaseType_t kPeerLoopTaskCore  = 0;
constexpr uint16_t kAgentRecvTimeoutMs  = 5;
constexpr uint32_t kRtpSendPoolBytes    = 128 * 1024;
constexpr uint32_t kRtpSendQueueNum     = 128;
constexpr size_t kMaxPendingCandidates  = 64;
constexpr size_t kMaxQueuedVideoFrames  = 3;

struct PendingPeerEvent
{
    enum class Kind : uint8_t
    {
        kState,
        kMsg,
    };

    std::shared_ptr<Esp32PeerConnection::CallbackState> state;
    Kind kind                   = Kind::kState;
    esp_peer_state_t peerState  = ESP_PEER_STATE_CLOSED;
    esp_peer_msg_type_t msgType = ESP_PEER_MSG_TYPE_NONE;
    std::string payload;
};

std::vector<std::string> SplitSdpLines(const std::string & sdp)
{
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < sdp.size())
    {
        size_t eol = sdp.find('\n', pos);
        if (eol == std::string::npos)
        {
            eol = sdp.size();
        }
        std::string line = sdp.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (!line.empty())
        {
            lines.push_back(std::move(line));
        }
        pos = eol + 1;
    }
    return lines;
}

bool IsRejectedMediaLine(const std::string & mLine)
{
    size_t sp1 = mLine.find(' ');
    if (sp1 == std::string::npos)
    {
        return false;
    }
    size_t sp2       = mLine.find(' ', sp1 + 1);
    std::string port = (sp2 == std::string::npos) ? mLine.substr(sp1 + 1) : mLine.substr(sp1 + 1, sp2 - (sp1 + 1));
    return port == "0";
}

// libpeer_default leaves rejected mids (m=... 0 ...) in a=group:BUNDLE and
// appends transport attributes (fingerprint, setup, ICE candidates) to them.
void SanitizeLocalAnswerSdp(std::string & sdp)
{
    struct MediaSection
    {
        bool rejected = false;
        std::string mid;
        std::vector<std::string> lines;
    };

    std::vector<std::string> rawLines = SplitSdpLines(sdp);
    std::vector<std::string> sessionLines;
    std::vector<MediaSection> sections;

    for (std::string & line : rawLines)
    {
        if (line.rfind("m=", 0) == 0)
        {
            MediaSection & sec = sections.emplace_back();
            sec.rejected       = IsRejectedMediaLine(line);
            sec.lines.push_back(std::move(line));
            continue;
        }
        if (sections.empty())
        {
            sessionLines.push_back(std::move(line));
            continue;
        }

        MediaSection & current = sections.back();
        if (line.rfind("a=mid:", 0) == 0)
        {
            current.mid = line.substr(6);
        }
        if (current.rejected)
        {
            const bool keep = (line.rfind("c=", 0) == 0 || line.rfind("a=mid:", 0) == 0 || line == "a=inactive");
            if (!keep)
            {
                continue;
            }
        }
        current.lines.push_back(std::move(line));
    }

    std::vector<std::string> rejectedMids;
    for (const auto & sec : sections)
    {
        if (sec.rejected && !sec.mid.empty())
        {
            rejectedMids.push_back(sec.mid);
        }
    }

    std::string out;
    out.reserve(sdp.size());
    for (const auto & line : sessionLines)
    {
        if (line == "a=group:BUNDLE" || line.rfind("a=group:BUNDLE ", 0) == 0)
        {
            std::vector<std::string> keptMids;
            size_t pos = strlen("a=group:BUNDLE");
            while (pos < line.size())
            {
                while (pos < line.size() && line[pos] == ' ')
                {
                    ++pos;
                }
                const size_t start = pos;
                while (pos < line.size() && line[pos] != ' ')
                {
                    ++pos;
                }
                if (pos > start)
                {
                    std::string token = line.substr(start, pos - start);
                    if (std::find(rejectedMids.begin(), rejectedMids.end(), token) == rejectedMids.end())
                    {
                        keptMids.push_back(std::move(token));
                    }
                }
            }
            if (keptMids.empty())
            {
                continue;
            }
            out += "a=group:BUNDLE";
            for (const auto & mid : keptMids)
            {
                out += ' ';
                out += mid;
            }
            out += "\r\n";
            continue;
        }
        out += line;
        out += "\r\n";
    }

    for (const auto & sec : sections)
    {
        for (const auto & line : sec.lines)
        {
            out += line;
            out += "\r\n";
        }
    }

    sdp = std::move(out);
}

void DispatchPendingEvent(PendingPeerEvent * evt)
{
    std::unique_ptr<PendingPeerEvent> owned(evt);
    if (owned == nullptr || owned->state == nullptr || owned->state->closed.load(std::memory_order_acquire))
    {
        return;
    }

    auto & state = owned->state;
    if (owned->kind == PendingPeerEvent::Kind::kState)
    {
        if (state->self == nullptr)
        {
            return;
        }
        if (owned->peerState == ESP_PEER_STATE_CONNECTED)
        {
            state->self->OnPeerConnectedOnMatterThread();
        }
        else
        {
            state->self->OnPeerClosedOnMatterThread();
        }
        return;
    }

    if (owned->msgType == ESP_PEER_MSG_TYPE_SDP)
    {
        WebRTC::SdpType sdpType = (state->role == ESP_PEER_ROLE_CONTROLLING) ? WebRTC::SdpType::kOffer : WebRTC::SdpType::kAnswer;
        if (!state->expectedSdpTypes.empty())
        {
            sdpType = state->expectedSdpTypes.front();
            state->expectedSdpTypes.pop_front();
        }
        if (sdpType == WebRTC::SdpType::kAnswer)
        {
            SanitizeLocalAnswerSdp(owned->payload);
        }
        ChipLogProgress(Camera, "Esp32PeerConnection: generated local %s (%u bytes)",
                        (sdpType == WebRTC::SdpType::kOffer) ? "offer" : "answer", static_cast<unsigned>(owned->payload.size()));
#if CHIP_DETAIL_LOGGING
        for (const auto & line : SplitSdpLines(owned->payload))
        {
            ChipLogDetail(Camera, "SDP: %s", line.c_str());
        }
#endif // CHIP_DETAIL_LOGGING
        state->events.OnLocalDescription(sdpType, CharSpan(owned->payload.data(), owned->payload.size()));
    }
    else if (owned->msgType == ESP_PEER_MSG_TYPE_CANDIDATE)
    {
        WebRTC::IceCandidate candidate;
        candidate.candidate = CharSpan(owned->payload.data(), owned->payload.size());
        state->events.OnLocalCandidate(candidate);
    }
}

void SchedulePendingEvent(PendingPeerEvent * evt)
{
    if (evt == nullptr)
    {
        return;
    }
    // ScheduleLambda requires a trivially copyable lambda <= 24 bytes; pass only the raw pointer.
    CHIP_ERROR err = DeviceLayer::SystemLayer().ScheduleLambda([evt]() { DispatchPendingEvent(evt); });
    if (err != CHIP_NO_ERROR)
    {
        ChipLogError(Camera, "Esp32PeerConnection: ScheduleLambda failed: %" CHIP_ERROR_FORMAT, err.Format());
        delete evt;
    }
}

void ScheduleStateFailure(const std::shared_ptr<Esp32PeerConnection::CallbackState> & state)
{
    if (state == nullptr || state->closed.load(std::memory_order_acquire))
    {
        return;
    }
    auto * evt = new (std::nothrow) PendingPeerEvent();
    if (evt == nullptr)
    {
        return;
    }
    evt->state     = state;
    evt->kind      = PendingPeerEvent::Kind::kState;
    evt->peerState = ESP_PEER_STATE_CONNECT_FAILED;
    SchedulePendingEvent(evt);
}

std::string NormalizeRemoteCandidate(CharSpan raw)
{
    std::string candidate(raw.data(), raw.size());
    // esp_peer expects bare "candidate:..." without the "a=" SDP line prefix unless newline-terminated.
    if (candidate.rfind("a=", 0) == 0)
    {
        candidate.erase(0, 2);
    }
    while (!candidate.empty() && (candidate.back() == '\r' || candidate.back() == '\n'))
    {
        candidate.pop_back();
    }
    return candidate;
}

} // namespace

Esp32PeerConnection::Esp32PeerConnection(const WebRTC::PeerConnectionFactory::SessionConfig & config,
                                         WebRTC::PeerConnection::Events & events, Esp32VideoSource & videoSource) :
    mVideoSource(videoSource), mState(std::make_shared<CallbackState>(events, videoSource)), mSessionId(config.sessionId),
    mIceTransportPolicy(config.iceTransportPolicy.value_or(WebRTC::IceTransportPolicy::kAll)),
    mSendVideo(!config.videoStreamIds.empty())
{
    mState->self     = this;
    mState->weakSelf = mState;

    // Expand one esp_peer ICE entry per URL because esp_peer accepts one URL per entry.
    for (const auto & server : config.iceServers)
    {
        for (const auto & url : server.urls)
        {
            if (url.empty())
            {
                continue;
            }
            IceServerStorage entry;
            entry.url.assign(url.data(), url.size());
            entry.username.assign(server.username.data(), server.username.size());
            entry.credential.assign(server.credential.data(), server.credential.size());
            mIceServerStorage.push_back(std::move(entry));
        }
    }

    mIceServerCfgs.reserve(mIceServerStorage.size());
    for (auto & entry : mIceServerStorage)
    {
        esp_peer_ice_server_cfg_t cfg = {};
        cfg.stun_url                  = const_cast<char *>(entry.url.c_str());
        cfg.user                      = entry.username.empty() ? nullptr : const_cast<char *>(entry.username.c_str());
        cfg.psw                       = entry.credential.empty() ? nullptr : const_cast<char *>(entry.credential.c_str());
        mIceServerCfgs.push_back(cfg);
    }
}

Esp32PeerConnection::~Esp32PeerConnection()
{
    Close();
}

CHIP_ERROR Esp32PeerConnection::OpenPeer(esp_peer_role_t role)
{
    if (mPeer != nullptr)
    {
        return CHIP_NO_ERROR;
    }

    mState->role = role;

    esp_peer_default_cfg_t defaultCfg = {};
    defaultCfg.agent_recv_timeout     = kAgentRecvTimeoutMs;
    defaultCfg.rtp_cfg.send_pool_size = kRtpSendPoolBytes;
    defaultCfg.rtp_cfg.send_queue_num = kRtpSendQueueNum;
    defaultCfg.ipv6_support           = true;
    defaultCfg.keep_role              = true;
    defaultCfg.max_candidates         = 8;

    esp_peer_cfg_t peerCfg   = {};
    peerCfg.server_lists     = mIceServerCfgs.empty() ? nullptr : mIceServerCfgs.data();
    peerCfg.server_num       = static_cast<uint8_t>(std::min<size_t>(mIceServerCfgs.size(), UINT8_MAX));
    peerCfg.role             = role;
    peerCfg.ice_trans_policy = (mIceTransportPolicy == WebRTC::IceTransportPolicy::kRelay) ? ESP_PEER_ICE_TRANS_POLICY_RELAY
                                                                                           : ESP_PEER_ICE_TRANS_POLICY_ALL;
    peerCfg.audio_dir        = ESP_PEER_MEDIA_DIR_NONE;
    peerCfg.video_dir        = mSendVideo ? ESP_PEER_MEDIA_DIR_SEND_ONLY : ESP_PEER_MEDIA_DIR_NONE;
    if (mSendVideo)
    {
        peerCfg.video_info.codec  = ESP_PEER_VIDEO_CODEC_H264;
        peerCfg.video_info.width  = mVideoSource.GetVideoWidth();
        peerCfg.video_info.height = mVideoSource.GetVideoHeight();
        peerCfg.video_info.fps    = mVideoSource.GetActiveVideoFps();
    }
    peerCfg.no_auto_reconnect = true;
    peerCfg.extra_cfg         = &defaultCfg;
    peerCfg.extra_size        = sizeof(defaultCfg);
    peerCfg.ctx               = mState.get();
    peerCfg.on_state          = HandlePeerState;
    peerCfg.on_msg            = HandlePeerMsg;

    const esp_peer_ops_t * ops = esp_peer_get_default_impl();
    VerifyOrReturnError(ops != nullptr, CHIP_ERROR_NO_MEMORY);

    int err = esp_peer_open(&peerCfg, ops, &mPeer);
    if (err != ESP_PEER_ERR_NONE || mPeer == nullptr)
    {
        ChipLogError(Camera, "Esp32PeerConnection[%u]: esp_peer_open failed: %d", mSessionId, err);
        mPeer = nullptr;
        return CHIP_ERROR_INTERNAL;
    }

    auto cleanupOpenResources = [&]() {
        if (mLoopDoneSem != nullptr)
        {
            vSemaphoreDelete(mLoopDoneSem);
            mLoopDoneSem = nullptr;
        }
        if (mLoopTaskStack != nullptr)
        {
            heap_caps_free(mLoopTaskStack);
            mLoopTaskStack = nullptr;
        }
        if (mLoopTaskTcb != nullptr)
        {
            heap_caps_free(mLoopTaskTcb);
            mLoopTaskTcb = nullptr;
        }
        if (mPeer != nullptr)
        {
            esp_peer_close(mPeer);
            mPeer = nullptr;
        }
    };

    // esp_peer only runs peer_prepare() in peer_main_loop after esp_peer_new_connection() enters NEW_CONNECTION.
    // Call it before spawning the loop task so failures propagate synchronously and clean up mPeer.
    int newConnErr = esp_peer_new_connection(mPeer);
    if (newConnErr != ESP_PEER_ERR_NONE)
    {
        ChipLogError(Camera, "Esp32PeerConnection[%u]: esp_peer_new_connection failed: %d", mSessionId, newConnErr);
        cleanupOpenResources();
        return CHIP_ERROR_INTERNAL;
    }

    mLoopDoneSem   = xSemaphoreCreateBinary();
    mLoopTaskStack = static_cast<StackType_t *>(heap_caps_malloc(kPeerLoopStackSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    mLoopTaskTcb   = static_cast<StaticTask_t *>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (mLoopDoneSem == nullptr || mLoopTaskStack == nullptr || mLoopTaskTcb == nullptr)
    {
        ChipLogError(Camera, "Esp32PeerConnection[%u]: Failed to allocate peer loop task memory", mSessionId);
        cleanupOpenResources();
        return CHIP_ERROR_NO_MEMORY;
    }

    mLoopRunning.store(true, std::memory_order_release);
    mLoopTaskHandle = xTaskCreateStaticPinnedToCore(LoopTaskEntry, "esp_peer", kPeerLoopStackSize / sizeof(StackType_t), this,
                                                    kPeerLoopTaskPrio, mLoopTaskStack, mLoopTaskTcb, kPeerLoopTaskCore);
    if (mLoopTaskHandle == nullptr)
    {
        mLoopRunning.store(false, std::memory_order_release);
        cleanupOpenResources();
        return CHIP_ERROR_NO_MEMORY;
    }

    return CHIP_NO_ERROR;
}

void Esp32PeerConnection::EnqueueSignalingOp(SignalingOp op)
{
    std::lock_guard<std::mutex> lock(mSignalingQueueMutex);
    if (op.kind == SignalingOp::Kind::kCandidate)
    {
        size_t queuedCandidates = 0;
        for (const auto & existing : mSignalingQueue)
        {
            if (existing.kind == SignalingOp::Kind::kCandidate)
            {
                ++queuedCandidates;
            }
        }
        if (queuedCandidates >= kMaxPendingCandidates)
        {
            ChipLogDetail(Camera, "Esp32PeerConnection[%u]: Signaling candidate queue full, dropping candidate", mSessionId);
            return;
        }
    }
    mSignalingQueue.push_back(std::move(op));
}

void Esp32PeerConnection::FlushPendingCandidatesToQueue()
{
    if (mPendingCandidates.empty())
    {
        return;
    }
    std::lock_guard<std::mutex> lock(mSignalingQueueMutex);
    size_t queuedCandidates = 0;
    for (const auto & existing : mSignalingQueue)
    {
        if (existing.kind == SignalingOp::Kind::kCandidate)
        {
            ++queuedCandidates;
        }
    }
    for (auto & candidate : mPendingCandidates)
    {
        if (candidate.empty())
        {
            continue;
        }
        if (queuedCandidates >= kMaxPendingCandidates)
        {
            ChipLogDetail(Camera, "Esp32PeerConnection[%u]: Signaling candidate queue full during flush, dropping remainder",
                          mSessionId);
            break;
        }
        mSignalingQueue.push_back(SignalingOp{ SignalingOp::Kind::kCandidate, std::move(candidate) });
        ++queuedCandidates;
    }
    mPendingCandidates.clear();
}

void Esp32PeerConnection::ClearQueues()
{
    {
        std::lock_guard<std::mutex> lock(mSignalingQueueMutex);
        mSignalingQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(mVideoQueueMutex);
        mVideoQueue.clear();
    }
    mPendingCandidates.clear();
    mPendingRemoteOfferSdp.clear();
}

CHIP_ERROR Esp32PeerConnection::CreateOffer()
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire), CHIP_ERROR_INCORRECT_STATE);

    mState->expectedSdpTypes.push_back(WebRTC::SdpType::kOffer);
    if (mPeer == nullptr)
    {
        FlushPendingCandidatesToQueue();
        CHIP_ERROR err = OpenPeer(ESP_PEER_ROLE_CONTROLLING);
        if (err != CHIP_NO_ERROR)
        {
            mState->expectedSdpTypes.pop_back();
            ClearQueues();
            return err;
        }
        return CHIP_NO_ERROR;
    }

    EnqueueSignalingOp(SignalingOp{ SignalingOp::Kind::kNewConnection, {} });
    FlushPendingCandidatesToQueue();
    return CHIP_NO_ERROR;
}

CHIP_ERROR Esp32PeerConnection::CreateAnswer()
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire), CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(!mPendingRemoteOfferSdp.empty(), CHIP_ERROR_INCORRECT_STATE);

    std::string remoteOffer = std::move(mPendingRemoteOfferSdp);
    mPendingRemoteOfferSdp.clear();

    mState->expectedSdpTypes.push_back(WebRTC::SdpType::kAnswer);
    // Queue the remote offer before starting the loop task so RunPeerLoop() feeds it into
    // esp_peer_send_msg() ahead of the first esp_peer_main_loop() tick.
    EnqueueSignalingOp(SignalingOp{ SignalingOp::Kind::kSdp, std::move(remoteOffer) });
    FlushPendingCandidatesToQueue();

    if (mPeer == nullptr)
    {
        CHIP_ERROR err = OpenPeer(ESP_PEER_ROLE_CONTROLLED);
        if (err != CHIP_NO_ERROR)
        {
            mState->expectedSdpTypes.pop_back();
            ClearQueues();
            return err;
        }
    }

    return CHIP_NO_ERROR;
}

CHIP_ERROR Esp32PeerConnection::SetRemoteDescription(WebRTC::SdpType type, CharSpan sdp)
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire), CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(type == WebRTC::SdpType::kOffer || type == WebRTC::SdpType::kAnswer, CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE);
    VerifyOrReturnError(!sdp.empty(), CHIP_ERROR_INVALID_ARGUMENT);

    if (type == WebRTC::SdpType::kOffer)
    {
        mPendingRemoteOfferSdp.assign(sdp.data(), sdp.size());
        return CHIP_NO_ERROR;
    }

    VerifyOrReturnError(mPeer != nullptr, CHIP_ERROR_INCORRECT_STATE);
    EnqueueSignalingOp(SignalingOp{ SignalingOp::Kind::kSdp, std::string(sdp.data(), sdp.size()) });
    FlushPendingCandidatesToQueue();
    return CHIP_NO_ERROR;
}

CHIP_ERROR Esp32PeerConnection::AddRemoteCandidate(const WebRTC::IceCandidate & candidate)
{
    VerifyOrReturnError(!mState->closed.load(std::memory_order_acquire), CHIP_ERROR_INCORRECT_STATE);

    std::string normalized = NormalizeRemoteCandidate(candidate.candidate);
    if (normalized.empty())
    {
        return CHIP_NO_ERROR;
    }

    if (mPeer == nullptr || !mPendingRemoteOfferSdp.empty())
    {
        if (mPendingCandidates.size() < kMaxPendingCandidates)
        {
            mPendingCandidates.push_back(std::move(normalized));
        }
        return CHIP_NO_ERROR;
    }

    EnqueueSignalingOp(SignalingOp{ SignalingOp::Kind::kCandidate, std::move(normalized) });
    return CHIP_NO_ERROR;
}

void Esp32PeerConnection::Close()
{
    if (mState->closed.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    mPeerConnected.store(false, std::memory_order_release);
    // Remove video sink BEFORE stopping the peer so DispatchVideoFrame cannot enqueue into a closing peer.
    mVideoSource.RemoveVideoSink(this);

    mLoopRunning.store(false, std::memory_order_release);

    if (mLoopTaskHandle != nullptr)
    {
        if (mLoopDoneSem != nullptr)
        {
            xSemaphoreTake(mLoopDoneSem, portMAX_DELAY);
        }
        // Wait until the loop task suspends itself and finishes switching off its static stack
        // before deleting it and freeing its stack/TCB memory.
        while (eTaskGetState(mLoopTaskHandle) != eSuspended)
        {
            vTaskDelay(1);
        }
        vTaskDelay(1);
        vTaskDelete(mLoopTaskHandle);
        mLoopTaskHandle = nullptr;
    }

    mState->self = nullptr;
    mState->expectedSdpTypes.clear();

    if (mPeer != nullptr)
    {
        esp_peer_close(mPeer);
        mPeer = nullptr;
    }

    if (mLoopDoneSem != nullptr)
    {
        vSemaphoreDelete(mLoopDoneSem);
        mLoopDoneSem = nullptr;
    }
    if (mLoopTaskStack != nullptr)
    {
        heap_caps_free(mLoopTaskStack);
        mLoopTaskStack = nullptr;
    }
    if (mLoopTaskTcb != nullptr)
    {
        heap_caps_free(mLoopTaskTcb);
        mLoopTaskTcb = nullptr;
    }

    ClearQueues();
}

void Esp32PeerConnection::OnVideoFrame(uint32_t ptsMs, const uint8_t * data, size_t size, bool isKeyframe)
{
    if (mState->closed.load(std::memory_order_acquire) || !mPeerConnected.load(std::memory_order_acquire) || data == nullptr ||
        size == 0)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mVideoQueueMutex);
    if (!isKeyframe && mVideoQueue.size() >= kMaxQueuedVideoFrames)
    {
        ChipLogDetail(Camera, "Esp32PeerConnection[%u]: Video send queue full, dropping non-IDR frame", mSessionId);
        return;
    }

    QueuedVideoFrame frame;
    frame.ptsMs      = ptsMs;
    frame.isKeyframe = isKeyframe;
    frame.data.assign(data, data + size);

    if (isKeyframe)
    {
        // Drop stale frames so a fresh IDR reaches the peer with minimal latency.
        mVideoQueue.clear();
    }
    mVideoQueue.push_back(std::move(frame));
}

void Esp32PeerConnection::LoopTaskEntry(void * arg)
{
    auto * self = static_cast<Esp32PeerConnection *>(arg);
    self->RunPeerLoop();
    // Suspend only after RunPeerLoop() returns so all C++ stack locals have been destroyed before vTaskDelete().
    if (self->mLoopDoneSem != nullptr)
    {
        xSemaphoreGive(self->mLoopDoneSem);
    }
    vTaskSuspend(nullptr);
}

void Esp32PeerConnection::RunPeerLoop()
{
    std::vector<SignalingOp> pendingSignaling;
    std::deque<QueuedVideoFrame> pendingVideo;

    while (mLoopRunning.load(std::memory_order_acquire))
    {
        pendingSignaling.clear();
        {
            std::lock_guard<std::mutex> lock(mSignalingQueueMutex);
            pendingSignaling.swap(mSignalingQueue);
        }

        for (auto & op : pendingSignaling)
        {
            if (!mLoopRunning.load(std::memory_order_acquire))
            {
                break;
            }
            if (op.kind == SignalingOp::Kind::kNewConnection)
            {
                int err = esp_peer_new_connection(mPeer);
                if (err != ESP_PEER_ERR_NONE)
                {
                    ChipLogError(Camera, "Esp32PeerConnection[%u]: esp_peer_new_connection failed: %d", mSessionId, err);
                    ScheduleStateFailure(mState);
                }
            }
            else if (op.kind == SignalingOp::Kind::kSdp)
            {
                esp_peer_msg_t msg = {};
                msg.type           = ESP_PEER_MSG_TYPE_SDP;
                msg.data           = reinterpret_cast<uint8_t *>(op.payload.data());
                msg.size           = static_cast<int>(op.payload.size() + 1); // NUL-terminated for esp_peer SDP parser
                int err            = esp_peer_send_msg(mPeer, &msg);
                if (err != ESP_PEER_ERR_NONE)
                {
                    ChipLogError(Camera, "Esp32PeerConnection[%u]: esp_peer_send_msg(SDP) failed: %d", mSessionId, err);
                    ScheduleStateFailure(mState);
                }
            }
            else if (op.kind == SignalingOp::Kind::kCandidate)
            {
                esp_peer_msg_t msg = {};
                msg.type           = ESP_PEER_MSG_TYPE_CANDIDATE;
                msg.data           = reinterpret_cast<uint8_t *>(op.payload.data());
                msg.size           = static_cast<int>(op.payload.size());
                int err            = esp_peer_send_msg(mPeer, &msg);
                if (err != ESP_PEER_ERR_NONE)
                {
                    ChipLogError(Camera, "Esp32PeerConnection[%u]: esp_peer_send_msg(CANDIDATE) failed: %d", mSessionId, err);
                }
            }
        }

        pendingVideo.clear();
        {
            std::lock_guard<std::mutex> lock(mVideoQueueMutex);
            pendingVideo.swap(mVideoQueue);
        }

        if (mPeerConnected.load(std::memory_order_acquire))
        {
            for (auto & queued : pendingVideo)
            {
                if (!mLoopRunning.load(std::memory_order_acquire) || !mPeerConnected.load(std::memory_order_acquire))
                {
                    break;
                }
                esp_peer_video_frame_t frame = {};
                frame.pts                    = queued.ptsMs;
                frame.data                   = queued.data.data();
                frame.size                   = static_cast<int>(queued.data.size());
                int err                      = esp_peer_send_video(mPeer, &frame);
                if (err != ESP_PEER_ERR_NONE && err != ESP_PEER_ERR_WOULD_BLOCK)
                {
                    ChipLogDetail(Camera, "Esp32PeerConnection[%u]: esp_peer_send_video returned %d", mSessionId, err);
                }
            }
        }

        if (!mLoopRunning.load(std::memory_order_acquire))
        {
            break;
        }

        esp_peer_main_loop(mPeer);

        // Sleep 1 RTOS tick so lower-priority tasks on Core 0 are not starved.
        vTaskDelay(1);
    }

    if (mPeer != nullptr)
    {
        esp_peer_disconnect(mPeer);
    }
}

void Esp32PeerConnection::OnPeerConnectedOnMatterThread()
{
    if (mState->closed.load(std::memory_order_acquire))
    {
        return;
    }
    mPeerConnected.store(true, std::memory_order_release);
    if (mSendVideo)
    {
        mVideoSource.AddVideoSink(this);
    }
    mState->events.OnConnected();
}

void Esp32PeerConnection::OnPeerClosedOnMatterThread()
{
    if (mState->closed.load(std::memory_order_acquire))
    {
        return;
    }
    mPeerConnected.store(false, std::memory_order_release);
    mVideoSource.RemoveVideoSink(this);
    mState->events.OnClosed();
}

int Esp32PeerConnection::HandlePeerState(esp_peer_state_t state, void * ctx)
{
    auto * rawState = static_cast<CallbackState *>(ctx);
    if (rawState == nullptr || rawState->closed.load(std::memory_order_acquire))
    {
        return 0;
    }

    auto sharedState = rawState->weakSelf.lock();
    if (sharedState == nullptr)
    {
        return 0;
    }

    if (state == ESP_PEER_STATE_VIDEO_PLI_RECEIVED)
    {
        sharedState->videoSource.RequestKeyframe();
        return 0;
    }

    if (state != ESP_PEER_STATE_CONNECTED && state != ESP_PEER_STATE_DISCONNECTED && state != ESP_PEER_STATE_CONNECT_FAILED &&
        state != ESP_PEER_STATE_CLOSED)
    {
        return 0;
    }

    auto * evt = new (std::nothrow) PendingPeerEvent();
    if (evt == nullptr)
    {
        return 0;
    }
    evt->state     = std::move(sharedState);
    evt->kind      = PendingPeerEvent::Kind::kState;
    evt->peerState = state;
    SchedulePendingEvent(evt);
    return 0;
}

int Esp32PeerConnection::HandlePeerMsg(esp_peer_msg_t * msg, void * ctx)
{
    auto * rawState = static_cast<CallbackState *>(ctx);
    if (msg == nullptr || (msg->type != ESP_PEER_MSG_TYPE_SDP && msg->type != ESP_PEER_MSG_TYPE_CANDIDATE) ||
        msg->data == nullptr || msg->size <= 0 || rawState == nullptr || rawState->closed.load(std::memory_order_acquire))
    {
        return 0;
    }

    auto sharedState = rawState->weakSelf.lock();
    if (sharedState == nullptr)
    {
        return 0;
    }

    size_t len         = static_cast<size_t>(msg->size);
    const char * bytes = reinterpret_cast<const char *>(msg->data);
    while (len > 0 && bytes[len - 1] == '\0')
    {
        --len;
    }
    if (len == 0)
    {
        return 0;
    }

    auto * evt = new (std::nothrow) PendingPeerEvent();
    if (evt == nullptr)
    {
        return 0;
    }
    evt->state   = std::move(sharedState);
    evt->kind    = PendingPeerEvent::Kind::kMsg;
    evt->msgType = msg->type;
    evt->payload.assign(bytes, len);
    SchedulePendingEvent(evt);
    return 0;
}

Esp32PeerConnectionFactory::Esp32PeerConnectionFactory(Esp32VideoSource & videoSource) : mVideoSource(videoSource) {}

CHIP_ERROR Esp32PeerConnectionFactory::Create(const SessionConfig & config, WebRTC::PeerConnection::Events & events,
                                              std::unique_ptr<WebRTC::PeerConnection> & outPeerConnection)
{
    if (config.sFrameConfig.has_value())
    {
        ChipLogError(Camera, "Esp32PeerConnectionFactory: SFrame media encryption is not supported");
        return CHIP_IM_GLOBAL_STATUS(DynamicConstraintError);
    }

    if (!mCertPreGenerated)
    {
        int err = esp_peer_pre_generate_cert();
        if (err == ESP_PEER_ERR_NONE)
        {
            mCertPreGenerated = true;
        }
        else
        {
            ChipLogError(Camera, "Esp32PeerConnectionFactory: esp_peer_pre_generate_cert failed: %d", err);
        }
    }

    std::unique_ptr<Esp32PeerConnection> peer(new (std::nothrow) Esp32PeerConnection(config, events, mVideoSource));
    VerifyOrReturnError(peer != nullptr, CHIP_ERROR_NO_MEMORY);
    outPeerConnection = std::move(peer);
    return CHIP_NO_ERROR;
}

} // namespace chip::app
