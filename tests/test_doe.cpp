// SPDX-License-Identifier: MIT
//
// Self-contained test suite for the DOE mailbox security library.
// Builds with CMake target `doe_tests` (ctest: doe_unit_tests).

#include "doe/agent.hpp"
#include "doe/assembler.hpp"
#include "doe/discovery.hpp"
#include "doe/frame_parser.hpp"
#include "doe/mailbox.hpp"
#include "doe/session.hpp"
#include "doe/whitelist.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace doe;

namespace {

std::atomic<long> g_checks{0};
std::atomic<long> g_failures{0};

void checkTrue(bool condition, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s:%d: CHECK(%s)\n", file, line, expr);
    }
}

#define CHECK(cond) checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(a, b) CHECK((a) == (b))
#define CHECK_NE(a, b) CHECK(!((a) == (b)))

std::vector<std::uint32_t> bytesToDwords(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint32_t> dwords;
    for (std::size_t i = 0; i + 4U <= bytes.size(); i += 4U) {
        dwords.push_back(static_cast<std::uint32_t>(bytes[i]) |
                         (static_cast<std::uint32_t>(bytes[i + 1]) << 8) |
                         (static_cast<std::uint32_t>(bytes[i + 2]) << 16) |
                         (static_cast<std::uint32_t>(bytes[i + 3]) << 24));
    }
    return dwords;
}

std::vector<std::uint8_t> markerPayload(std::uint32_t tag, std::uint32_t a,
                                       std::uint32_t b) {
    std::vector<std::uint8_t> payload(12);
    auto put32 = [&](std::size_t offset, std::uint32_t value) {
        payload[offset] = static_cast<std::uint8_t>(value & 0xFFU);
        payload[offset + 1] =
            static_cast<std::uint8_t>((value >> 8) & 0xFFU);
        payload[offset + 2] =
            static_cast<std::uint8_t>((value >> 16) & 0xFFU);
        payload[offset + 3] =
            static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    };
    put32(0, tag);
    put32(4, a);
    put32(8, b);
    return payload;
}

// ---------------------------------------------------------------------------
// Wire format
// ---------------------------------------------------------------------------

void testWireLayout() {
    std::vector<std::uint8_t> payload = {0xEF, 0xBE, 0xAD, 0xDE};
    auto frame = encodeFrame(ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm},
                             payload);
    CHECK(frame.ok());
    const std::vector<std::uint8_t> expected = {
        0x01, 0x00, 0x01, 0x00, // DW0: VID=0x0001, Type=0x01
        0x03, 0x00, 0x00, 0x00, // DW1: Length=3 DWs
        0xEF, 0xBE, 0xAD, 0xDE  // DW2 payload
    };
    CHECK_EQ(frame.value().size(), expected.size());
    CHECK(std::memcmp(frame.value().data(), expected.data(), expected.size()) == 0);

    auto header = DoeHeader::fromWords(0x00010001U, 3U);
    CHECK(header.ok());
    CHECK_EQ(header.value().protocol.vendor_id, 0x0001U);
    CHECK_EQ(static_cast<unsigned>(header.value().protocol.type), 0x01U);
    CHECK_EQ(header.value().length_dwords, 3U);
    CHECK_EQ(header.value().headerWord0(), 0x00010001U);
    CHECK_EQ(header.value().headerWord1(), 3U);

    auto discovery_req = makeDiscoveryRequest(0U);
    CHECK(discovery_req.ok());
    const ProtocolId expected_discovery_proto{spec::kPciSigVendorId,
                                              spec::kTypeDiscovery};
    CHECK(discovery_req.value().protocol() == expected_discovery_proto);
    CHECK_EQ(discovery_req.value().header.length_dwords, 3U);
    CHECK_EQ(discovery_req.value().payload[0], 0U);
}

void testLengthBoundaries() {
    auto too_small = DoeHeader::fromWords(0x00000000U, 1U);
    CHECK(!too_small.ok());
    CHECK_EQ(too_small.code(), ErrorCode::LengthTooSmall);

    // Raw length field 0 encodes the spec maximum of 2^18 DWs.
    auto max_encoded = DoeHeader::fromWords(0x00010001U, 0U);
    CHECK(max_encoded.ok());
    CHECK_EQ(max_encoded.value().length_dwords, spec::kMaxLengthDwords);
    CHECK_EQ(max_encoded.value().totalBytes(), spec::kMaxObjectBytes);

    DoeHeader max_header;
    max_header.length_dwords = spec::kMaxLengthDwords;
    CHECK_EQ(max_header.headerWord1(), 0U);

    auto raw_max = DoeHeader::fromWords(0, spec::kHeader2LengthMask);
    CHECK(raw_max.ok());
    CHECK_EQ(raw_max.value().length_dwords, spec::kLengthFieldMax);

    // Declared 4 DWs (16 bytes) but only 12 present -> truncated.
    std::vector<std::uint8_t> short_frame = {
        0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00};
    auto truncated = parseFrame(short_frame);
    CHECK(!truncated.ok());
    CHECK_EQ(truncated.code(), ErrorCode::TruncatedObject);

    // Header-only object (length 2) is valid.
    std::vector<std::uint8_t> header_only = {
        0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00};
    auto ho = parseFrame(header_only);
    CHECK(ho.ok());
    CHECK_EQ(ho.value().payload.size(), 0U);

    // Trailing bytes beyond declared frame are a boundary violation.
    std::vector<std::uint8_t> trailing = header_only;
    trailing.push_back(0x00);
    auto tr = parseFrame(trailing);
    CHECK(!tr.ok());
    CHECK_EQ(tr.code(), ErrorCode::TrailingData);

    // Policy cap tighter than spec.
    PolicyLimits tight;
    tight.max_total_dwords = 4;
    std::vector<std::uint8_t> too_long(20, 0);
    too_long[0] = 0x01; // VID low
    too_long[2] = 0x01; // type at byte 2 (bits 16..23)
    too_long[4] = 0x05; // length = 5 DWs
    auto capped = parseFrame(too_long, tight);
    CHECK(!capped.ok());
    CHECK_EQ(capped.code(), ErrorCode::LengthTooLarge);

    // Payload pushing total past 2^18 DW is rejected at encode.
    std::vector<std::uint8_t> huge(
        static_cast<std::size_t>(spec::kMaxLengthDwords - 1U) * 4U, 0);
    auto huge_frame = encodeFrame(ProtocolId{1, 1}, huge);
    CHECK(!huge_frame.ok());
    CHECK_EQ(huge_frame.code(), ErrorCode::LengthTooLarge);

    // Unaligned payload is zero-padded to DW boundary.
    std::vector<std::uint8_t> odd = {1, 2, 3, 4, 5};
    auto padded = encodeFrame(ProtocolId{1, 1}, odd);
    CHECK(padded.ok());
    CHECK_EQ(padded.value().size(), 16U); // 8 header + 8 padded payload
    auto parsed_padded = parseFrame(padded.value());
    CHECK(parsed_padded.ok());
    CHECK_EQ(parsed_padded.value().payload.size(), 8U);
    CHECK(std::memcmp(parsed_padded.value().payload.data(), odd.data(), 5) == 0);
    CHECK_EQ(parsed_padded.value().payload[5], 0U);
}

void testStreamDecoder() {
    FrameDecoder decoder;
    const std::vector<std::uint32_t> words = {
        0x00010001U, 0x00000003U, 0xDEADBEEFU};
    for (std::size_t i = 0; i < words.size(); ++i) {
        Status feed_error;
        bool accepted = decoder.pushDword(words[i], &feed_error);
        CHECK(accepted);
        CHECK(feed_error.ok());
        if (i + 1 < words.size()) {
            CHECK(!decoder.finished());
        }
    }
    CHECK(decoder.finished());
    const ProtocolId expected_spdm_proto{0x0001U, 0x01U};
    CHECK(decoder.object().header.protocol == expected_spdm_proto);
    CHECK_EQ(decoder.object().payload.size(), 4U);
    CHECK_EQ(decoder.object().payload[0], 0xEFU);
    CHECK_EQ(decoder.object().payload[3], 0xDEU);

    // One extra DW after completion is an overflow.
    Status extra_error;
    bool extra_accepted = decoder.pushDword(0x12345678U, &extra_error);
    CHECK(!extra_accepted);
    CHECK_EQ(extra_error.code, ErrorCode::PayloadOverflow);
    CHECK(decoder.failed());

    // Malformed header length through the streaming path.
    FrameDecoder bad;
    Status e1;
    CHECK(bad.pushDword(0x00010000U, &e1));
    Status e2;
    CHECK(!bad.pushDword(0x00000001U, &e2));
    CHECK_EQ(e2.code, ErrorCode::LengthTooSmall);

    // Byte-at-a-time feed.
    auto frame = encodeFrame(ProtocolId{0x0001, 0x02},
                             markerPayload(0xCAFE, 1, 2));
    CHECK(frame.ok());
    FrameDecoder byte_decoder;
    for (std::uint8_t byte : frame.value()) {
        CHECK(byte_decoder.pushBytes(&byte, 1));
    }
    CHECK(byte_decoder.finished());
    CHECK_EQ(byte_decoder.object().payload, markerPayload(0xCAFE, 1, 2));
}

void testWhitelistAndPolicy() {
    ProtocolWhitelist list = ProtocolWhitelist::secureDefaults();
    CHECK_EQ(list.size(), 3U);
    CHECK(list.allows(ProtocolId{0x0001, 0x00}));
    CHECK(list.allows(ProtocolId{0x0001, 0x01}));
    CHECK(list.allows(ProtocolId{0x0001, 0x02}));

    CHECK_EQ(list.checkProtocol(ProtocolId{0xBADF, 0x09}).code,
             ErrorCode::VendorNotAllowed);
    CHECK_EQ(list.checkProtocol(ProtocolId{0x0001, 0x7F}).code,
             ErrorCode::ProtocolNotAllowed);

    list.allow(0x51A7U, 0x10U);
    CHECK(list.allows(0x51A7U, 0x10U));
    CHECK(list.checkProtocol(ProtocolId{0x51A7, 0x10}).ok());
    CHECK(list.revoke(ProtocolId{0x51A7, 0x10}));
    CHECK(!list.allows(0x51A7U, 0x10U));

    ProtocolWhitelist empty;
    CHECK(empty.empty());
    CHECK_EQ(empty.checkProtocol(ProtocolId{1, 1}).code,
             ErrorCode::WhitelistEmpty);

    SecurityPolicy policy;
    DoeDataObject denied;
    denied.header.protocol = ProtocolId{0xDEAD, 0x01};
    denied.header.length_dwords = 2;
    CHECK_EQ(policy.inspectObject(denied, Direction::Request).code,
             ErrorCode::VendorNotAllowed);

    SecurityPolicy tight;
    tight.limits = PolicyLimits::embedded(8);
    DoeHeader huge_header;
    huge_header.protocol = ProtocolId{1, 1};
    huge_header.length_dwords = 64;
    CHECK_EQ(tight.inspectHeader(huge_header, Direction::Response).code,
             ErrorCode::LengthTooLarge);
}

void testSequencedAssembler() {
    SequencedAssembler asmbler(64);
    CHECK(asmbler.submit(0, reinterpret_cast<const std::uint8_t*>("AAAA"), 4).ok());
    CHECK(asmbler.submit(1, reinterpret_cast<const std::uint8_t*>("BBBB"), 4).ok());
    CHECK(asmbler.submit(2, reinterpret_cast<const std::uint8_t*>("CCCC"), 4).ok());
    CHECK(asmbler.finish(12).ok());
    CHECK_EQ(asmbler.data().size(), 12U);
    CHECK(std::memcmp(asmbler.data().data(), "AAAABBBBCCCC", 12) == 0);

    SequencedAssembler gap(64);
    CHECK(gap.submit(0, reinterpret_cast<const std::uint8_t*>("A"), 1).ok());
    Status gap_status = gap.submit(2, reinterpret_cast<const std::uint8_t*>("C"), 1);
    CHECK(!gap_status.ok());
    CHECK_EQ(gap_status.code, ErrorCode::BadFragmentSequence);
    CHECK_EQ(gap.size(), 1U); // rejected chunk did not pollute buffer

    Status dup = gap.submit(0, reinterpret_cast<const std::uint8_t*>("B"), 1);
    CHECK_EQ(dup.code, ErrorCode::BadFragmentSequence);

    SequencedAssembler overflow(4);
    CHECK(overflow.submit(0, reinterpret_cast<const std::uint8_t*>("AAAA"), 4).ok());
    CHECK_EQ(overflow.submit(1, reinterpret_cast<const std::uint8_t*>("B"), 1).code,
             ErrorCode::LengthTooLarge);

    SequencedAssembler mismatch(64);
    mismatch.submit(0, reinterpret_cast<const std::uint8_t*>("ABC"), 3);
    CHECK_EQ(mismatch.finish(4).code, ErrorCode::LengthMismatch);

    CHECK_EQ(SequencedAssembler(16).submit(0, nullptr, 0).code,
             ErrorCode::FragmentSizeInvalid);
}

// Build a unique framed response and feed its DWs through the manager router.
void feedFrameViaRouter(SessionManager& manager,
                        const std::shared_ptr<DoeSession>& session,
                        ProtocolId protocol,
                        const std::vector<std::uint8_t>& payload) {
    auto frame = encodeFrame(protocol, payload);
    CHECK(frame.ok());
    for (std::uint32_t dw : bytesToDwords(frame.value())) {
        Status routed = manager.routeReadDword(dw);
        CHECK(routed.ok());
    }
    CHECK(session->decoder().finished());
}

void testSessionIsolationAndArbitration() {
    AuditLog audit;
    SecurityPolicy policy;
    SessionManager manager(policy, &audit);

    auto session_a = manager.openSession("party-A");
    auto session_b = manager.openSession("party-B");
    CHECK(session_a.ok());
    CHECK(session_b.ok());
    auto a = session_a.value();
    auto b = session_b.value();
    CHECK_EQ(a->id(), 1U);
    CHECK_EQ(b->id(), 2U);

    auto lease_a = manager.lease(a, SessionManager::kTryOnce);
    CHECK(lease_a.ok());
    CHECK(manager.mailboxHeld());
    CHECK_EQ(manager.holderSessionId(), a->id());
    CHECK_EQ(manager.holderParty(), std::string("party-A"));

    // Second party cannot steal the mailbox; immediate contention.
    auto lease_b_busy = manager.lease(b, SessionManager::kTryOnce);
    CHECK(!lease_b_busy.ok());
    CHECK_EQ(lease_b_busy.code(), ErrorCode::SessionBusy);
    CHECK_EQ(audit.count(AuditCategory::LeaseContention), 1U);
    CHECK_EQ(manager.holderSessionId(), a->id());

    const auto payload_a = markerPayload(0xA1A1, 10, 20);
    feedFrameViaRouter(manager, a, ProtocolId{spec::kPciSigVendorId,
                                               spec::kTypeSpdm},
                        payload_a);
    CHECK_EQ(a->state(), SessionState::Complete);

    // Party B's private reassembler must remain untouched by A's fragments.
    CHECK_EQ(b->decoder().dwordsSeen(), 0U);
    CHECK_EQ(b->state(), SessionState::Open);

    lease_a.value().release();
    CHECK(!manager.mailboxHeld());

    auto lease_b = manager.lease(b, SessionManager::kTryOnce);
    CHECK(lease_b.ok());
    const auto payload_b = markerPayload(0xB2B2, 30, 40);
    feedFrameViaRouter(manager, b, ProtocolId{spec::kPciSigVendorId,
                                               spec::kTypeCma},
                        payload_b);
    CHECK_EQ(b->state(), SessionState::Complete);

    // Both sessions retain their own object; no cross-session pollution.
    CHECK_EQ(a->decoder().object().payload, payload_a);
    CHECK_EQ(b->decoder().object().payload, payload_b);
    CHECK_NE(a->decoder().object().payload, b->decoder().object().payload);

    lease_b.value().release();
    manager.closeSession(a->id());
    manager.closeSession(b->id());
    CHECK_EQ(manager.sessionCount(), 0U);

    // Routing with no holder is rejected and audited.
    CHECK_EQ(manager.routeReadDword(0x12345678U).code,
             ErrorCode::SessionNotFound);
}

void testBlockingLeaseWaitsForRelease() {
    SecurityPolicy policy;
    SessionManager manager(policy);
    auto a = manager.openSession("holder").value();
    auto b = manager.openSession("waiter").value();
    auto lease_a = manager.lease(a, SessionManager::kTryOnce);
    CHECK(lease_a.ok());

    std::atomic<bool> waiter_acquired{false};
    std::atomic<int> waiter_result{-1};
    std::thread waiter([&] {
        auto lease_b = manager.lease(b, 5000U);
        waiter_result.store(static_cast<int>(lease_b.code()));
        if (lease_b.ok()) {
            waiter_acquired.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!waiter_acquired.load());
    lease_a.value().release();
    waiter.join();
    CHECK_EQ(waiter_result.load(), static_cast<int>(ErrorCode::Ok));
    CHECK(waiter_acquired.load());
    CHECK(!manager.mailboxHeld());
}

void testDiscoveryCodecWalk() {
    const std::vector<ProtocolId> protocols = {
        {spec::kPciSigVendorId, spec::kTypeDiscovery},
        {spec::kPciSigVendorId, spec::kTypeSpdm},
        {0x51A7U, 0x10U}};
    auto r0 = makeDiscoveryResponse(protocols, 0);
    auto e0 = parseDiscoveryResponse(r0);
    CHECK(e0.ok());
    CHECK_EQ(e0.value().protocol, protocols[0]);
    CHECK_EQ(static_cast<unsigned>(e0.value().next_index), 1U);

    auto e1 = parseDiscoveryResponse(makeDiscoveryResponse(protocols, 1));
    CHECK(e1.ok());
    CHECK_EQ(e1.value().protocol, protocols[1]);
    CHECK_EQ(static_cast<unsigned>(e1.value().next_index), 2U);

    auto e2 = parseDiscoveryResponse(makeDiscoveryResponse(protocols, 2));
    CHECK(e2.ok());
    CHECK_EQ(e2.value().protocol, protocols[2]);
    CHECK_EQ(static_cast<unsigned>(e2.value().next_index),
             static_cast<unsigned>(spec::kDiscEndIndex));

    auto e3 = parseDiscoveryResponse(makeDiscoveryResponse(protocols, 9));
    CHECK(e3.ok());
    CHECK_EQ(static_cast<unsigned>(e3.value().next_index),
             static_cast<unsigned>(spec::kDiscEndIndex));
}

// ---------------------------------------------------------------------------
// Agent end-to-end against the simulated device
// ---------------------------------------------------------------------------

std::shared_ptr<SimulatedDoeDevice> buildSecureDevice() {
    auto device = std::make_shared<SimulatedDoeDevice>();
    const std::vector<ProtocolId> protocols = {
        {spec::kPciSigVendorId, spec::kTypeDiscovery},
        {spec::kPciSigVendorId, spec::kTypeSpdm},
        {spec::kPciSigVendorId, spec::kTypeCma},
        {0x51A7U, 0x10U}};
    auto responder = std::make_shared<LambdaResponder>(
        [protocols](const DoeDataObject& request)
        -> Result<DoeDataObject> {
            if (request.protocol() ==
                ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery}) {
                std::uint8_t index =
                    request.payload.empty() ? 0U : request.payload[0];
                return makeDiscoveryResponse(protocols, index);
            }
            if (request.protocol() == ProtocolId{0x51A7U, 0x10U}) {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = { 'S', 'E', 'C', 'U', 'R', 'E', '!', '!' };
                response.header.length_dwords =
                    spec::kHeaderDwords +
                    static_cast<std::uint32_t>(response.payload.size() / 4U);
                return response;
            }
            if (request.protocol() ==
                ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm}) {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = request.payload; // echo negotiation blob
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }
            return Result<DoeDataObject>(ErrorCode::ProtocolNotAllowed,
                                           "simulated device rejects protocol");
        });
    device->setResponder(responder);
    return device;
}

AgentConfig makeAgentConfig() {
    AgentConfig config;
    config.policy.whitelist = ProtocolWhitelist::secureDefaults();
    config.policy.whitelist.allow(0x51A7U, 0x10U);
    config.poll.max_status_polls = 2000;
    config.poll.yield_every = 0;
    config.poll.lease_timeout_ms = 10000;
    return config;
}

void testAgentHappyPathAndDiscovery() {
    auto device = buildSecureDevice();
    DoeSecurityAgent agent(*device, makeAgentConfig());

    auto discovered = agent.discover("mgmt-agent-0");
    CHECK(discovered.ok());
    const std::vector<ProtocolId> expected = {
        {spec::kPciSigVendorId, spec::kTypeDiscovery},
        {spec::kPciSigVendorId, spec::kTypeSpdm},
        {spec::kPciSigVendorId, spec::kTypeCma},
        {0x51A7U, 0x10U}};
    CHECK_EQ(discovered.value().size(), expected.size());
    for (std::size_t i = 0; i < expected.size() && i < discovered.value().size();
         ++i) {
        CHECK_EQ(discovered.value()[i], expected[i]);
    }

    std::vector<std::uint8_t> auth_request = {
        'A', 'U', 'T', 'H', 0x01, 0x02, 0x03, 0x04,
        0x10, 0x20, 0x30, 0x40};
    auto auth_response =
        agent.exchange("mgmt-agent-0", ProtocolId{0x51A7U, 0x10U},
                       auth_request);
    CHECK(auth_response.ok());
    const ProtocolId expected_auth_proto{0x51A7U, 0x10U};
    CHECK(auth_response.value().protocol() == expected_auth_proto);
    const std::vector<std::uint8_t> expected_auth = {
        'S', 'E', 'C', 'U', 'R', 'E', '!', '!'};
    CHECK_EQ(auth_response.value().payload, expected_auth);

    const auto spdm_blob = markerPayload(0x50444d53U, 7, 8); // "SPDM" tag
    auto spdm_response =
        agent.exchange("mgmt-agent-1",
                       ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm},
                       spdm_blob);
    CHECK(spdm_response.ok());
    CHECK_EQ(spdm_response.value().payload, spdm_blob);

    CHECK_EQ(agent.auditLog().count(AuditCategory::ObjectAccepted), 6U);
    CHECK_EQ(agent.auditLog().count(AuditCategory::PolicyDenied), 0U);
    CHECK_EQ(device->transactionCount(), 6U);
}

void testAgentBlocksUnauthorizedRequest() {
    auto device = buildSecureDevice();
    DoeSecurityAgent agent(*device, makeAgentConfig());

    auto result = agent.exchange("rogue-party", ProtocolId{0xBADF, 0x09},
                                 std::vector<std::uint8_t>{1, 2, 3, 4});
    CHECK(!result.ok());
    CHECK_EQ(result.code(), ErrorCode::VendorNotAllowed);
    CHECK_EQ(device->transactionCount(), 0U); // never reached the mailbox
    CHECK(agent.auditLog().count(AuditCategory::PolicyDenied) >= 1U);

    // Unknown PCI-SIG type on a known vendor is a protocol denial.
    auto result2 = agent.exchange("rogue-party",
                                  ProtocolId{spec::kPciSigVendorId, 0x7FU},
                                  std::vector<std::uint8_t>{1, 2, 3, 4});
    CHECK(!result2.ok());
    CHECK_EQ(result2.code(), ErrorCode::ProtocolNotAllowed);
    CHECK_EQ(device->transactionCount(), 0U);
}

void testAgentBlocksUnauthorizedResponse() {
    auto device = std::make_shared<SimulatedDoeDevice>();
    device->setResponder(std::make_shared<LambdaResponder>(
        [](const DoeDataObject& request) -> Result<DoeDataObject> {
            DoeDataObject response;
            response.header.protocol = request.protocol();
            response.payload = request.payload;
            response.header.length_dwords = request.header.length_dwords;
            return response;
        }));
    device->setFault(SimulatedDoeDevice::Fault::UnauthorizedProtocol);
    DoeSecurityAgent agent(*device, makeAgentConfig());

    auto result = agent.exchange("mgmt-agent",
                                 ProtocolId{spec::kPciSigVendorId,
                                            spec::kTypeSpdm},
                                 markerPayload(1, 2, 3));
    CHECK(!result.ok());
    CHECK_EQ(result.code(), ErrorCode::VendorNotAllowed);
    CHECK(agent.auditLog().count(AuditCategory::PolicyDenied) >= 1U);
}

void testAgentRejectsMalformedResponses() {
    // Bad length header (length = 1 DW).
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setResponder(std::make_shared<LambdaResponder>(
            [](const DoeDataObject& request) -> Result<DoeDataObject> {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = markerPayload(1, 2, 3);
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }));
        device->setFault(SimulatedDoeDevice::Fault::BadLengthHeader);
        AgentConfig config = makeAgentConfig();
        config.poll.max_status_polls = 100;
        DoeSecurityAgent agent(*device, config);
        auto result = agent.exchange("p",
                                     ProtocolId{spec::kPciSigVendorId,
                                                spec::kTypeSpdm},
                                     markerPayload(1, 2, 3));
        CHECK(!result.ok());
        CHECK_EQ(result.code(), ErrorCode::LengthTooSmall);
        CHECK(agent.auditLog().count(AuditCategory::FrameRejected) >= 1U);
    }

    // Truncated response: header promises more DWs than the mailbox delivers.
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setResponder(std::make_shared<LambdaResponder>(
            [](const DoeDataObject& request) -> Result<DoeDataObject> {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = markerPayload(2, 3, 4); // 12 bytes
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }));
        device->setFault(SimulatedDoeDevice::Fault::TruncateResponse);
        DoeSecurityAgent agent(*device, makeAgentConfig());
        auto result = agent.exchange("p",
                                     ProtocolId{spec::kPciSigVendorId,
                                                spec::kTypeSpdm},
                                     markerPayload(1, 2, 3));
        CHECK(!result.ok());
        CHECK(result.code() == ErrorCode::TruncatedObject ||
              result.code() == ErrorCode::TruncatedHeader);
        CHECK(agent.auditLog().count(AuditCategory::FrameRejected) >= 1U);
    }

    // Device stuck busy -> polling timeout, then abort clears the mailbox.
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setFault(SimulatedDoeDevice::Fault::StuckBusy);
        AgentConfig config = makeAgentConfig();
        config.poll.max_status_polls = 64;
        DoeSecurityAgent agent(*device, config);
        auto result = agent.exchange("p",
                                     ProtocolId{spec::kPciSigVendorId,
                                                spec::kTypeSpdm},
                                     markerPayload(1, 2, 3));
        CHECK(!result.ok());
        CHECK_EQ(result.code(), ErrorCode::DataNotReady);
        CHECK_EQ(device->status() & spec::kStatusBusy, 0U); // abort ran
    }

    // Device asserts error.
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setFault(SimulatedDoeDevice::Fault::ReportError);
        DoeSecurityAgent agent(*device, makeAgentConfig());
        auto result = agent.exchange("p",
                                     ProtocolId{spec::kPciSigVendorId,
                                                spec::kTypeSpdm},
                                     markerPayload(1, 2, 3));
        CHECK(!result.ok());
        CHECK_EQ(result.code(), ErrorCode::MailboxError);
        CHECK(agent.auditLog().count(AuditCategory::DeviceError) >= 1U);
    }
}

void testConcurrentAgentPartiesIsolated() {
    auto device = std::make_shared<SimulatedDoeDevice>();
    device->setResponder(std::make_shared<LambdaResponder>(
        [](const DoeDataObject& request) -> Result<DoeDataObject> {
            DoeDataObject response;
            response.header.protocol = request.protocol();
            response.payload = request.payload; // echo proves ownership
            response.header.length_dwords = request.header.length_dwords;
            return response;
        }));
    DoeSecurityAgent agent(*device, makeAgentConfig());

    constexpr int kThreads = 8;
    constexpr int kIterations = 25;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const std::string party = "concurrent-party-" + std::to_string(t);
            for (int k = 0; k < kIterations; ++k) {
                const auto payload = markerPayload(
                    0x444F4554U, static_cast<std::uint32_t>(t),
                    static_cast<std::uint32_t>(k));
                auto result = agent.exchange(
                    party,
                    ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm},
                    payload);
                if (!result.ok() || result.value().payload != payload) {
                    ++failures;
                    std::printf("concurrent mismatch party=%d iter=%d code=%s\n",
                                t, k,
                                result.ok() ? "payload"
                                            : toString(result.code()));
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK_EQ(failures.load(), 0);
    CHECK_EQ(agent.auditLog().count(AuditCategory::ObjectAccepted),
             static_cast<std::size_t>(kThreads * kIterations));
}

void testArbiterRouteStress() {
    AuditLog audit;
    SecurityPolicy policy;
    SessionManager manager(policy, &audit);

    constexpr int kThreads = 4;
    constexpr int kRounds = 40;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            for (int r = 0; r < kRounds; ++r) {
                auto session_result =
                    manager.openSession("route-worker-" + std::to_string(t));
                if (!session_result.ok()) {
                    ++failures;
                    continue;
                }
                auto session = session_result.value();
                auto lease_result =
                    manager.lease(session, SessionManager::kWaitForever);
                if (!lease_result.ok()) {
                    ++failures;
                    continue;
                }
                auto lease = lease_result.take();
                const auto payload = markerPayload(
                    0x524F5554U, static_cast<std::uint32_t>(t),
                    static_cast<std::uint32_t>(r));
                auto frame = encodeFrame(
                    ProtocolId{spec::kPciSigVendorId, spec::kTypeCma},
                    payload);
                if (!frame.ok()) {
                    ++failures;
                    continue;
                }
                for (std::uint32_t dw : bytesToDwords(frame.value())) {
                    if (!manager.routeReadDword(dw).ok()) {
                        ++failures;
                        break;
                    }
                }
                if (!session->decoder().finished() ||
                    session->decoder().object().payload != payload) {
                    ++failures;
                }
                lease.release();
                manager.closeSession(session->id());
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK_EQ(failures.load(), 0);
    CHECK_EQ(audit.count(AuditCategory::ObjectAccepted),
             static_cast<std::size_t>(kThreads * kRounds));
}

using TestFn = void (*)();

struct NamedTest {
    const char* name;
    TestFn fn;
};

} // namespace

int main() {
    const NamedTest tests[] = {
        {"wire_layout", testWireLayout},
        {"length_boundaries", testLengthBoundaries},
        {"stream_decoder", testStreamDecoder},
        {"whitelist_policy", testWhitelistAndPolicy},
        {"sequenced_assembler", testSequencedAssembler},
        {"session_isolation_arbitration", testSessionIsolationAndArbitration},
        {"blocking_lease_wait", testBlockingLeaseWaitsForRelease},
        {"discovery_codec_walk", testDiscoveryCodecWalk},
        {"agent_happy_path_discovery", testAgentHappyPathAndDiscovery},
        {"agent_blocks_unauthorized_request",
         testAgentBlocksUnauthorizedRequest},
        {"agent_blocks_unauthorized_response",
         testAgentBlocksUnauthorizedResponse},
        {"agent_rejects_malformed_responses",
         testAgentRejectsMalformedResponses},
        {"concurrent_agent_parties_isolated",
         testConcurrentAgentPartiesIsolated},
        {"arbiter_route_stress", testArbiterRouteStress},
    };

    int run = 0;
    for (const NamedTest& test : tests) {
        const long before = g_failures.load();
        std::printf("[ RUN  ] %s\n", test.name);
        test.fn();
        ++run;
        if (g_failures.load() == before) {
            std::printf("[  OK  ] %s\n", test.name);
        } else {
            std::printf("[ FAIL ] %s (%ld failure(s) so far)\n", test.name,
                        g_failures.load() - before);
        }
    }

    std::printf("\n==== DOE test summary: %d suites, %ld checks, %ld failures ====\n",
                run, g_checks.load(), g_failures.load());
    return g_failures.load() == 0 ? 0 : 1;
}
