#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "knxsecure/aes128.hpp"
#include "knxsecure/ccm.hpp"
#include "knxsecure/endpoint.hpp"
#include "knxsecure/frame.hpp"
#include "knxsecure/key_store.hpp"

namespace {

struct TestFailure : std::exception {
    std::string message;
    explicit TestFailure(std::string text) : message(std::move(text)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

struct TestCase {
    std::string name;
    void (*function)();
};

std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

bool registerTest(const char* name, void (*function)()) {
    registry().push_back(TestCase{name, function});
    return true;
}

#define TEST(name)                                                            \
    void name();                                                              \
    const bool name##_registered = registerTest(#name, name);                 \
    void name()

#define CHECK(condition)                                                      \
    do {                                                                      \
        if (!(condition)) {                                                   \
            std::ostringstream stream;                                        \
            stream << __FILE__ << ":" << __LINE__                             \
                   << " CHECK failed: " #condition;                           \
            throw TestFailure(stream.str());                                  \
        }                                                                     \
    } while (false)

#define CHECK_EQ(actual, expected)                                            \
    do {                                                                      \
        if (!((actual) == (expected))) {                                      \
            std::ostringstream stream;                                        \
            stream << __FILE__ << ":" << __LINE__                             \
                   << " CHECK_EQ failed: " #actual " != " #expected;          \
            throw TestFailure(stream.str());                                  \
        }                                                                     \
    } while (false)

using knxsecure::DestinationType;
using knxsecure::Error;
using knxsecure::ExtendedFrame;
using knxsecure::Key;
using knxsecure::SecureEndpoint;
using knxsecure::SecurityControlField;
using knxsecure::SecurityService;

Key makeKey(std::uint8_t seed) {
    Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>((seed + 17U * i) & 0xFFU);
    }
    return key;
}

std::vector<std::uint8_t> payload(std::uint8_t value) {
    // A small plain APDU: APCI 0x0081 (GroupValueWrite) plus a 6-bit value.
    return {0x00, 0x81, value};
}

ExtendedFrame parseFrame(const std::vector<std::uint8_t>& bytes) {
    ExtendedFrame frame;
    CHECK_EQ(knxsecure::parseExtendedFrame(bytes.data(), bytes.size(), frame),
             Error::Ok);
    return frame;
}

std::vector<std::uint8_t> rebuild(const ExtendedFrame& frame) {
    return knxsecure::serializeExtendedFrame(frame);
}

void wireEndpoints(SecureEndpoint& a, SecureEndpoint& b, const Key& key,
                   std::uint8_t slot = 0) {
    CHECK_EQ(a.keys().addPeerKey(b.options().localAddress, slot, key), Error::Ok);
    CHECK_EQ(b.keys().addPeerKey(a.options().localAddress, slot, key), Error::Ok);
}

SecureEndpoint::DataRequest dataRequest(std::uint16_t destination,
                                        DestinationType type,
                                        std::uint8_t slot = 0) {
    SecureEndpoint::DataRequest request;
    request.destination = destination;
    request.destinationType = type;
    request.keySlot = slot;
    request.scf.service = SecurityService::Data;
    request.scf.confidentiality = true;
    request.plainApdu = payload(1);
    return request;
}

}  // namespace

TEST(aes128_fips197_vector) {
    const Key key = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                     0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const std::array<std::uint8_t, 16> plain = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    const std::array<std::uint8_t, 16> cipher = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};

    knxsecure::Aes128 aes(key);
    std::array<std::uint8_t, 16> out{};
    aes.encryptBlock(plain, out);
    CHECK(out == cipher);
    aes.decryptBlock(cipher, out);
    CHECK(out == plain);
}

TEST(extended_frame_round_trip_and_checksum) {
    ExtendedFrame frame;
    frame.control1 = 0x34;
    frame.source = 0x1101;
    frame.destination = 0x2101;
    frame.control2 = 0xE6;
    frame.apdu = {0x03, 0xF1, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
                  0xAA, 0xBB, 0xCC, 0xDD};

    const auto bytes = rebuild(frame);
    const auto parsed = parseFrame(bytes);
    CHECK_EQ(parsed.source, frame.source);
    CHECK_EQ(parsed.destination, frame.destination);
    CHECK(parsed.destinationType() == DestinationType::Group);
    CHECK_EQ(parsed.hopCount(), 6);
    CHECK(parsed.apdu == frame.apdu);

    auto broken = bytes;
    broken[broken.size() - 1] ^= 0x01;
    ExtendedFrame ignored;
    CHECK_EQ(knxsecure::parseExtendedFrame(broken.data(), broken.size(), ignored),
             Error::BadChecksum);
}

TEST(secure_apdu_requires_apci_03f1_and_full_mac) {
    SecureEndpoint endpoint({0x1102});
    Key peerKey = makeKey(0x22);
    endpoint.keys().addPeerKey(0x1101, 0, peerKey);

    SecureEndpoint sender({0x1101});
    sender.keys().addPeerKey(0x1102, 0, peerKey);
    auto encoded = sender.encodeData(
        dataRequest(0x1102, DestinationType::Individual));
    CHECK_EQ(encoded.error, Error::Ok);

    const auto frame = parseFrame(encoded.frame);
    auto wrongApci = frame;
    wrongApci.apdu[1] = 0xF0;
    SecureEndpoint::DecodeResult result = endpoint.receiveExtendedFrame(wrongApci, 0);
    CHECK_EQ(result.error, Error::NotSecureApci);

    std::vector<std::uint8_t> shortApdu(frame.apdu.begin(), frame.apdu.begin() + 12);
    knxsecure::SecureApdu parsed;
    CHECK_EQ(knxsecure::parseSecureApdu(shortApdu.data(), shortApdu.size(), parsed),
             Error::TruncatedFrame);
}

TEST(unicast_round_trip_and_replay_rejection) {
    const Key key = makeKey(0x33);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    wireEndpoints(a, b, key);

    auto first = a.encodeData(dataRequest(0x1102, DestinationType::Individual));
    CHECK_EQ(first.error, Error::Ok);
    CHECK_EQ(first.sequence, 1ULL);

    auto decodedFirst = b.receiveFrame(first.frame);
    CHECK_EQ(decodedFirst.error, Error::Ok);
    CHECK(decodedFirst.sequenceAdvanced);
    CHECK(decodedFirst.plaintext == payload(1));
    CHECK_EQ(b.lastAcceptedSequence(0x1101, 0).value(), 1ULL);

    auto second = a.encodeData(dataRequest(0x1102, DestinationType::Individual));
    CHECK_EQ(second.sequence, 2ULL);
    CHECK_EQ(b.receiveFrame(second.frame).error, Error::Ok);

    // Exact replay of the last accepted sequence.
    CHECK_EQ(b.receiveFrame(second.frame).error, Error::ReplayDetected);

    // Old but not last accepted: strict monotonic rollback.
    CHECK_EQ(b.receiveFrame(first.frame).error, Error::SequenceRollback);

    // Both directions work with independent receive state.
    SecureEndpoint::DataRequest reverse;
    reverse.destination = 0x1101;
    reverse.destinationType = DestinationType::Individual;
    reverse.scf.confidentiality = true;
    reverse.plainApdu = payload(7);
    auto response = b.encodeData(reverse);
    CHECK_EQ(response.error, Error::Ok);
    CHECK_EQ(a.receiveFrame(response.frame).error, Error::Ok);
}

TEST(group_round_trip_cross_group_and_hop_replay_rejection) {
    const Key key = makeKey(0x44);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    constexpr std::uint16_t group1 = 0x2101;
    constexpr std::uint16_t group2 = 0x2102;
    a.keys().addGroupKey(group1, 0, key);
    a.keys().addGroupKey(group2, 0, key);
    b.keys().addGroupKey(group1, 0, key);
    b.keys().addGroupKey(group2, 0, key);

    auto groupFrame = a.encodeData(dataRequest(group1, DestinationType::Group));
    CHECK_EQ(groupFrame.error, Error::Ok);
    CHECK_EQ(b.receiveFrame(groupFrame.frame).error, Error::Ok);
    CHECK_EQ(b.lastAcceptedSequence(0x1101, 0).value(), 1ULL);

    // Replaying the same MAC under another group is not a fresh sequence.
    auto moved = parseFrame(groupFrame.frame);
    moved.destination = group2;
    CHECK_EQ(b.receiveFrame(rebuild(moved)).error, Error::AuthenticationFailed);

    // The extended control byte (hop count) is part of B0.
    auto hopTampered = parseFrame(groupFrame.frame);
    hopTampered.control2 ^= 0x10;
    CHECK_EQ(b.receiveFrame(rebuild(hopTampered)).error,
             Error::AuthenticationFailed);

    // Exact replay is still caught.
    CHECK_EQ(b.receiveFrame(groupFrame.frame).error, Error::ReplayDetected);
}

TEST(scf_privilege_tamper_rejected) {
    const Key peerKey = makeKey(0x55);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    wireEndpoints(a, b, peerKey);

    auto encoded = a.encodeData(
        dataRequest(0x1102, DestinationType::Individual));
    const auto original = parseFrame(encoded.frame);

    // Flip confidentiality: valid SCF layout, invalid MAC.
    auto conf = original;
    conf.apdu[2] = static_cast<std::uint8_t>(
        conf.apdu[2] ^ SecurityControlField::kConfidentialityMask);
    CHECK_EQ(b.receiveFrame(rebuild(conf)).error, Error::AuthenticationFailed);

    // Flip tool access on a group frame: policy rejects privilege escalation.
    const Key groupKey = makeKey(0x66);
    a.keys().addGroupKey(0x2101, 0, groupKey);
    b.keys().addGroupKey(0x2101, 0, groupKey);
    auto group = a.encodeData(dataRequest(0x2101, DestinationType::Group));
    auto toolGroup = parseFrame(group.frame);
    toolGroup.apdu[2] = static_cast<std::uint8_t>(
        toolGroup.apdu[2] | SecurityControlField::kToolAccessMask);
    CHECK_EQ(b.receiveFrame(rebuild(toolGroup)).error,
             Error::ScfPolicyViolation);

    // Reserved SCF bits are never accepted.
    auto reserved = original;
    reserved.apdu[2] = static_cast<std::uint8_t>(reserved.apdu[2] | 0x20U);
    CHECK_EQ(b.receiveFrame(rebuild(reserved)).error, Error::InvalidScf);

    // Service substitution is covered by the MAC as well.
    auto service = parseFrame(group.frame);
    service.apdu[2] = static_cast<std::uint8_t>(
        (service.apdu[2] & ~SecurityControlField::kServiceMask) |
        static_cast<std::uint8_t>(SecurityService::SyncRequest));
    CHECK_EQ(b.receiveFrame(rebuild(service)).error, Error::AuthenticationFailed);
}

TEST(auth_only_round_trip) {
    const Key key = makeKey(0x5A);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    wireEndpoints(a, b, key);

    SecureEndpoint::DataRequest request;
    request.destination = 0x1102;
    request.destinationType = DestinationType::Individual;
    request.scf.confidentiality = false;  // Authentication only.
    request.plainApdu = payload(5);

    auto encoded = a.encodeData(request);
    CHECK_EQ(encoded.error, Error::Ok);

    // The ASDU is visible on the wire but still authenticated.
    const auto frame = parseFrame(encoded.frame);
    CHECK(frame.apdu.size() > 13);
    const auto expected = payload(5);
    CHECK(std::equal(expected.begin(), expected.end(),
                     frame.apdu.end() - 4 - static_cast<std::ptrdiff_t>(expected.size())));

    auto decoded = b.receiveFrame(encoded.frame);
    CHECK_EQ(decoded.error, Error::Ok);
    CHECK(decoded.plaintext == payload(5));
}

TEST(truncated_and_padded_payloads_are_not_accepted) {
    const Key key = makeKey(0x77);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    wireEndpoints(a, b, key);

    auto encoded = a.encodeData(
        dataRequest(0x1102, DestinationType::Individual));
    CHECK_EQ(encoded.error, Error::Ok);

    auto truncated = parseFrame(encoded.frame);
    truncated.apdu.pop_back();  // Remove one MAC octet but keep a checksum.
    CHECK_EQ(b.receiveFrame(rebuild(truncated)).error,
             Error::AuthenticationFailed);

    auto padded = parseFrame(encoded.frame);
    padded.apdu.insert(padded.apdu.end() - 4, 0x00);  // Extra body octet.
    CHECK_EQ(b.receiveFrame(rebuild(padded)).error,
             Error::AuthenticationFailed);

    // A payload shorter than the fixed secure header is truncated, not
    // silently zero-padded.
    knxsecure::SecureApdu apdu;
    std::vector<std::uint8_t> tiny(12, 0x00);
    tiny[1] = 0xF1;
    CHECK_EQ(knxsecure::parseSecureApdu(tiny.data(), tiny.size(), apdu),
             Error::TruncatedFrame);
}

TEST(tool_access_unicast_uses_device_tool_key) {
    SecureEndpoint ets({0x1101});
    SecureEndpoint device({0x1102});
    const Key toolKey = makeKey(0x88);
    ets.keys().addToolKey(device.options().localAddress, toolKey);
    device.keys().addToolKey(device.options().localAddress, toolKey);

    SecureEndpoint::DataRequest request;
    request.destination = device.options().localAddress;
    request.destinationType = DestinationType::Individual;
    request.scf.toolAccess = true;
    request.scf.confidentiality = true;
    request.plainApdu = payload(3);
    auto encoded = ets.encodeData(request);
    CHECK_EQ(encoded.error, Error::Ok);

    auto result = device.receiveFrame(encoded.frame);
    CHECK_EQ(result.error, Error::Ok);
    CHECK(result.plaintext == payload(3));
}

TEST(system_broadcast_flag_is_bound_to_group_zero) {
    const Key key = makeKey(0x89);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    a.keys().addGroupKey(0x0000, 0, key);
    b.keys().addGroupKey(0x0000, 0, key);

    SecureEndpoint::DataRequest request =
        dataRequest(0x0000, DestinationType::Group);
    request.scf.systemBroadcast = true;
    auto encoded = a.encodeData(request);
    CHECK_EQ(encoded.error, Error::Ok);

    auto decoded = b.receiveFrame(encoded.frame);
    CHECK_EQ(decoded.error, Error::Ok);

    // control1 and SCF must agree about system broadcast.
    auto controlTampered = parseFrame(encoded.frame);
    controlTampered.control1 =
        static_cast<std::uint8_t>(controlTampered.control1 | 0x10U);
    CHECK_EQ(b.receiveFrame(rebuild(controlTampered)).error,
             Error::ScfPolicyViolation);

    // A system-broadcast SCF is only valid for group address 0.
    auto moved = parseFrame(encoded.frame);
    moved.destination = 0x2101;
    CHECK_EQ(b.receiveFrame(rebuild(moved)).error, Error::ScfPolicyViolation);
}

TEST(key_slots_have_independent_monotonic_state) {
    const Key key0 = makeKey(0x90);
    const Key key1 = makeKey(0xA0);
    SecureEndpoint a({0x1101});
    SecureEndpoint b({0x1102});
    wireEndpoints(a, b, key0, 0);
    wireEndpoints(a, b, key1, 1);

    auto first = a.encodeData(
        dataRequest(0x1102, DestinationType::Individual, 1));
    CHECK_EQ(first.sequence, 1ULL);  // Slot 1 starts independently.
    CHECK_EQ(b.receiveFrame(first.frame, 1).error, Error::Ok);

    auto second = a.encodeData(
        dataRequest(0x1102, DestinationType::Individual, 0));
    CHECK_EQ(second.sequence, 1ULL);
    CHECK_EQ(b.receiveFrame(second.frame, 0).error, Error::Ok);

    CHECK_EQ(b.lastAcceptedSequence(0x1101, 0).value(), 1ULL);
    CHECK_EQ(b.lastAcceptedSequence(0x1101, 1).value(), 1ULL);
}

TEST(challenge_sync_recovers_after_sender_reboot) {
    const Key key = makeKey(0xAB);
    const std::uint16_t aAddr = 0x1101;
    const std::uint16_t bAddr = 0x1102;

    SecureEndpoint aOld({aAddr});
    SecureEndpoint b({bAddr});
    wireEndpoints(aOld, b, key);

    for (int i = 1; i <= 5; ++i) {
        auto frame = aOld.encodeData(
            dataRequest(bAddr, DestinationType::Individual));
        CHECK_EQ(frame.error, Error::Ok);
        CHECK_EQ(frame.sequence, static_cast<std::uint64_t>(i));
        CHECK_EQ(b.receiveFrame(frame.frame).error, Error::Ok);
    }
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 5ULL);

    // Reboot: same individual address and key, but sequence starts at 1.
    SecureEndpoint aNew({aAddr});
    wireEndpoints(aNew, b, key);
    auto afterReboot = aNew.encodeData(
        dataRequest(bAddr, DestinationType::Individual));
    CHECK_EQ(afterReboot.sequence, 1ULL);
    CHECK_EQ(b.receiveFrame(afterReboot.frame).error, Error::SequenceRollback);

    // B issues a random-challenge Sync_Req to A.  A answers with its next
    // sequence (2) XOR the challenge and echoes the challenge.
    auto syncRequest = b.requestSync(aAddr, DestinationType::Individual, 0);
    CHECK_EQ(syncRequest.error, Error::Ok);
    auto syncAnswer = aNew.receiveFrame(syncRequest.frame);
    CHECK_EQ(syncAnswer.error, Error::Ok);
    CHECK(syncAnswer.reply.has_value());
    CHECK_EQ(syncAnswer.service, SecurityService::SyncRequest);

    auto syncResult = b.receiveFrame(*syncAnswer.reply);
    CHECK_EQ(syncResult.error, Error::Ok);
    CHECK(syncResult.resynchronized);
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 2ULL);  // 3 - 1

    // A's response consumed sequence 2; the next data frame is sequence 3.
    auto resumed = aNew.encodeData(
        dataRequest(bAddr, DestinationType::Individual));
    CHECK_EQ(resumed.sequence, 3ULL);
    CHECK_EQ(b.receiveFrame(resumed.frame).error, Error::Ok);
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 3ULL);

    auto next = aNew.encodeData(
        dataRequest(bAddr, DestinationType::Individual));
    CHECK_EQ(next.sequence, 4ULL);
    CHECK_EQ(b.receiveFrame(next.frame).error, Error::Ok);
    CHECK_EQ(b.receiveFrame(next.frame).error, Error::ReplayDetected);
}

TEST(sync_response_requires_current_challenge_echo) {
    const Key key = makeKey(0xBC);
    const std::uint16_t aAddr = 0x1101;
    const std::uint16_t bAddr = 0x1102;
    SecureEndpoint a({aAddr});
    SecureEndpoint b({bAddr});
    wireEndpoints(a, b, key);

    auto request1 = b.requestSync(aAddr, DestinationType::Individual, 0);
    CHECK_EQ(request1.error, Error::Ok);
    auto answer1 = a.receiveFrame(request1.frame);
    CHECK_EQ(answer1.error, Error::Ok);
    CHECK(answer1.reply.has_value());

    auto request2 = b.requestSync(aAddr, DestinationType::Individual, 0);
    CHECK_EQ(request2.error, Error::Ok);
    auto answer2 = a.receiveFrame(request2.frame);
    CHECK_EQ(answer2.error, Error::Ok);
    CHECK(answer2.reply.has_value());

    // answer1 echoes the superseded challenge and must never lower B's state.
    auto stale = b.receiveFrame(*answer1.reply);
    CHECK_EQ(stale.error, Error::SyncChallengeMismatch);
    CHECK(!stale.resynchronized);
    CHECK(!b.lastAcceptedSequence(aAddr, 0).has_value());

    auto current = b.receiveFrame(*answer2.reply);
    CHECK_EQ(current.error, Error::Ok);
    CHECK(current.resynchronized);
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 2ULL);
}

TEST(fake_multicast_sync_rules_cannot_lower_receive_state) {
    const Key groupKey = makeKey(0xCD);
    const std::uint16_t aAddr = 0x1101;
    const std::uint16_t bAddr = 0x1102;
    constexpr std::uint16_t group = 0x2101;

    SecureEndpoint aOld({aAddr});
    SecureEndpoint b({bAddr});
    aOld.keys().addGroupKey(group, 0, groupKey);
    b.keys().addGroupKey(group, 0, groupKey);

    for (int i = 1; i <= 5; ++i) {
        auto frame = aOld.encodeData(dataRequest(group, DestinationType::Group));
        CHECK_EQ(frame.error, Error::Ok);
        CHECK_EQ(b.receiveFrame(frame.frame).error, Error::Ok);
    }
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 5ULL);

    // A forged multicast sync response is rejected before state is touched.
    SecureEndpoint attacker({0x1103});
    attacker.keys().addGroupKey(group, 0, makeKey(0xEE));
    attacker.keys().addPeerKey(aAddr, 0, makeKey(0xEE));
    auto forged = attacker.requestSync(group, DestinationType::Group, 0);
    CHECK_EQ(forged.error, Error::Ok);
    CHECK_EQ(b.receiveFrame(forged.frame).error, Error::AuthenticationFailed);
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 5ULL);

    // A replayed (authentic-looking) sync request does not move the receive
    // high-water mark either.
    auto syncRequest = b.requestSync(group, DestinationType::Group, 0);
    CHECK_EQ(syncRequest.error, Error::Ok);
    auto answer = aOld.receiveFrame(syncRequest.frame);
    CHECK_EQ(answer.error, Error::Ok);
    CHECK(answer.reply.has_value());
    CHECK_EQ(b.receiveFrame(*answer.reply).error, Error::Ok);
    CHECK(b.lastAcceptedSequence(aAddr, 0).has_value());
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 6ULL);

    // Replay of the same sync request challenge is detected and produces no
    // second response.
    auto replayedRequest = aOld.receiveFrame(syncRequest.frame);
    CHECK_EQ(replayedRequest.error, Error::SyncRequestReplay);
    CHECK(!replayedRequest.reply.has_value());
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 6ULL);

    // The attacker still cannot install a lower sequence with a fake response.
    auto forgedResponse = attacker.requestSync(group, DestinationType::Group, 0);
    CHECK_EQ(forgedResponse.error, Error::Ok);
    CHECK(b.receiveFrame(forgedResponse.frame).error != Error::Ok);
}

TEST(multicast_challenge_sync_per_source) {
    const Key groupKey = makeKey(0xDE);
    const std::uint16_t aAddr = 0x1101;
    const std::uint16_t bAddr = 0x1102;
    constexpr std::uint16_t group = 0x2101;

    SecureEndpoint a({aAddr});
    SecureEndpoint b({bAddr});
    b.keys().addGroupKey(group, 0, groupKey);
    a.keys().addGroupKey(group, 0, groupKey);
    b.keys().addPeerKey(aAddr, 0, groupKey);

    auto syncRequest = b.requestSync(group, DestinationType::Group, 0);
    CHECK_EQ(syncRequest.error, Error::Ok);
    auto response = a.receiveFrame(syncRequest.frame);
    CHECK_EQ(response.error, Error::Ok);
    CHECK(response.reply.has_value());

    auto resync = b.receiveFrame(*response.reply);
    CHECK_EQ(resync.error, Error::Ok);
    CHECK(resync.resynchronized);
    CHECK_EQ(b.lastAcceptedSequence(aAddr, 0).value(), 1ULL);

    auto data = a.encodeData(dataRequest(group, DestinationType::Group));
    CHECK_EQ(data.sequence, 2ULL);
    CHECK_EQ(b.receiveFrame(data.frame).error, Error::Ok);
}

TEST(auto_sync_on_rollback_returns_request) {
    const Key key = makeKey(0xEF);
    const std::uint16_t aAddr = 0x1101;
    const std::uint16_t bAddr = 0x1102;

    SecureEndpoint::Options options;
    options.localAddress = bAddr;
    options.autoSyncOnRollback = true;
    SecureEndpoint b(options);
    SecureEndpoint aOld({aAddr});
    wireEndpoints(aOld, b, key);

    for (int i = 1; i <= 3; ++i) {
        auto frame = aOld.encodeData(
            dataRequest(bAddr, DestinationType::Individual));
        CHECK_EQ(b.receiveFrame(frame.frame).error, Error::Ok);
    }

    SecureEndpoint aNew({aAddr});
    wireEndpoints(aNew, b, key);
    auto rollback = aNew.encodeData(
        dataRequest(bAddr, DestinationType::Individual));
    auto result = b.receiveFrame(rollback.frame);
    CHECK_EQ(result.error, Error::SequenceRollback);
    CHECK(result.reply.has_value());

    auto answer = aNew.receiveFrame(*result.reply);
    CHECK_EQ(answer.error, Error::Ok);
    CHECK(answer.reply.has_value());
}

int main() {
    int failed = 0;
    for (const auto& test : registry()) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << "\n";
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "[FAIL] " << test.name << ": " << error.what() << "\n";
        }
    }
    std::cout << (registry().size() - static_cast<std::size_t>(failed)) << "/"
              << registry().size() << " tests passed\n";
    return failed == 0 ? 0 : 1;
}
