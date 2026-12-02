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
#include <lib/support/CHIPFaultInjection.h>

namespace {

using namespace chip;
using namespace chip::app;
using namespace chip::app::WebRTC;
using namespace chip::app::WebRTC::Testing;
using namespace chip::Protocols::InteractionModel;

TEST_F(TestWebRTCTransportRequestorClient, FaultInjectionModifiesWirePayloads)
{
    InterceptingRequestorClient client(caseSessionManager);
    RecordingCallback cb;

    auto & faultMgr = chip::FaultInjection::GetManager();
    faultMgr.FailAtFault(chip::FaultInjection::kFault_ModifyWebRTCOfferSessionId, 0, 1);
    faultMgr.FailAtFault(chip::FaultInjection::kFault_ModifyWebRTCAnswerSessionId, 0, 1);
    faultMgr.FailAtFault(chip::FaultInjection::kFault_ModifyWebRTCICECandidatesSessionId, 0, 1);
    faultMgr.FailAtFault(chip::FaultInjection::kFault_EmptyWebRTCICECandidatesList, 0, 1);

    Clusters::Globals::Structs::ICECandidateStruct::Type cand;
    cand.candidate = "cand"_span;
    cand.SDPMid.SetNull();
    cand.SDPMLineIndex.SetNull();

    ASSERT_SUCCESS(client.SendOffer(kPeerA, kEndpointA, 5, "v=0"_span, &cb));
    ASSERT_SUCCESS(client.SendAnswer(kPeerA, kEndpointA, 6, "v=0"_span, &cb));
    ASSERT_SUCCESS(client.SendICECandidates(kPeerA, kEndpointA, 7, Span(&cand, 1), &cb));

    ASSERT_EQ(client.sentRecords.size(), 3u);
    EXPECT_EQ(client.sentRecords[0].wireSessionId, 6u);
    EXPECT_EQ(client.sentRecords[1].wireSessionId, 7u);
    EXPECT_EQ(client.sentRecords[2].wireSessionId, 8u);
    EXPECT_TRUE(client.sentRecords[2].candidates.empty());

    // Internal sessionId reported to callback must remain unmodified.
    client.CompleteWithResponse(client.sentRecords[0].request, Status::Success);
    client.CompleteWithResponse(client.sentRecords[1].request, Status::Success);
    client.CompleteWithResponse(client.sentRecords[2].request, Status::Success);

    ASSERT_EQ(cb.results.size(), 3u);
    EXPECT_EQ(cb.results[0].sessionId, 5u);
    EXPECT_EQ(cb.results[1].sessionId, 6u);
    EXPECT_EQ(cb.results[2].sessionId, 7u);
}

} // namespace
