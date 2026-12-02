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

#include <app/webrtc/tests/RequestorClientTestFixture.h>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::WebRTC;
using namespace chip::app::WebRTC::Testing;
using namespace chip::Protocols::InteractionModel;

TEST_F(TestWebRTCTransportRequestorClient, ValidationRejectsInvalidInputs)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    EXPECT_EQ(client.SendOffer(ScopedNodeId(), kEndpointA, 1, "v=0"_span, &cb), CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(client.SendOffer(kPeerA, kInvalidEndpointId, 1, "v=0"_span, &cb), CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(client.SendOffer(kPeerA, kEndpointA, 1, ""_span, &cb), CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(client.SendAnswer(kPeerA, kEndpointA, 1, ""_span, &cb), CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(client.SendICECandidates(kPeerA, kEndpointA, 1, {}, &cb), CHIP_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(client.SendEnd(kPeerA, kEndpointA, 1, Clusters::Globals::WebRTCEndReasonEnum::kUnknownEnumValue, &cb),
              CHIP_ERROR_INVALID_ARGUMENT);

    EXPECT_EQ(client.PendingRequestCount(), 0u);
    EXPECT_TRUE(cb.results.empty());
}

TEST_F(TestWebRTCTransportRequestorClient, ConcurrentSessionsAndPipelinedCommands)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    Clusters::Globals::Structs::ICECandidateStruct::Type cand;
    cand.candidate = "candidate:1 1 UDP 1 192.0.2.1 5000 typ host"_span;
    cand.SDPMid.SetNonNull("video"_span);
    cand.SDPMLineIndex.SetNonNull(0);

    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 10, "v=0 offer10"_span, &cb));
    ASSERT_SUCCESS(client.SendICECandidates(kPeerA, kEndpointA, 10, Span(&cand, 1), &cb));
    ASSERT_SUCCESS(client.SendAnswer(kPeerB, kEndpointB, 20, "v=0 answer20"_span, &cb));

    ASSERT_EQ(client.PendingRequestCount(), 3u);
    ASSERT_EQ(client.sentRecords.size(), 3u);

    auto * reqOffer10 = client.sentRecords[0].request;
    auto * reqIce10   = client.sentRecords[1].request;
    auto * reqAns20   = client.sentRecords[2].request;

    // Complete out of order
    client.CompleteWithResponse(reqAns20, Status::Success);
    client.CompleteWithResponse(reqIce10, Status::Success);
    client.CompleteWithResponse(reqOffer10, Status::Success);

    EXPECT_EQ(client.PendingRequestCount(), 0u);
    ASSERT_EQ(cb.results.size(), 3u);
    EXPECT_EQ(cb.results[0].sessionId, 20u);
    EXPECT_EQ(cb.results[0].status, Status::Success);
    EXPECT_EQ(cb.results[1].sessionId, 10u);
    EXPECT_EQ(cb.results[1].status, Status::Success);
    EXPECT_EQ(cb.results[2].sessionId, 10u);
    EXPECT_EQ(cb.results[2].status, Status::Success);
}

TEST_F(TestWebRTCTransportRequestorClient, CandidateNullabilityAndEndPayload)
{
    InterceptingRequestorClient client(caseSessionManager);

    Clusters::Globals::Structs::ICECandidateStruct::Type cands[2];
    cands[0].candidate = "cand0"_span;
    cands[0].SDPMid.SetNonNull("0"_span);
    cands[0].SDPMLineIndex.SetNonNull(0);

    cands[1].candidate = "cand1"_span;
    cands[1].SDPMid.SetNull();
    cands[1].SDPMLineIndex.SetNull();

    ASSERT_SUCCESS(client.SendICECandidates(kPeerA, kEndpointA, 42, Span(cands, 2)));
    ASSERT_SUCCESS(client.SendEnd(kPeerA, kEndpointA, 42, Clusters::Globals::WebRTCEndReasonEnum::kPrivacyMode));

    ASSERT_EQ(client.sentRecords.size(), 2u);
    const auto & iceRec = client.sentRecords[0];
    EXPECT_EQ(iceRec.wireSessionId, 42u);
    ASSERT_EQ(iceRec.candidates.size(), 2u);
    EXPECT_EQ(iceRec.candidates[0], "cand0");
    ASSERT_TRUE(iceRec.sdpMids[0].has_value());
    EXPECT_EQ(*iceRec.sdpMids[0], "0");
    EXPECT_FALSE(iceRec.sdpMLineIndexes[0].IsNull());
    EXPECT_EQ(iceRec.sdpMLineIndexes[0].Value(), 0u);

    EXPECT_EQ(iceRec.candidates[1], "cand1");
    EXPECT_FALSE(iceRec.sdpMids[1].has_value());
    EXPECT_TRUE(iceRec.sdpMLineIndexes[1].IsNull());

    const auto & endRec = client.sentRecords[1];
    EXPECT_EQ(endRec.wireSessionId, 42u);
    EXPECT_EQ(endRec.endReason, Clusters::Globals::WebRTCEndReasonEnum::kPrivacyMode);

    client.CancelAll();
}

TEST_F(TestWebRTCTransportRequestorClient, CaseFailureAndImErrors)
{
    InterceptingRequestorClient client(caseSessionManager);
    client.autoConnectSync = false;
    RecordingCallback cb;

    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 1, "v=0"_span, &cb));
    ASSERT_EQ(client.queuedRequests.size(), 1u);
    client.SimulateCaseFailure(client.queuedRequests[0], CHIP_ERROR_TIMEOUT);

    EXPECT_EQ(client.PendingRequestCount(), 0u);
    ASSERT_EQ(cb.results.size(), 1u);
    EXPECT_EQ(cb.results[0].sessionId, 1u);
    EXPECT_EQ(cb.results[0].err, CHIP_ERROR_TIMEOUT);
    EXPECT_EQ(cb.results[0].status, Status::Failure);

    client.autoConnectSync = true;
    ASSERT_SUCCESS(client.SendAnswer(kPeerA, kEndpointA, 2, "v=0"_span, &cb));
    ASSERT_SUCCESS(client.SendEnd(kPeerA, kEndpointA, 3, Clusters::Globals::WebRTCEndReasonEnum::kUserHangup, &cb));

    client.CompleteWithResponse(client.sentRecords[0].request, Status::NotFound);
    client.CompleteWithError(client.sentRecords[1].request, StatusIB(Status::Busy).ToChipError());

    ASSERT_EQ(cb.results.size(), 3u);
    EXPECT_EQ(cb.results[1].sessionId, 2u);
    EXPECT_EQ(cb.results[1].status, Status::NotFound);
    EXPECT_EQ(cb.results[2].sessionId, 3u);
    EXPECT_EQ(cb.results[2].status, Status::Busy);
}

TEST_F(TestWebRTCTransportRequestorClient, CancelForSessionPreservesOtherSessions)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    Clusters::Globals::Structs::ICECandidateStruct::Type cand;
    cand.candidate = "cand"_span;
    cand.SDPMid.SetNull();
    cand.SDPMLineIndex.SetNull();

    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 10, "v=0"_span, &cb));
    ASSERT_SUCCESS(client.SendICECandidates(kPeerA, kEndpointA, 10, Span(&cand, 1), &cb));
    ASSERT_SUCCESS(client.SendAnswer(kPeerB, kEndpointB, 20, "v=0"_span, &cb));
    EXPECT_EQ(client.PendingRequestCount(), 3u);

    client.CancelForSession(10);
    EXPECT_EQ(client.PendingRequestCount(), 1u);

    client.CompleteWithResponse(client.sentRecords[2].request, Status::Success);
    EXPECT_EQ(client.PendingRequestCount(), 0u);
    ASSERT_EQ(cb.results.size(), 1u);
    EXPECT_EQ(cb.results[0].sessionId, 20u);
}

TEST_F(TestWebRTCTransportRequestorClient, SyncEstablishFailurePropagatesReturnErrorAndBoundsQueue)
{
    InterceptingRequestorClient client(caseSessionManager, /* maxPendingRequests = */ 2);
    RecordingCallback cb;

    client.syncFailureError = CHIP_ERROR_TIMEOUT;
    EXPECT_EQ(client.SendOffer(kPeerA, kEndpointA, 1, "v=0"_span, &cb), CHIP_ERROR_TIMEOUT);
    EXPECT_EQ(client.PendingRequestCount(), 0u);
    EXPECT_TRUE(cb.results.empty());

    client.syncFailureError = CHIP_NO_ERROR;
    client.autoConnectSync  = false;
    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 1, "v=0"_span, &cb));
    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 2, "v=0"_span, &cb));
    EXPECT_EQ(client.SendOffer(kPeerA, kEndpointA, 3, "v=0"_span, &cb), CHIP_ERROR_NO_MEMORY);
    EXPECT_EQ(client.PendingRequestCount(), 2u);

    client.CancelAll();
    EXPECT_EQ(client.PendingRequestCount(), 0u);
}

TEST_F(TestWebRTCTransportRequestorClient, SendCommandFailurePropagatesSyncAndAsync)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    // Synchronous SendCommand failure returns error directly without invoking callback.
    client.invokeError = CHIP_ERROR_NO_MEMORY;
    EXPECT_EQ(client.SendOffer(kPeerA, kEndpointA, 1, "v=0"_span, &cb), CHIP_ERROR_NO_MEMORY);
    EXPECT_EQ(client.PendingRequestCount(), 0u);
    EXPECT_TRUE(cb.results.empty());

    // Asynchronous SendCommand failure removes request and notifies callback.
    client.autoConnectSync = false;
    ASSERT_SUCCESS(client.SendAnswer(kPeerA, kEndpointA, 2, "v=0"_span, &cb));
    ASSERT_EQ(client.queuedRequests.size(), 2u);
    client.SimulateConnected(client.queuedRequests[1]);
    EXPECT_EQ(client.PendingRequestCount(), 0u);
    ASSERT_EQ(cb.results.size(), 1u);
    EXPECT_EQ(cb.results[0].sessionId, 2u);
    EXPECT_EQ(cb.results[0].err, CHIP_ERROR_NO_MEMORY);
    EXPECT_EQ(cb.results[0].status, Status::Failure);
}

TEST_F(TestWebRTCTransportRequestorClient, OnDoneWithoutResponseReportsIncorrectState)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 5, "v=0"_span, &cb));
    auto * req = client.sentRecords[0].request;
    req->OnDone(req->commandSender.get());

    EXPECT_EQ(client.PendingRequestCount(), 0u);
    ASSERT_EQ(cb.results.size(), 1u);
    EXPECT_EQ(cb.results[0].sessionId, 5u);
    EXPECT_EQ(cb.results[0].err, CHIP_ERROR_INCORRECT_STATE);
    EXPECT_EQ(cb.results[0].status, Status::Failure);
}

} // namespace
