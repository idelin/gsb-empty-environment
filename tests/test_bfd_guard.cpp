#include "bfd_guard/bfd_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using bfd_guard::AuthCredentials;
using bfd_guard::AuthType;
using bfd_guard::BfdSessionGuard;
using bfd_guard::DigestCalculator;
using bfd_guard::GuardConfig;
using bfd_guard::kBasicHeaderSize;
using bfd_guard::PacketFields;
using bfd_guard::ParseResult;
using bfd_guard::RejectReason;
using bfd_guard::SequenceWindow;
using bfd_guard::SessionState;
using bfd_guard::buildSha1Packet;
using bfd_guard::parsePacket;
using bfd_guard::readBigEndian32;
using bfd_guard::toHex;
using bfd_guard::writeBigEndian32;

int g_checks = 0;
int g_failures = 0;

#define BFD_CHECK(condition)                                                                     \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed: " #condition << " at " << __FILE__ << ":" << __LINE__     \
                      << '\n';                                                                    \
        }                                                                                        \
    } while (false)

#define BFD_CHECK_EQ(actual, expected)                                                           \
    do {                                                                                         \
        auto bfd_actual = (actual);                                                              \
        auto bfd_expected = (expected);                                                          \
        ++g_checks;                                                                              \
        if (!(bfd_actual == bfd_expected)) {                                                    \
            ++g_failures;                                                                        \
            std::cerr << "CHECK_EQ failed: " #actual " != " #expected << " at " << __FILE__       \
                      << ":" << __LINE__ << '\n';                                                \
        }                                                                                        \
    } while (false)

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kLocalDiscriminator = 0x11111111u;
constexpr std::uint32_t kPeerDiscriminator = 0x22222222u;
constexpr std::uint8_t kKeyId = 7;
constexpr std::uint8_t kRotationKeyId = 9;

Bytes keyFromString(const std::string& value) {
    return Bytes(value.begin(), value.end());
}

const Bytes kKey1 = keyFromString("key-1");
const Bytes kKey2 = keyFromString("rotation-key-2");

std::array<std::uint8_t, 20> sha1Digest(const std::uint8_t* data, std::size_t length) {
    std::vector<std::uint8_t> message(data, data + length);
    const std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8ULL;

    message.push_back(0x80);
    while (message.size() % 64 != 56) message.push_back(0);
    for (int shift = 7; shift >= 0; --shift) {
        message.push_back(static_cast<std::uint8_t>((bit_length >> (shift * 8)) & 0xFFu));
    }

    std::array<std::uint32_t, 5> hash{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu,
                                      0x10325476u, 0xC3D2E1F0u};

    for (std::size_t block = 0; block < message.size(); block += 64) {
        std::array<std::uint32_t, 80> words{};
        for (int i = 0; i < 16; ++i) {
            words[i] = readBigEndian32(message.data() + block + static_cast<std::size_t>(i) * 4);
        }
        for (int i = 16; i < 80; ++i) {
            const std::uint32_t value = words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16];
            words[i] = (value << 1) | (value >> 31);
        }

        std::uint32_t a = hash[0];
        std::uint32_t b = hash[1];
        std::uint32_t c = hash[2];
        std::uint32_t d = hash[3];
        std::uint32_t e = hash[4];

        for (int i = 0; i < 80; ++i) {
            std::uint32_t function;
            std::uint32_t constant;
            if (i < 20) {
                function = (b & c) | (~b & d);
                constant = 0x5A827999u;
            } else if (i < 40) {
                function = b ^ c ^ d;
                constant = 0x6ED9EBA1u;
            } else if (i < 60) {
                function = (b & c) | (b & d) | (c & d);
                constant = 0x8F1BBCDCu;
            } else {
                function = b ^ c ^ d;
                constant = 0xCA62C1D6u;
            }
            const std::uint32_t rotated_a = (a << 5) | (a >> 27);
            const std::uint32_t temporary = rotated_a + function + e + constant + words[i];
            e = d;
            d = c;
            c = (b << 30) | (b >> 2);
            b = a;
            a = temporary;
        }

        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
    }

    std::array<std::uint8_t, 20> digest{};
    for (int i = 0; i < 5; ++i) {
        writeBigEndian32(digest.data() + static_cast<std::size_t>(i) * 4, hash[i]);
    }
    return digest;
}

DigestCalculator sha1Callback() {
    return [](const std::uint8_t* packet, std::size_t length) {
        return sha1Digest(packet, length);
    };
}

PacketFields defaultFields() {
    PacketFields fields;
    fields.diagnostic = 0;
    fields.state = SessionState::Up;
    fields.detect_mult = 3;
    fields.my_discriminator = kPeerDiscriminator;
    fields.your_discriminator = kLocalDiscriminator;
    fields.desired_min_tx_interval = 1'000'000;
    fields.required_min_rx_interval = 1'000'000;
    fields.required_min_echo_rx_interval = 0;
    return fields;
}

Bytes signedPacket(const PacketFields& fields, std::uint32_t sequence,
                  AuthType type = AuthType::MeticulousKeyedSha1,
                  std::uint8_t key_id = kKeyId, const Bytes& key = kKey1) {
    AuthCredentials credentials;
    credentials.type = type;
    credentials.key_id = key_id;
    credentials.sequence = sequence;
    credentials.key = key;
    return buildSha1Packet(fields, credentials, sha1Callback());
}

BfdSessionGuard makeGuard(DigestCalculator digest = sha1Callback(),
                          std::uint32_t local_discriminator = kLocalDiscriminator) {
    GuardConfig config;
    config.local_discriminator = local_discriminator;
    config.digest = std::move(digest);
    BfdSessionGuard guard(config);
    BFD_CHECK(guard.addKey(kKeyId, kKey1));
    BFD_CHECK(guard.addKey(kRotationKeyId, kKey2));
    return guard;
}

void testSha1ReferenceVector() {
    const Bytes abc = keyFromString("abc");
    const auto digest = sha1Digest(abc.data(), abc.size());
    BFD_CHECK_EQ(toHex(digest.data(), digest.size()),
                 std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
}

void testRfc5880WireVectorAndParse() {
    PacketFields fields = defaultFields();
    fields.diagnostic = 6;
    AuthCredentials credentials;
    credentials.type = AuthType::MeticulousKeyedSha1;
    credentials.key_id = kKeyId;
    credentials.sequence = 1;
    credentials.key = kKey1;

    const Bytes packet = buildSha1Packet(fields, credentials, sha1Callback());
    BFD_CHECK_EQ(packet.size(), 52u);
    BFD_CHECK_EQ(toHex(packet),
                 std::string("16c403342222222211111111000f4240000f424000000000051c070000000001"
                             "848666af70a4aa37c08846ffb8044331c610e152"));

    const ParseResult parsed = parsePacket(packet);
    BFD_CHECK(parsed.ok);
    BFD_CHECK_EQ(parsed.error, bfd_guard::ParseError::None);
    BFD_CHECK_EQ(parsed.packet.version, 1);
    BFD_CHECK_EQ(parsed.packet.diagnostic, 6);
    BFD_CHECK_EQ(parsed.packet.flags.raw, 0xC4);
    BFD_CHECK(parsed.packet.flags.authentication_present);
    BFD_CHECK_EQ(parsed.packet.flags.state, SessionState::Up);
    BFD_CHECK_EQ(parsed.packet.detect_mult, 3);
    BFD_CHECK_EQ(parsed.packet.length, 52);
    BFD_CHECK_EQ(parsed.packet.my_discriminator, kPeerDiscriminator);
    BFD_CHECK_EQ(parsed.packet.your_discriminator, kLocalDiscriminator);
    BFD_CHECK_EQ(parsed.packet.desired_min_tx_interval, 1'000'000u);
    BFD_CHECK_EQ(parsed.packet.required_min_rx_interval, 1'000'000u);
    BFD_CHECK_EQ(parsed.packet.authentication.type,
                 AuthType::MeticulousKeyedSha1);
    BFD_CHECK_EQ(parsed.packet.authentication.section_length, 28);
    BFD_CHECK_EQ(parsed.packet.authentication.key_id, kKeyId);
    BFD_CHECK_EQ(parsed.packet.authentication.sequence, 1u);

    const auto expected_digest = sha1Digest(packet.data() + bfd_guard::kSha1DigestOffset,
                                            kKey1.size());
    BFD_CHECK(expected_digest != parsed.packet.authentication.digest);
}

void testKeyIsFilledIntoDigestSlot() {
    Bytes callback_input;
    const DigestCalculator recorder = [&callback_input](const std::uint8_t* data,
                                                        std::size_t length) {
        callback_input.assign(data, data + length);
        return sha1Digest(data, length);
    };

    const PacketFields fields = defaultFields();
    AuthCredentials credentials;
    credentials.key = kKey1;
    credentials.key_id = kKeyId;
    credentials.sequence = 11;

    const Bytes packet = buildSha1Packet(fields, credentials, recorder);
    BFD_CHECK_EQ(callback_input.size(), bfd_guard::kSha1PacketSize);
    BFD_CHECK(std::equal(kKey1.begin(), kKey1.end(),
                         callback_input.begin() + bfd_guard::kSha1DigestOffset));
    for (std::size_t i = kKey1.size(); i < bfd_guard::kSha1DigestSize; ++i) {
        BFD_CHECK_EQ(callback_input[bfd_guard::kSha1DigestOffset + i], 0);
    }

    GuardConfig config;
    config.local_discriminator = kLocalDiscriminator;
    config.digest = recorder;
    BfdSessionGuard guard(config);
    BFD_CHECK(guard.addKey(kKeyId, kKey1));
    const auto result = guard.handle(packet);
    BFD_CHECK(result.accepted);
}

void testCircularWindowBoundariesAndWrap() {
    SequenceWindow meticulous(true, 0xFFFFFFFEu, true);
    BFD_CHECK(!meticulous.contains(0xFFFFFFFEu, 3));
    BFD_CHECK(meticulous.contains(0xFFFFFFFFu, 3));
    BFD_CHECK(meticulous.contains(0x00000000u, 3));
    BFD_CHECK(meticulous.contains(0x00000007u, 3));
    BFD_CHECK(!meticulous.contains(0x00000008u, 3));
    BFD_CHECK(!meticulous.contains(0xFFFFFFFDu, 3));

    SequenceWindow non_meticulous(false, 0xFFFFFFFEu, true);
    BFD_CHECK(non_meticulous.contains(0xFFFFFFFEu, 3));
    BFD_CHECK(non_meticulous.contains(0x00000007u, 3));
    BFD_CHECK(!non_meticulous.contains(0x00000008u, 3));

    BFD_CHECK(SequenceWindow::contains(0x00000004u, 0x00000001u, 1, true));
    BFD_CHECK(!SequenceWindow::contains(0x00000005u, 0x00000001u, 1, true));
    BFD_CHECK(SequenceWindow::contains(0x00000001u, 0x00000001u, 1, false));
    BFD_CHECK(SequenceWindow::contains(0x00000004u, 0x00000001u, 1, false));
    BFD_CHECK(!SequenceWindow::contains(0x00000005u, 0x00000001u, 1, false));

    SequenceWindow observer(true, 0, false);
    BFD_CHECK(observer.observe(0xFFFFFFFEu, 3));
    BFD_CHECK_EQ(observer.base(), 0xFFFFFFFEu);
    BFD_CHECK(!observer.observe(0x00000008u, 3));
    BFD_CHECK_EQ(observer.base(), 0xFFFFFFFEu);
    BFD_CHECK(observer.observe(0x00000007u, 3));
    BFD_CHECK_EQ(observer.base(), 0x00000007u);
}

void testGuardModuloWrapWindow() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    const auto initial = guard.handle(signedPacket(fields, 0xFFFFFFFEu));
    BFD_CHECK(initial.accepted);
    BFD_CHECK_EQ(guard.snapshot().receive_auth_sequence, 0xFFFFFFFEu);

    const auto outside = guard.handle(signedPacket(fields, 0x00000008u));
    BFD_CHECK(!outside.accepted);
    BFD_CHECK_EQ(outside.reason, RejectReason::SequenceWindowOutside);
    BFD_CHECK_EQ(guard.snapshot().receive_auth_sequence, 0xFFFFFFFEu);

    const auto edge = guard.handle(signedPacket(fields, 0x00000007u));
    BFD_CHECK(edge.accepted);
    BFD_CHECK_EQ(guard.snapshot().receive_auth_sequence, 0x00000007u);
}

void testMeticulousReplayAndTearProtection() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    const Bytes first = signedPacket(fields, 1);
    const auto first_result = guard.handle(first);
    BFD_CHECK(first_result.accepted);

    const auto exact_replay = guard.handle(first);
    BFD_CHECK(!exact_replay.accepted);
    BFD_CHECK_EQ(exact_replay.reason, RejectReason::SequenceWindowOutside);

    BFD_CHECK(guard.handle(signedPacket(fields, 5)).accepted);
    const auto old_replay = guard.handle(first);
    BFD_CHECK(!old_replay.accepted);
    BFD_CHECK_EQ(old_replay.reason, RejectReason::SequenceWindowOutside);

    const auto jump = guard.handle(signedPacket(fields, 100));
    BFD_CHECK(!jump.accepted);
    BFD_CHECK_EQ(jump.reason, RejectReason::SequenceWindowOutside);
}

void testNonMeticulousEqualAndRollbackRules() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    const Bytes same_sequence = signedPacket(fields, 100, AuthType::KeyedSha1);
    BFD_CHECK(guard.handle(same_sequence).accepted);
    const auto duplicate = guard.handle(same_sequence);
    BFD_CHECK(duplicate.accepted);

    BFD_CHECK(guard.handle(signedPacket(fields, 101, AuthType::KeyedSha1)).accepted);

    const auto rollback = guard.handle(signedPacket(fields, 100, AuthType::KeyedSha1));
    BFD_CHECK(!rollback.accepted);
    BFD_CHECK_EQ(rollback.reason, RejectReason::SequenceWindowOutside);

    const auto jump = guard.handle(signedPacket(fields, 200, AuthType::KeyedSha1));
    BFD_CHECK(!jump.accepted);
    BFD_CHECK_EQ(jump.reason, RejectReason::SequenceWindowOutside);
}

void testMultiKeySmoothRotation() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    BFD_CHECK(guard.handle(signedPacket(fields, 1, AuthType::MeticulousKeyedSha1,
                                       kKeyId, kKey1))
                  .accepted);
    BFD_CHECK(guard.handle(signedPacket(fields, 2, AuthType::MeticulousKeyedSha1,
                                       kRotationKeyId, kKey2))
                  .accepted);
    BFD_CHECK_EQ(guard.snapshot().latest_key_id, kRotationKeyId);
    BFD_CHECK(guard.handle(signedPacket(fields, 3, AuthType::MeticulousKeyedSha1,
                                       kKeyId, kKey1))
                  .accepted);

    const auto unknown_key = guard.handle(
        signedPacket(fields, 4, AuthType::MeticulousKeyedSha1, 99, kKey1));
    BFD_CHECK(!unknown_key.accepted);
    BFD_CHECK_EQ(unknown_key.reason, RejectReason::UnknownKeyId);

    const auto wrong_key_material = guard.handle(
        signedPacket(fields, 5, AuthType::MeticulousKeyedSha1, kKeyId, kKey2));
    BFD_CHECK(!wrong_key_material.accepted);
    BFD_CHECK_EQ(wrong_key_material.reason, RejectReason::DigestMismatch);

    BFD_CHECK(guard.removeKey(kKeyId));
    const auto retired_key = guard.handle(
        signedPacket(fields, 6, AuthType::MeticulousKeyedSha1, kKeyId, kKey1));
    BFD_CHECK(!retired_key.accepted);
    BFD_CHECK_EQ(retired_key.reason, RejectReason::UnknownKeyId);

    const auto rotated = guard.handle(
        signedPacket(fields, 7, AuthType::MeticulousKeyedSha1, kRotationKeyId, kKey2));
    BFD_CHECK(rotated.accepted);
    BFD_CHECK_EQ(guard.snapshot().receive_auth_sequence, 7u);
    BFD_CHECK_EQ(guard.keyIds(), Bytes{kRotationKeyId});
}

void testDowngradeStrippingAndReplayTear() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    const auto up = guard.handle(signedPacket(fields, 1, AuthType::MeticulousKeyedSha1,
                                             kKeyId, kKey1));
    BFD_CHECK(up.accepted);
    BFD_CHECK_EQ(up.remote_state, SessionState::Up);

    PacketFields admin_fields = fields;
    admin_fields.state = SessionState::AdminDown;
    const Bytes admin_down = signedPacket(admin_fields, 2);
    const auto admin_result = guard.handle(admin_down);
    BFD_CHECK(admin_result.accepted);
    BFD_CHECK_EQ(admin_result.remote_state, SessionState::AdminDown);
    BFD_CHECK(admin_result.session_state_changed);

    PacketFields recovered_fields = fields;
    recovered_fields.state = SessionState::Up;
    BFD_CHECK(guard.handle(signedPacket(recovered_fields, 3)).accepted);

    const auto replayed_admin = guard.handle(admin_down);
    BFD_CHECK(!replayed_admin.accepted);
    BFD_CHECK_EQ(replayed_admin.reason, RejectReason::SequenceWindowOutside);

    Bytes stripped_admin(kBasicHeaderSize, 0);
    std::copy(admin_down.begin(), admin_down.begin() + kBasicHeaderSize,
              stripped_admin.begin());
    stripped_admin[1] = static_cast<std::uint8_t>(
        static_cast<std::uint8_t>(SessionState::AdminDown) << bfd_guard::kStateShift);
    stripped_admin[3] = static_cast<std::uint8_t>(kBasicHeaderSize);
    const auto stripped_result = guard.handle(stripped_admin);
    BFD_CHECK(!stripped_result.accepted);
    BFD_CHECK_EQ(stripped_result.reason, RejectReason::AuthBitCleared);

    Bytes clear_a_with_auth_tail = admin_down;
    clear_a_with_auth_tail[1] = static_cast<std::uint8_t>(
        clear_a_with_auth_tail[1] & static_cast<std::uint8_t>(~bfd_guard::kFlagAuthenticationPresent));
    const auto clear_a_result = guard.handle(clear_a_with_auth_tail);
    BFD_CHECK(!clear_a_result.accepted);
    BFD_CHECK_EQ(clear_a_result.reason, RejectReason::AuthBitCleared);

    PacketFields down_fields = defaultFields();
    down_fields.state = SessionState::Down;
    const Bytes authenticated_down = signedPacket(down_fields, 4);
    Bytes stripped_down(kBasicHeaderSize, 0);
    std::copy(authenticated_down.begin(), authenticated_down.begin() + kBasicHeaderSize,
              stripped_down.begin());
    stripped_down[1] = static_cast<std::uint8_t>(
        static_cast<std::uint8_t>(SessionState::Down) << bfd_guard::kStateShift);
    stripped_down[3] = static_cast<std::uint8_t>(kBasicHeaderSize);
    const auto stripped_down_result = guard.handle(stripped_down);
    BFD_CHECK(!stripped_down_result.accepted);
    BFD_CHECK_EQ(stripped_down_result.reason, RejectReason::AuthBitCleared);
}

void testUpZeroYourDiscriminatorHijack() {
    BfdSessionGuard established = makeGuard();
    PacketFields fields = defaultFields();
    BFD_CHECK(established.handle(signedPacket(fields, 1)).accepted);

    PacketFields zero_your = fields;
    zero_your.your_discriminator = 0;
    const auto hijack = established.handle(signedPacket(zero_your, 2));
    BFD_CHECK(!hijack.accepted);
    BFD_CHECK_EQ(hijack.reason, RejectReason::UpZeroYourDiscriminator);

    BfdSessionGuard fresh = makeGuard();
    const auto direct_up_zero = fresh.handle(signedPacket(zero_your, 1));
    BFD_CHECK(!direct_up_zero.accepted);
    BFD_CHECK_EQ(direct_up_zero.reason, RejectReason::UpZeroYourDiscriminator);

    PacketFields init_zero_your = fields;
    init_zero_your.state = SessionState::Init;
    init_zero_your.your_discriminator = 0;
    BfdSessionGuard early = makeGuard();
    const auto early_result = early.handle(signedPacket(init_zero_your, 1));
    BFD_CHECK(early_result.accepted);
    BFD_CHECK_EQ(early.snapshot().peer_discriminator, kPeerDiscriminator);

    PacketFields wrong_your = fields;
    wrong_your.your_discriminator = 0xDEADBEEFu;
    const auto wrong = established.handle(signedPacket(wrong_your, 2));
    BFD_CHECK(!wrong.accepted);
    BFD_CHECK_EQ(wrong.reason, RejectReason::YourDiscriminatorMismatch);

    GuardConfig multipoint_config;
    multipoint_config.local_discriminator = kLocalDiscriminator;
    multipoint_config.digest = sha1Callback();
    multipoint_config.allow_multipoint_zero_your = true;
    BfdSessionGuard multipoint(multipoint_config);
    BFD_CHECK(multipoint.addKey(kKeyId, kKey1));
    PacketFields multipoint_fields = defaultFields();
    multipoint_fields.state = SessionState::Up;
    multipoint_fields.your_discriminator = 0;
    multipoint_fields.multipoint_m = true;
    BFD_CHECK(multipoint.handle(signedPacket(multipoint_fields, 1)).accepted);
}

void testPollFinalAndTimerTampering() {
    BfdSessionGuard guard = makeGuard();
    PacketFields fields = defaultFields();

    PacketFields poll_fields = fields;
    poll_fields.poll = true;
    const auto poll_result = guard.handle(signedPacket(poll_fields, 1));
    BFD_CHECK(poll_result.accepted);
    BFD_CHECK(poll_result.should_reply_final);

    PacketFields final_fields = fields;
    final_fields.final_bit = true;
    const auto final_result = guard.handle(signedPacket(final_fields, 2));
    BFD_CHECK(final_result.accepted);
    BFD_CHECK(!final_result.should_reply_final);

    PacketFields both_fields = fields;
    both_fields.poll = true;
    both_fields.final_bit = true;
    const auto both_result = guard.handle(signedPacket(both_fields, 3));
    BFD_CHECK(!both_result.accepted);
    BFD_CHECK_EQ(both_result.reason, RejectReason::PollFinalConflict);

    PacketFields zero_timer_fields = fields;
    zero_timer_fields.desired_min_tx_interval = 0;
    const auto zero_timer = guard.handle(signedPacket(zero_timer_fields, 4));
    BFD_CHECK(!zero_timer.accepted);
    BFD_CHECK_EQ(zero_timer.reason, RejectReason::InvalidTimer);

    GuardConfig tight_timer_config;
    tight_timer_config.local_discriminator = kLocalDiscriminator;
    tight_timer_config.digest = sha1Callback();
    tight_timer_config.timers.max_desired_tx_interval_us = 1000;
    BfdSessionGuard tight_guard(tight_timer_config);
    BFD_CHECK(tight_guard.addKey(kKeyId, kKey1));

    PacketFields slow_fields = defaultFields();
    slow_fields.desired_min_tx_interval = 1'000'000;
    const auto slow = tight_guard.handle(signedPacket(slow_fields, 1));
    BFD_CHECK(!slow.accepted);
    BFD_CHECK_EQ(slow.reason, RejectReason::InvalidTimer);

    PacketFields fast_fields = defaultFields();
    fast_fields.desired_min_tx_interval = 500;
    const auto fast = tight_guard.handle(signedPacket(fast_fields, 2));
    BFD_CHECK(fast.accepted);
}

void testMalformedPacketsAndAuthenticationFailures() {
    BfdSessionGuard guard = makeGuard();

    const Bytes too_short(10, 0);
    const auto short_result = guard.handle(too_short);
    BFD_CHECK(!short_result.accepted);
    BFD_CHECK_EQ(short_result.reason, RejectReason::TruncatedPacket);

    PacketFields fields = defaultFields();
    Bytes valid = signedPacket(fields, 1);
    Bytes bad_version = valid;
    bad_version[0] = 0x20;
    const ParseResult version_parse = parsePacket(bad_version);
    BFD_CHECK(!version_parse.ok);
    BFD_CHECK_EQ(version_parse.error, bfd_guard::ParseError::BadVersion);
    BFD_CHECK(!guard.handle(bad_version).accepted);

    Bytes bad_auth_length = valid;
    bad_auth_length[25] = 27;
    const ParseResult length_parse = parsePacket(bad_auth_length);
    BFD_CHECK(!length_parse.ok);
    BFD_CHECK_EQ(length_parse.error, bfd_guard::ParseError::InvalidAuthLength);

    Bytes unsupported_type = valid;
    unsupported_type[24] = 1;
    const ParseResult type_parse = parsePacket(unsupported_type);
    BFD_CHECK(!type_parse.ok);
    BFD_CHECK_EQ(type_parse.error, bfd_guard::ParseError::UnsupportedAuthType);

    Bytes tampered_state = valid;
    tampered_state[1] = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(SessionState::AdminDown) << bfd_guard::kStateShift) |
        bfd_guard::kFlagAuthenticationPresent);
    const auto tampered_result = guard.handle(tampered_state);
    BFD_CHECK(!tampered_result.accepted);
    BFD_CHECK_EQ(tampered_result.reason, RejectReason::DigestMismatch);
}

} // namespace

int main() {
    testSha1ReferenceVector();
    testRfc5880WireVectorAndParse();
    testKeyIsFilledIntoDigestSlot();
    testCircularWindowBoundariesAndWrap();
    testGuardModuloWrapWindow();
    testMeticulousReplayAndTearProtection();
    testNonMeticulousEqualAndRollbackRules();
    testMultiKeySmoothRotation();
    testDowngradeStrippingAndReplayTear();
    testUpZeroYourDiscriminatorHijack();
    testPollFinalAndTimerTampering();
    testMalformedPacketsAndAuthenticationFailures();

    std::cout << "bfd_guard tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
