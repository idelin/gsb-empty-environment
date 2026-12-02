#include "mle_guard/mle_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace mle_guard;

namespace {

int g_total_checks = 0;
int g_failed_checks = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                     \
        ++g_total_checks;                                                                    \
        if (!(condition)) {                                                                 \
            ++g_failed_checks;                                                               \
            std::cerr << "CHECK failed: " #condition " at " __FILE__ ":" << __LINE__ << '\n'; \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                                            \
    do {                                                                                     \
        auto check_actual = (actual);                                                        \
        auto check_expected = (expected);                                                   \
        ++g_total_checks;                                                                    \
        if (!(check_actual == check_expected)) {                                             \
            ++g_failed_checks;                                                               \
            std::cerr << "CHECK_EQ failed: " #actual " == " #expected " at " __FILE__ ":"    \
                      << __LINE__ << '\n';                                                   \
        }                                                                                    \
    } while (0)

#define CHECK_REASON(result, expected_reason)                                               \
    do {                                                                                     \
        const VerificationResult& check_result = (result);                                   \
        ++g_total_checks;                                                                    \
        if (check_result.reason != (expected_reason)) {                                      \
            ++g_failed_checks;                                                               \
            std::cerr << "REASON mismatch at " __FILE__ ":" << __LINE__                     \
                      << ": expected " << rejectReasonName(expected_reason)                  \
                      << ", actual " << rejectReasonName(check_result.reason)                 \
                      << " (" << check_result.detail << ")\n";                                \
        }                                                                                    \
    } while (0)

Eui64 testAddress() {
    return Eui64{0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
}

Eui64 otherAddress() {
    return Eui64{0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
}

std::array<uint8_t, 16> testKey(uint8_t seed) {
    std::array<uint8_t, 16> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(seed * 17u + i * 3u + 1u);
    }
    return key;
}

void appendBytes(Bytes& output, const uint8_t* data, size_t size) {
    output.insert(output.end(), data, data + size);
}

void appendEui(Bytes& output, const Eui64& address) {
    appendBytes(output, address.data(), address.size());
}

Bytes encodeTlv(uint8_t type, const Bytes& value, bool force_extended = false) {
    Bytes encoded;
    encoded.push_back(type);
    if (force_extended || value.size() >= 0xFF) {
        encoded.push_back(0xFF);
        encoded.push_back(static_cast<uint8_t>((value.size() >> 8) & 0xFFu));
        encoded.push_back(static_cast<uint8_t>(value.size() & 0xFFu));
    } else {
        encoded.push_back(static_cast<uint8_t>(value.size()));
    }
    appendBytes(encoded, value.data(), value.size());
    return encoded;
}

Bytes leaderDataValue(uint32_t partition_id, uint8_t version,
                      uint8_t stable_version, uint8_t router_id,
                      uint8_t weight) {
    Bytes value(8);
    storeBe32(value.data(), partition_id);
    value[4] = version;
    value[5] = stable_version;
    value[6] = router_id;
    value[7] = weight;
    return value;
}

// Deterministic test double for the platform AES-128-CCM* callback. It follows
// the same nonce/AAD/MIC boundaries as the real callback contract but uses a
// keyed stream and tag so the unit tests remain dependency-free and fast.
class DeterministicCcmCallback {
public:
    using Key = std::array<uint8_t, 16>;

    std::map<uint32_t, Key> keys;
    mutable size_t callback_calls = 0;
    mutable std::array<uint8_t, kCcmNonceSize> last_nonce{};

    void addKey(uint32_t key_sequence, const Key& key) {
        keys.emplace(key_sequence, key);
    }

    bool operator()(const CcmRequest& request, Bytes& plaintext) const {
        ++callback_calls;
        last_nonce = request.nonce;

        auto key_it = keys.find(request.security.key_source);
        if (key_it == keys.end() || request.mic.size() != kLevel5MicSize) {
            return false;
        }

        const uint32_t expected_mic =
            computeMic(key_it->second, request.nonce, request.aad,
                       request.ciphertext);
        const uint32_t actual_mic = loadBe32(request.mic.data());
        if (expected_mic != actual_mic) {
            return false;
        }

        plaintext = applyKeystream(request.ciphertext, key_it->second,
                                   request.nonce);
        return true;
    }

    struct ProtectedFrame {
        Bytes ciphertext;
        Bytes mic;
    };

    ProtectedFrame protect(uint32_t key_sequence, const Eui64& source,
                           uint32_t frame_counter, ByteView aad,
                           const Bytes& plaintext) const {
        auto key_it = keys.find(key_sequence);
        if (key_it == keys.end()) {
            throw std::runtime_error("DeterministicCcmCallback has no key for sequence");
        }

        const auto nonce = buildCcmNonce(source, frame_counter,
                                         kSecurityLevelEncMic32);
        Bytes ciphertext =
            applyKeystream(ByteView(plaintext), key_it->second, nonce);
        const uint32_t mic_value =
            computeMic(key_it->second, nonce, aad, ByteView(ciphertext));

        ProtectedFrame protected_frame;
        protected_frame.ciphertext = std::move(ciphertext);
        protected_frame.mic.resize(kLevel5MicSize);
        storeBe32(protected_frame.mic.data(), mic_value);
        return protected_frame;
    }

private:
    static uint64_t splitmix64(uint64_t value) {
        value += 0x9E3779B97F4A7C15ULL;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ULL;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBULL;
        return value ^ (value >> 31);
    }

    static uint32_t computeMic(const Key& key,
                              const std::array<uint8_t, kCcmNonceSize>& nonce,
                              ByteView aad, ByteView ciphertext) {
        uint32_t hash = 0x811C9DC5u;
        auto feed = [&](const uint8_t* data, size_t size) {
            for (size_t i = 0; i < size; ++i) {
                hash ^= data[i];
                hash *= 0x01000193u;
            }
        };
        feed(key.data(), key.size());
        feed(nonce.data(), nonce.size());
        feed(aad.data(), aad.size());
        feed(ciphertext.data(), ciphertext.size());
        hash ^= hash >> 16;
        hash *= 0x7FEB352Du;
        hash ^= hash >> 15;
        hash *= 0x846CA68Bu;
        hash ^= hash >> 16;
        return hash;
    }

    static Bytes applyKeystream(ByteView input, const Key& key,
                                const std::array<uint8_t, kCcmNonceSize>& nonce) {
        Bytes output(input.size());
        uint64_t seed = 0x123456789ABCDEF0ULL;
        for (uint8_t byte : key) {
            seed ^= static_cast<uint64_t>(byte);
            seed = splitmix64(seed);
        }
        for (uint8_t byte : nonce) {
            seed ^= static_cast<uint64_t>(byte);
            seed = splitmix64(seed);
        }

        uint64_t stream_block = 0;
        size_t block_index = 0;
        for (size_t i = 0; i < input.size(); ++i) {
            if ((i & 7u) == 0) {
                stream_block = splitmix64(
                    seed + static_cast<uint64_t>(block_index) *
                               0x9E3779B97F4A7C15ULL);
                ++block_index;
            }
            const unsigned shift = static_cast<unsigned>((i & 7u) * 8u);
            output[i] = static_cast<uint8_t>(
                input[i] ^ static_cast<uint8_t>((stream_block >> shift) & 0xFFu));
        }
        return output;
    }
};

struct TlvItem {
    uint8_t type;
    Bytes value;
    bool force_extended = false;
};

class FrameBuilder {
public:
    Eui64 source = testAddress();
    bool secure = true;
    MleCommand command = MleCommand::Advertisement;
    uint32_t key_sequence = 1;
    uint32_t frame_counter = 1;
    uint8_t key_index = 1;
    std::vector<TlvItem> tlvs;
    Bytes raw_tlvs;

    FrameBuilder& setCommand(MleCommand value) {
        command = value;
        return *this;
    }

    FrameBuilder& setSecurity(uint32_t sequence, uint32_t counter,
                              uint8_t index = 1) {
        key_sequence = sequence;
        frame_counter = counter;
        key_index = index;
        secure = true;
        return *this;
    }

    FrameBuilder& addTlv(uint8_t type, Bytes value, bool extended = false) {
        tlvs.push_back(TlvItem{type, std::move(value), extended});
        return *this;
    }

    FrameBuilder& addSourceAddress(const Eui64& address) {
        return addTlv(static_cast<uint8_t>(TlvType::SourceAddress),
                      Bytes(address.begin(), address.end()));
    }

    FrameBuilder& addChallenge(const Bytes& challenge) {
        return addTlv(static_cast<uint8_t>(TlvType::Challenge), challenge);
    }

    FrameBuilder& addResponse(const Bytes& response) {
        return addTlv(static_cast<uint8_t>(TlvType::Response), response);
    }

    FrameBuilder& addLeaderData(const LeaderData& leader) {
        return addTlv(static_cast<uint8_t>(TlvType::LeaderData),
                      leaderDataValue(leader.partition_id,
                                      leader.data_version,
                                      leader.stable_data_version,
                                      leader.leader_router_id,
                                      leader.leader_weight));
    }

    FrameBuilder& addRawTlvBytes(Bytes raw) {
        appendBytes(raw_tlvs, raw.data(), raw.size());
        return *this;
    }

    Bytes buildPlaintext() const {
        Bytes frame;
        frame.push_back(kSecuritySuitePlaintext);
        frame.push_back(static_cast<uint8_t>(command));
        appendEncodedTlvs(frame);
        appendBytes(frame, raw_tlvs.data(), raw_tlvs.size());
        return frame;
    }

    Bytes buildSecure(const DeterministicCcmCallback& ccm) const {
        const Bytes prefix = buildSecurityPrefix(key_sequence, frame_counter);
        const Bytes body = buildCommandAndTlvs();
        const auto protected_frame =
            ccm.protect(key_sequence, source, frame_counter,
                        ByteView(prefix), body);

        Bytes frame = prefix;
        appendBytes(frame, protected_frame.ciphertext.data(),
                    protected_frame.ciphertext.size());
        appendBytes(frame, protected_frame.mic.data(),
                    protected_frame.mic.size());
        return frame;
    }

    Bytes buildForgedHighSequence(const DeterministicCcmCallback& ccm,
                                   uint32_t wire_key_sequence,
                                   uint32_t authentication_key_sequence) const {
        const Bytes prefix =
            buildSecurityPrefix(wire_key_sequence, frame_counter);
        const Bytes body = buildCommandAndTlvs();
        const auto protected_frame = ccm.protect(
            authentication_key_sequence, source, frame_counter,
            ByteView(prefix), body);

        Bytes frame = prefix;
        appendBytes(frame, protected_frame.ciphertext.data(),
                    protected_frame.ciphertext.size());
        appendBytes(frame, protected_frame.mic.data(),
                    protected_frame.mic.size());
        return frame;
    }

private:
    Bytes buildSecurityPrefix(uint32_t sequence, uint32_t counter) const {
        Bytes prefix;
        prefix.push_back(kSecuritySuiteAuxiliary);
        prefix.push_back(kAuxSecurityControlFixed);
        prefix.resize(prefix.size() + 4);
        storeLe32(prefix.data() + 2, counter);
        prefix.resize(prefix.size() + 4);
        storeBe32(prefix.data() + 6, sequence);
        prefix.push_back(key_index);
        return prefix;
    }

    void appendEncodedTlvs(Bytes& frame) const {
        for (const TlvItem& item : tlvs) {
            Bytes encoded = encodeTlv(item.type, item.value,
                                     item.force_extended);
            appendBytes(frame, encoded.data(), encoded.size());
        }
    }

    Bytes buildCommandAndTlvs() const {
        Bytes body;
        body.push_back(static_cast<uint8_t>(command));
        appendEncodedTlvs(body);
        appendBytes(body, raw_tlvs.data(), raw_tlvs.size());
        return body;
    }
};

FrameInput makeFrameInput(const Bytes& frame, const Eui64& source,
                          DeterministicCcmCallback& ccm, uint64_t now_ms) {
    FrameInput input;
    input.frame = ByteView(frame.data(), frame.size());
    input.source_eui64 = source;
    input.now_ms = now_ms;
    input.ccm = [&ccm](const CcmRequest& request, Bytes& plaintext) {
        return ccm(request, plaintext);
    };
    return input;
}

VerificationResult verifyFrame(MleGuard& guard, const Bytes& frame,
                               const Eui64& source,
                               DeterministicCcmCallback& ccm,
                               uint64_t now_ms = 1000) {
    return guard.verify(makeFrameInput(frame, source, ccm, now_ms));
}

FrameInput makePlainInput(const Bytes& frame, const Eui64& source,
                          uint64_t now_ms) {
    FrameInput input;
    input.frame = ByteView(frame.data(), frame.size());
    input.source_eui64 = source;
    input.now_ms = now_ms;
    return input;
}

void testTlvCodecAndExtendedLength() {
    std::cout << "  - TLV regular/extended length and truncation\n";

    Bytes payload;
    payload.push_back(static_cast<uint8_t>(TlvType::SourceAddress));
    payload.push_back(8);
    appendEui(payload, testAddress());

    Bytes extended_value(300, 0xAB);
    Bytes extended_tlv = encodeTlv(
        static_cast<uint8_t>(TlvType::NetworkData), extended_value, true);
    appendBytes(payload, extended_tlv.data(), extended_tlv.size());

    std::vector<Tlv> tlvs;
    RejectReason error = RejectReason::None;
    std::string detail;
    CHECK(parseTlvSequence(ByteView(payload), tlvs, error, &detail));
    CHECK_EQ(tlvs.size(), 2u);
    CHECK_EQ(tlvs[0].type, static_cast<uint8_t>(TlvType::SourceAddress));
    CHECK_EQ(tlvs[0].length, 8u);
    CHECK_EQ(tlvs[1].length, 300u);
    CHECK_EQ(tlvs[1].header_size, 4u);
    CHECK(tlvs[1].value.size() == 300);
    CHECK(tlvs[1].value[299] == 0xAB);

    const Bytes truncated_value = {0x01, 0x05, 0x01, 0x02};
    CHECK(!parseTlvSequence(ByteView(truncated_value), tlvs, error));
    CHECK_EQ(error, RejectReason::TlvValueTruncated);

    const Bytes extended_header_truncated = {0x03, 0xFF, 0x01};
    CHECK(!parseTlvSequence(ByteView(extended_header_truncated), tlvs, error));
    CHECK_EQ(error, RejectReason::ExtendedLengthTruncated);

    const Bytes extended_length_beyond_payload = {0x03, 0xFF, 0x01, 0x00};
    CHECK(!parseTlvSequence(ByteView(extended_length_beyond_payload), tlvs, error));
    CHECK_EQ(error, RejectReason::TlvValueTruncated);

    const Bytes one_byte_header = {0x01};
    CHECK(!parseTlvSequence(ByteView(one_byte_header), tlvs, error));
    CHECK_EQ(error, RejectReason::TlvHeaderTruncated);
}

void testPlaintextBootstrapPolicy() {
    std::cout << "  - plaintext suite allowlist\n";

    MleGuard guard;
    const Eui64 source = testAddress();
    const Bytes challenge = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};

    FrameBuilder bootstrap;
    bootstrap.source = source;
    bootstrap.setCommand(MleCommand::LinkRequest);
    bootstrap.addSourceAddress(source);
    bootstrap.addChallenge(challenge);
    const Bytes plain_request = bootstrap.buildPlaintext();

    VerificationResult accepted =
        guard.verify(makePlainInput(plain_request, source, 1000));
    CHECK(accepted.accepted);
    if (!accepted.accepted) {
        std::cerr << "    plaintext request rejected: "
                  << rejectReasonName(accepted.reason) << " "
                  << accepted.detail << '\n';
    }
    CHECK(accepted.command == MleCommand::LinkRequest);
    CHECK(accepted.challenge.has_value());
    CHECK(accepted.challenge.value() == challenge);

    FrameBuilder plain_advertisement;
    plain_advertisement.source = source;
    plain_advertisement.setCommand(MleCommand::Advertisement);
    plain_advertisement.addSourceAddress(source);
    const VerificationResult denied = guard.verify(
        makePlainInput(plain_advertisement.buildPlaintext(), source, 2000));
    CHECK_REASON(denied, RejectReason::PlaintextCommandNotAllowed);

    FrameBuilder plain_accept;
    plain_accept.source = source;
    plain_accept.setCommand(MleCommand::LinkAccept);
    plain_accept.addSourceAddress(source);
    const VerificationResult accept_denied = guard.verify(
        makePlainInput(plain_accept.buildPlaintext(), source, 3000));
    CHECK_REASON(accept_denied, RejectReason::PlaintextCommandNotAllowed);

    const Bytes invalid_suite = {0x01, 0x00};
    const VerificationResult bad_suite =
        guard.verify(makePlainInput(invalid_suite, source, 4000));
    CHECK_REASON(bad_suite, RejectReason::UnknownSecuritySuite);
}

void testAuxHeaderNonceAndCallbackFailure() {
    std::cout << "  - Auxiliary Header, 13-byte nonce, MIC failure\n";

    const Eui64 source = testAddress();
    const uint32_t counter = 0x07060504u;
    const auto nonce = buildCcmNonce(source, counter, kSecurityLevelEncMic32);
    std::array<uint8_t, kCcmNonceSize> expected_nonce{};
    for (size_t i = 0; i < source.size(); ++i) {
        expected_nonce[i] = source[i];
    }
    storeLe32(expected_nonce.data() + 8, counter);
    expected_nonce[12] = kSecurityLevelEncMic32;
    CHECK(nonce == expected_nonce);

    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x11));

    FrameBuilder builder;
    builder.source = source;
    builder.setSecurity(1, 0x12345678u);
    builder.setCommand(MleCommand::Advertisement);
    builder.addSourceAddress(source);
    const Bytes frame = builder.buildSecure(ccm);

    MleGuard guard;
    const VerificationResult result = verifyFrame(guard, frame, source, ccm, 100);
    CHECK(result.accepted);
    if (!result.accepted) {
        std::cerr << "    secure frame rejected: "
                  << rejectReasonName(result.reason) << " " << result.detail << '\n';
    }
    CHECK(result.security.has_value());
    CHECK_EQ(result.security->security_control, kAuxSecurityControlFixed);
    CHECK_EQ(result.security->security_level, kSecurityLevelEncMic32);
    CHECK_EQ(result.security->key_id_mode, kKeyIdMode2);
    CHECK_EQ(result.security->frame_counter, 0x12345678u);
    CHECK_EQ(result.security->key_source, 1u);
    CHECK_EQ(result.security->key_index, 1u);
    CHECK_EQ(ccm.last_nonce[8], static_cast<uint8_t>(0x78));
    CHECK_EQ(ccm.last_nonce[9], static_cast<uint8_t>(0x56));
    CHECK_EQ(ccm.last_nonce[10], static_cast<uint8_t>(0x34));
    CHECK_EQ(ccm.last_nonce[11], static_cast<uint8_t>(0x12));
    CHECK_EQ(ccm.last_nonce[12], static_cast<uint8_t>(5));

    Bytes tampered = frame;
    tampered.back() ^= 0x01u;
    const VerificationResult mic_failure =
        verifyFrame(guard, tampered, source, ccm, 101);
    CHECK_REASON(mic_failure, RejectReason::CcmAuthenticationFailed);

    Bytes bad_control = frame;
    bad_control[1] = 0x05;
    const VerificationResult bad_control_result =
        verifyFrame(guard, bad_control, source, ccm, 102);
    CHECK_REASON(bad_control_result, RejectReason::InvalidSecurityControl);

    const Bytes truncated_aux = {0x00, 0x15, 0x01, 0x02};
    const VerificationResult truncated_result =
        verifyFrame(guard, truncated_aux, source, ccm, 103);
    CHECK_REASON(truncated_result, RejectReason::AuxHeaderTruncated);

    FrameInput missing_callback = makeFrameInput(frame, source, ccm, 104);
    missing_callback.ccm = nullptr;
    const VerificationResult no_callback = guard.verify(missing_callback);
    CHECK_REASON(no_callback, RejectReason::MissingCcmCallback);
}

void testLegalKeyRotation() {
    std::cout << "  - legal Key Sequence rotation\n";

    MleGuard guard;
    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x01));
    ccm.addKey(2, testKey(0x02));
    const Eui64 source = testAddress();

    LeaderData old_leader{0x11223344u, 7, 8, 0x0A, 64};
    FrameBuilder old_epoch;
    old_epoch.source = source;
    old_epoch.setSecurity(1, 10);
    old_epoch.setCommand(MleCommand::Advertisement);
    old_epoch.addSourceAddress(source);
    old_epoch.addLeaderData(old_leader);

    const VerificationResult first =
        verifyFrame(guard, old_epoch.buildSecure(ccm), source, ccm, 1000);
    CHECK(first.accepted);
    CHECK_EQ(guard.neighbors().find(source)->key_sequence, 1u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 10u);
    CHECK(first.leader_data.has_value());
    CHECK_EQ(first.leader_data->leader_weight, 64u);

    FrameBuilder old_epoch_next;
    old_epoch_next.source = source;
    old_epoch_next.setSecurity(1, 11);
    old_epoch_next.setCommand(MleCommand::Advertisement);
    old_epoch_next.addSourceAddress(source);
    old_epoch_next.addTlv(static_cast<uint8_t>(TlvType::Mode), Bytes{0x03});
    const VerificationResult next_old =
        verifyFrame(guard, old_epoch_next.buildSecure(ccm), source, ccm, 1001);
    CHECK(next_old.accepted);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 11u);

    LeaderData new_leader{0x11223344u, 8, 8, 0x0A, 128};
    FrameBuilder rotated;
    rotated.source = source;
    rotated.setSecurity(2, 0);
    rotated.setCommand(MleCommand::Advertisement);
    rotated.addSourceAddress(source);
    rotated.addLeaderData(new_leader);
    const Bytes rotated_frame = rotated.buildSecure(ccm);
    const VerificationResult rotation =
        verifyFrame(guard, rotated_frame, source, ccm, 1002);
    CHECK(rotation.accepted);
    if (!rotation.accepted) {
        std::cerr << "    rotation rejected: "
                  << rejectReasonName(rotation.reason) << " "
                  << rotation.detail << '\n';
    }
    const NeighborState* state = guard.neighbors().find(source);
    CHECK(state != nullptr);
    CHECK_EQ(state->key_sequence, 2u);
    CHECK_EQ(state->mle_frame_counter, 0u);
    CHECK(rotation.leader_data.has_value());
    CHECK_EQ(rotation.leader_data->data_version, 8u);
    CHECK_EQ(rotation.leader_data->leader_weight, 128u);

    FrameBuilder new_epoch_next;
    new_epoch_next.source = source;
    new_epoch_next.setSecurity(2, 1);
    new_epoch_next.setCommand(MleCommand::Advertisement);
    new_epoch_next.addSourceAddress(source);
    const VerificationResult after_rotation =
        verifyFrame(guard, new_epoch_next.buildSecure(ccm), source, ccm, 1003);
    CHECK(after_rotation.accepted);
    CHECK_EQ(guard.neighbors().find(source)->key_sequence, 2u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);
    CHECK_EQ(ccm.callback_calls, 4u);
}

void testOldKeySequenceReplay() {
    std::cout << "  - old Key Sequence replay after rotation\n";

    MleGuard guard;
    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x01));
    ccm.addKey(2, testKey(0x02));
    const Eui64 source = testAddress();

    FrameBuilder old_first;
    old_first.source = source;
    old_first.setSecurity(1, 5);
    old_first.addSourceAddress(source);
    const Bytes old_first_frame = old_first.buildSecure(ccm);
    CHECK(verifyFrame(guard, old_first_frame, source, ccm, 1000).accepted);

    FrameBuilder rotation;
    rotation.source = source;
    rotation.setSecurity(2, 0);
    rotation.addSourceAddress(source);
    CHECK(verifyFrame(guard, rotation.buildSecure(ccm), source, ccm, 1001).accepted);

    FrameBuilder current;
    current.source = source;
    current.setSecurity(2, 1);
    current.addSourceAddress(source);
    CHECK(verifyFrame(guard, current.buildSecure(ccm), source, ccm, 1002).accepted);

    FrameBuilder old_higher_counter;
    old_higher_counter.source = source;
    old_higher_counter.setSecurity(1, 6);
    old_higher_counter.addSourceAddress(source);
    const VerificationResult old_replay = verifyFrame(
        guard, old_higher_counter.buildSecure(ccm), source, ccm, 1003);
    CHECK_REASON(old_replay, RejectReason::StaleKeySequence);
    CHECK_EQ(guard.neighbors().find(source)->key_sequence, 2u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);

    const VerificationResult captured_old_frame =
        verifyFrame(guard, old_first_frame, source, ccm, 1004);
    CHECK_REASON(captured_old_frame, RejectReason::StaleKeySequence);
    CHECK_EQ(guard.neighbors().find(source)->key_sequence, 2u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);
}

void testCounterWrapAndSaturation() {
    std::cout << "  - 32-bit counter wrap and 0xFFFFFFFF saturation\n";

    MleGuard guard;
    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x09));
    const Eui64 source = testAddress();

    FrameBuilder first;
    first.source = source;
    first.setSecurity(1, 1);
    first.addSourceAddress(source);
    CHECK(verifyFrame(guard, first.buildSecure(ccm), source, ccm, 1000).accepted);

    FrameBuilder near_saturation;
    near_saturation.source = source;
    near_saturation.setSecurity(1, 0xFFFFFFFEu);
    near_saturation.addSourceAddress(source);
    CHECK(verifyFrame(guard, near_saturation.buildSecure(ccm), source, ccm, 1001)
              .accepted);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 0xFFFFFFFEu);

    const struct WrapCase {
        uint32_t counter;
        RejectReason expected;
    } cases[] = {
        {0x00000000u, RejectReason::CounterReplay},
        {0xFFFFFFFFu, RejectReason::CounterSaturated},
        {0xFFFFFFFEu, RejectReason::CounterReplay},
        {0xFFFFFFFDu, RejectReason::CounterReplay},
    };

    for (const WrapCase& test_case : cases) {
        FrameBuilder frame;
        frame.source = source;
        frame.setSecurity(1, test_case.counter);
        frame.addSourceAddress(source);
        const VerificationResult result =
            verifyFrame(guard, frame.buildSecure(ccm), source, ccm, 2000);
        CHECK_REASON(result, test_case.expected);
        CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter,
                 0xFFFFFFFEu);
    }
}

void testForgedHighKeySequence() {
    std::cout << "  - forged unverified high Key Sequence transition\n";

    MleGuard guard;
    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x03));
    const Eui64 source = testAddress();

    FrameBuilder established;
    established.source = source;
    established.setSecurity(1, 1);
    established.addSourceAddress(source);
    CHECK(verifyFrame(guard, established.buildSecure(ccm), source, ccm, 1000)
              .accepted);

    FrameBuilder forged;
    forged.source = source;
    forged.setSecurity(1, 2);
    forged.setCommand(MleCommand::Advertisement);
    forged.addSourceAddress(source);

    // The header claims Key Sequence 99, but the MIC was produced with the old
    // key and the callback has no key for sequence 99.
    const Bytes forged_frame =
        forged.buildForgedHighSequence(ccm, /*wire_key_sequence=*/99,
                                       /*authentication_key_sequence=*/1);
    const VerificationResult result =
        verifyFrame(guard, forged_frame, source, ccm, 1001);
    CHECK_REASON(result, RejectReason::CcmAuthenticationFailed);

    const NeighborState* state = guard.neighbors().find(source);
    CHECK(state != nullptr);
    CHECK_EQ(state->key_sequence, 1u);
    CHECK_EQ(state->mle_frame_counter, 1u);
    CHECK(ccm.callback_calls >= 2u);

    // A high-sequence header alone must never mutate state through a callback
    // that rejects the frame.
    FrameBuilder probe;
    probe.source = source;
    probe.setSecurity(100, 3);
    probe.addSourceAddress(source);
    const Bytes probe_frame =
        probe.buildForgedHighSequence(ccm, /*wire_key_sequence=*/100,
                                       /*authentication_key_sequence=*/1);
    const VerificationResult probe_result =
        verifyFrame(guard, probe_frame, source, ccm, 1002);
    CHECK_REASON(probe_result, RejectReason::CcmAuthenticationFailed);
    CHECK_EQ(guard.neighbors().find(source)->key_sequence, 1u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);
}

void testUnpairedResponseAndChallengeBinding() {
    std::cout << "  - unpaired Response and EUI-64 challenge binding\n";

    const Eui64 source = testAddress();
    const Eui64 other = otherAddress();
    const Bytes challenge = {0x42, 0x43, 0x44, 0x45,
                             0x46, 0x47, 0x48, 0x49};

    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x05));
    MleGuard guard;

    FrameBuilder unpaired;
    unpaired.source = source;
    unpaired.setSecurity(1, 1);
    unpaired.setCommand(MleCommand::LinkAccept);
    unpaired.addSourceAddress(source);
    unpaired.addResponse(challenge);
    const VerificationResult unpaired_result =
        verifyFrame(guard, unpaired.buildSecure(ccm), source, ccm, 1000);
    CHECK_REASON(unpaired_result, RejectReason::ResponseWithoutChallenge);
    CHECK(guard.neighbors().find(source) == nullptr);

    guard.challenges().registerChallenge(
        source, ByteView(challenge.data(), challenge.size()), 1000, 30000);
    const VerificationResult paired_result =
        verifyFrame(guard, unpaired.buildSecure(ccm), source, ccm, 2000);
    CHECK(paired_result.accepted);
    if (!paired_result.accepted) {
        std::cerr << "    paired response rejected: "
                  << rejectReasonName(paired_result.reason) << " "
                  << paired_result.detail << '\n';
    }
    CHECK_EQ(guard.challenges().size(), 0u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);

    guard.challenges().registerChallenge(
        other, ByteView(challenge.data(), challenge.size()), 3000, 30000);
    FrameBuilder wrong_address;
    wrong_address.source = source;
    wrong_address.setSecurity(1, 2);
    wrong_address.setCommand(MleCommand::LinkAccept);
    wrong_address.addSourceAddress(source);
    wrong_address.addResponse(challenge);
    const VerificationResult mismatch_result =
        verifyFrame(guard, wrong_address.buildSecure(ccm), source, ccm, 4000);
    CHECK_REASON(mismatch_result, RejectReason::ChallengeAddressMismatch);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);

    guard.challenges().clear();
    guard.challenges().registerChallenge(
        source, ByteView(challenge.data(), challenge.size()), 1000, 1000);
    FrameBuilder expired_response;
    expired_response.source = source;
    expired_response.setSecurity(1, 3);
    expired_response.setCommand(MleCommand::LinkAccept);
    expired_response.addSourceAddress(source);
    expired_response.addResponse(challenge);
    const VerificationResult expired_result = verifyFrame(
        guard, expired_response.buildSecure(ccm), source, ccm, 2001);
    CHECK_REASON(expired_result, RejectReason::ChallengeExpired);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 1u);

    FrameBuilder orphan_accept;
    orphan_accept.source = source;
    orphan_accept.setSecurity(1, 4);
    orphan_accept.setCommand(MleCommand::LinkAccept);
    orphan_accept.addSourceAddress(source);
    const VerificationResult orphan_result =
        verifyFrame(guard, orphan_accept.buildSecure(ccm), source, ccm, 5000);
    CHECK_REASON(orphan_result, RejectReason::LinkAcceptWithoutChallenge);

    // End-to-end learning: a verified Challenge TLV from the initiator creates
    // the binding, and the matching Response TLV from the same EUI-64 is then
    // accepted exactly once.
    MleGuard end_to_end_guard;
    FrameBuilder link_request;
    link_request.source = source;
    link_request.setSecurity(1, 1);
    link_request.setCommand(MleCommand::LinkRequest);
    link_request.addSourceAddress(source);
    link_request.addChallenge(challenge);
    const VerificationResult request_result =
        verifyFrame(end_to_end_guard, link_request.buildSecure(ccm), source,
                    ccm, 6000);
    CHECK(request_result.accepted);
    CHECK_EQ(end_to_end_guard.challenges().size(), 1u);

    FrameBuilder link_accept;
    link_accept.source = source;
    link_accept.setSecurity(1, 2);
    link_accept.setCommand(MleCommand::LinkAccept);
    link_accept.addSourceAddress(source);
    link_accept.addResponse(challenge);
    const VerificationResult accept_result =
        verifyFrame(end_to_end_guard, link_accept.buildSecure(ccm), source,
                    ccm, 6001);
    CHECK(accept_result.accepted);
    CHECK_EQ(end_to_end_guard.challenges().size(), 0u);

    const VerificationResult repeated_response =
        verifyFrame(end_to_end_guard, link_accept.buildSecure(ccm), source,
                    ccm, 6002);
    // The freshly rebuilt frame has the same counter 2 and the challenge was
    // consumed; either security replay or challenge consumption rejects it.
    CHECK(!repeated_response.accepted);
}

void testDuplicateCriticalTlvs() {
    std::cout << "  - duplicate critical TLV rejection\n";

    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x07));
    MleGuard guard;
    const Eui64 source = testAddress();

    FrameBuilder duplicate_source;
    duplicate_source.source = source;
    duplicate_source.setSecurity(1, 1);
    duplicate_source.addSourceAddress(source);
    duplicate_source.addSourceAddress(source);
    const VerificationResult source_result = verifyFrame(
        guard, duplicate_source.buildSecure(ccm), source, ccm, 1000);
    CHECK_REASON(source_result, RejectReason::DuplicateCriticalTlv);
    CHECK(guard.neighbors().find(source) == nullptr);

    const Bytes challenge = {1, 2, 3, 4};
    FrameBuilder duplicate_challenge;
    duplicate_challenge.source = source;
    duplicate_challenge.setSecurity(1, 2);
    duplicate_challenge.addChallenge(challenge);
    duplicate_challenge.addChallenge(challenge);
    const VerificationResult challenge_result = verifyFrame(
        guard, duplicate_challenge.buildSecure(ccm), source, ccm, 1001);
    CHECK_REASON(challenge_result, RejectReason::DuplicateCriticalTlv);

    LeaderData leader{1, 2, 3, 4, 5};
    FrameBuilder duplicate_leader;
    duplicate_leader.source = source;
    duplicate_leader.setSecurity(1, 3);
    duplicate_leader.addLeaderData(leader);
    duplicate_leader.addLeaderData(leader);
    const VerificationResult leader_result = verifyFrame(
        guard, duplicate_leader.buildSecure(ccm), source, ccm, 1002);
    CHECK_REASON(leader_result, RejectReason::DuplicateCriticalTlv);
}

void testTlvOnlyPayloadWithCommandHint() {
    std::cout << "  - TLV-only payload with external MLE command hint\n";

    MleGuardConfig config;
    config.command_prefix = false;
    MleGuard guard(config);

    DeterministicCcmCallback ccm;
    ccm.addKey(1, testKey(0x08));
    const Eui64 source = testAddress();
    const LeaderData leader{0x0A0B0C0Du, 1, 2, 0x0B, 90};

    Bytes tlvs = encodeTlv(static_cast<uint8_t>(TlvType::SourceAddress),
                           Bytes(source.begin(), source.end()));
    const Bytes leader_tlv = encodeTlv(
        static_cast<uint8_t>(TlvType::LeaderData),
        leaderDataValue(leader.partition_id, leader.data_version,
                        leader.stable_data_version, leader.leader_router_id,
                        leader.leader_weight));
    appendBytes(tlvs, leader_tlv.data(), leader_tlv.size());

    Bytes prefix;
    prefix.push_back(kSecuritySuiteAuxiliary);
    prefix.push_back(kAuxSecurityControlFixed);
    prefix.resize(6);
    storeLe32(prefix.data() + 2, 7);
    prefix.resize(10);
    storeBe32(prefix.data() + 6, 1);
    prefix.push_back(1);

    const auto protected_frame =
        ccm.protect(1, source, 7, ByteView(prefix), tlvs);
    Bytes secure_frame = prefix;
    appendBytes(secure_frame, protected_frame.ciphertext.data(),
                protected_frame.ciphertext.size());
    appendBytes(secure_frame, protected_frame.mic.data(),
                protected_frame.mic.size());

    FrameInput secure_input =
        makeFrameInput(secure_frame, source, ccm, 1000);
    secure_input.command_hint = MleCommand::Advertisement;
    const VerificationResult secure_result = guard.verify(secure_input);
    CHECK(secure_result.accepted);
    if (!secure_result.accepted) {
        std::cerr << "    TLV-only secure frame rejected: "
                  << rejectReasonName(secure_result.reason) << " "
                  << secure_result.detail << '\n';
    }
    CHECK(secure_result.command == MleCommand::Advertisement);
    CHECK(secure_result.leader_data.has_value());
    CHECK_EQ(secure_result.leader_data->leader_weight, 90u);
    CHECK_EQ(guard.neighbors().find(source)->mle_frame_counter, 7u);

    MleGuardConfig plain_config;
    plain_config.command_prefix = false;
    MleGuard plain_guard(plain_config);
    const Bytes challenge = {0x09, 0x0A, 0x0B, 0x0C};
    Bytes plain_tlvs = encodeTlv(
        static_cast<uint8_t>(TlvType::SourceAddress),
        Bytes(source.begin(), source.end()));
    const Bytes challenge_tlv = encodeTlv(
        static_cast<uint8_t>(TlvType::Challenge), challenge);
    appendBytes(plain_tlvs, challenge_tlv.data(), challenge_tlv.size());

    Bytes plain_frame;
    plain_frame.push_back(kSecuritySuitePlaintext);
    appendBytes(plain_frame, plain_tlvs.data(), plain_tlvs.size());

    FrameInput plain_input = makePlainInput(plain_frame, source, 2000);
    plain_input.command_hint = MleCommand::LinkRequest;
    const VerificationResult plain_result = plain_guard.verify(plain_input);
    CHECK(plain_result.accepted);
    CHECK(plain_result.command == MleCommand::LinkRequest);
    CHECK(plain_result.challenge.has_value());
    CHECK_EQ(plain_guard.challenges().size(), 1u);
}

}  // namespace

int main() {
    std::cout << "MLE Guard C++17 test suite\n";
    testTlvCodecAndExtendedLength();
    testPlaintextBootstrapPolicy();
    testAuxHeaderNonceAndCallbackFailure();
    testLegalKeyRotation();
    testOldKeySequenceReplay();
    testCounterWrapAndSaturation();
    testForgedHighKeySequence();
    testUnpairedResponseAndChallengeBinding();
    testDuplicateCriticalTlvs();
    testTlvOnlyPayloadWithCommandHint();

    std::cout << "\nChecks: " << g_total_checks
              << ", failures: " << g_failed_checks << '\n';
    return g_failed_checks == 0 ? 0 : 1;
}
