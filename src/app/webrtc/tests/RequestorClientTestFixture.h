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

#include <lib/support/tests/ExtraPwTestMacros.h>
#include <pw_unit_test/framework.h>

#include <app/CASESessionManager.h>
#include <app/MessageDef/StatusIB.h>
#include <app/webrtc/WebRTCTransportRequestorClient.h>
#include <clusters/WebRTCTransportRequestor/Ids.h>
#include <lib/core/CHIPCore.h>
#include <lib/core/TLV.h>
#include <messaging/ExchangeMgr.h>
#include <transport/GroupSession.h>

#include <optional>
#include <string>
#include <vector>

namespace chip::app::WebRTC::Testing {

inline const ScopedNodeId kPeerA(0x1111, 1);
inline const ScopedNodeId kPeerB(0x2222, 2);
inline constexpr EndpointId kEndpointA = 1;
inline constexpr EndpointId kEndpointB = 3;

class RecordingCallback : public WebRTCTransportRequestorClient::Callback
{
public:
    struct Result
    {
        uint16_t sessionId;
        CHIP_ERROR err;
        Protocols::InteractionModel::Status status;
    };

    void OnCommandResult(uint16_t sessionId, CHIP_ERROR err, Protocols::InteractionModel::Status status) override
    {
        results.push_back({ sessionId, err, status });
    }

    std::vector<Result> results;
};

class InterceptingRequestorClient : public WebRTCTransportRequestorClient
{
public:
    using WebRTCTransportRequestorClient::PendingRequest;
    using WebRTCTransportRequestorClient::WebRTCTransportRequestorClient;

    struct SentRecord
    {
        PendingRequest * request = nullptr;
        CommandType type;
        uint16_t wireSessionId = 0;
        std::string sdp;
        std::vector<std::string> candidates;
        std::vector<std::optional<std::string>> sdpMids;
        std::vector<DataModel::Nullable<uint16_t>> sdpMLineIndexes;
        Clusters::Globals::WebRTCEndReasonEnum endReason = Clusters::Globals::WebRTCEndReasonEnum::kUnknownEnumValue;
    };

    void EstablishSession(PendingRequest & request) override
    {
        establishedPeers.push_back(request.peer);
        queuedRequests.push_back(&request);
        if (syncFailureError != CHIP_NO_ERROR)
        {
            SimulateCaseFailure(&request, syncFailureError);
            return;
        }
        if (autoConnectSync)
        {
            SimulateConnected(&request);
        }
    }

    void SimulateConnected(PendingRequest * request)
    {
        ASSERT_NE(request, nullptr);
        request->onConnected.mCall(request->onConnected.mContext, mDummyExchangeMgr, SessionHandle(mDummySession));
    }

    CHIP_ERROR InvokeOnSession(PendingRequest & request, CommandId commandId, const DataModel::EncodableToTLV & payload,
                               Messaging::ExchangeManager & exchangeMgr, const SessionHandle & sessionHandle) override
    {
        ReturnErrorOnFailure(invokeError);

        uint8_t tlvBuf[1024];
        TLV::TLVWriter writer;
        writer.Init(tlvBuf);
        ReturnErrorOnFailure(payload.EncodeTo(writer, TLV::AnonymousTag()));

        TLV::TLVReader reader;
        reader.Init(tlvBuf, writer.GetLengthWritten());
        ReturnErrorOnFailure(reader.Next());

        request.commandSender = Platform::MakeUnique<CommandSender>(nullptr, nullptr, std::nullopt);
        VerifyOrReturnError(request.commandSender != nullptr, CHIP_ERROR_NO_MEMORY);

        SentRecord record;
        record.request = &request;
        record.type    = request.commandType;
        switch (commandId)
        {
        case Clusters::WebRTCTransportRequestor::Commands::Offer::Id: {
            Clusters::WebRTCTransportRequestor::Commands::Offer::DecodableType cmd;
            ReturnErrorOnFailure(cmd.Decode(reader));
            record.wireSessionId = cmd.webRTCSessionID;
            record.sdp.assign(cmd.sdp.data(), cmd.sdp.size());
            break;
        }
        case Clusters::WebRTCTransportRequestor::Commands::Answer::Id: {
            Clusters::WebRTCTransportRequestor::Commands::Answer::DecodableType cmd;
            ReturnErrorOnFailure(cmd.Decode(reader));
            record.wireSessionId = cmd.webRTCSessionID;
            record.sdp.assign(cmd.sdp.data(), cmd.sdp.size());
            break;
        }
        case Clusters::WebRTCTransportRequestor::Commands::ICECandidates::Id: {
            Clusters::WebRTCTransportRequestor::Commands::ICECandidates::DecodableType cmd;
            ReturnErrorOnFailure(cmd.Decode(reader));
            record.wireSessionId = cmd.webRTCSessionID;
            auto iter            = cmd.ICECandidates.begin();
            while (iter.Next())
            {
                const auto & c = iter.GetValue();
                record.candidates.emplace_back(c.candidate.data(), c.candidate.size());
                record.sdpMids.push_back(c.SDPMid.IsNull()
                                             ? std::nullopt
                                             : std::make_optional(std::string(c.SDPMid.Value().data(), c.SDPMid.Value().size())));
                record.sdpMLineIndexes.push_back(c.SDPMLineIndex);
            }
            ReturnErrorOnFailure(iter.GetStatus());
            break;
        }
        case Clusters::WebRTCTransportRequestor::Commands::End::Id: {
            Clusters::WebRTCTransportRequestor::Commands::End::DecodableType cmd;
            ReturnErrorOnFailure(cmd.Decode(reader));
            record.wireSessionId = cmd.webRTCSessionID;
            record.endReason     = cmd.reason;
            break;
        }
        default:
            return CHIP_ERROR_INVALID_ARGUMENT;
        }
        sentRecords.push_back(std::move(record));
        return CHIP_NO_ERROR;
    }

    void SimulateCaseFailure(PendingRequest * request, CHIP_ERROR err)
    {
        request->onConnectionFailure.mCall(request->onConnectionFailure.mContext, request->peer, err);
    }

    void CompleteWithResponse(PendingRequest * request, Protocols::InteractionModel::Status status)
    {
        CommandSender * sender = request->commandSender.get();
        ConcreteCommandPath path(request->endpoint, Clusters::WebRTCTransportRequestor::Id, 0);
        StatusIB statusIB(status);
        CommandSender::ResponseData response{ path, statusIB, nullptr, NullOptional };
        request->OnResponse(sender, response);
        request->OnDone(sender);
    }

    void CompleteWithError(PendingRequest * request, CHIP_ERROR err)
    {
        CommandSender * sender = request->commandSender.get();
        CommandSender::ErrorData errorData{ err };
        request->OnError(sender, errorData);
        request->OnDone(sender);
    }

    bool autoConnectSync        = true;
    CHIP_ERROR syncFailureError = CHIP_NO_ERROR;
    CHIP_ERROR invokeError      = CHIP_NO_ERROR;
    std::vector<ScopedNodeId> establishedPeers;
    std::vector<PendingRequest *> queuedRequests;
    std::vector<SentRecord> sentRecords;

private:
    Messaging::ExchangeManager mDummyExchangeMgr;
    Transport::IncomingGroupSession mDummySession{ 1, 1, 1 };
};

struct TestWebRTCTransportRequestorClient : public ::testing::Test
{
    static void SetUpTestSuite() { ASSERT_SUCCESS(Platform::MemoryInit()); }
    static void TearDownTestSuite() { Platform::MemoryShutdown(); }

    CASESessionManager caseSessionManager;
};

} // namespace chip::app::WebRTC::Testing
