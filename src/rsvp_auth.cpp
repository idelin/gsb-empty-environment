#include "rsvp_auth.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <utility>

namespace rsvp {
namespace auth {

namespace {

constexpr std::uint8_t kHandshakeFlag = 0x01;

std::uint32_t rotateRight(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32U - count));
}

class Sha256 {
public:
    Sha256() {
        state_[0] = 0x6a09e667U;
        state_[1] = 0xbb67ae85U;
        state_[2] = 0x3c6ef372U;
        state_[3] = 0xa54ff53aU;
        state_[4] = 0x510e527fU;
        state_[5] = 0x9b05688cU;
        state_[6] = 0x1f83d9abU;
        state_[7] = 0x5be0cd19U;
    }

    void update(const std::uint8_t* data, std::size_t length) {
        if (length == 0U) {
            return;
        }
        total_length_ += static_cast<std::uint64_t>(length);
        std::size_t offset = 0;
        while (offset < length) {
            const std::size_t available = 64U - buffer_length_;
            const std::size_t take = std::min(available, length - offset);
            std::memcpy(buffer_ + buffer_length_, data + offset, take);
            buffer_length_ += take;
            offset += take;
            if (buffer_length_ == 64U) {
                transform(buffer_);
                buffer_length_ = 0;
            }
        }
    }

    std::array<std::uint8_t, kSha256DigestSize> finish() {
        const std::uint64_t bit_length = total_length_ * 8U;
        std::uint8_t padding[72] = {};
        padding[0] = 0x80U;
        const std::size_t used = buffer_length_;
        const std::size_t padding_length =
            (used < 56U) ? (56U - used) : (120U - used);
        update(padding, padding_length);

        std::uint8_t length_bytes[8];
        for (std::size_t i = 0; i < 8U; ++i) {
            length_bytes[7U - i] =
                static_cast<std::uint8_t>((bit_length >> (i * 8U)) & 0xffU);
        }
        update(length_bytes, sizeof(length_bytes));

        std::array<std::uint8_t, kSha256DigestSize> result{};
        for (std::size_t i = 0; i < 8U; ++i) {
            result[i * 4U] =
                static_cast<std::uint8_t>((state_[i] >> 24U) & 0xffU);
            result[i * 4U + 1U] =
                static_cast<std::uint8_t>((state_[i] >> 16U) & 0xffU);
            result[i * 4U + 2U] =
                static_cast<std::uint8_t>((state_[i] >> 8U) & 0xffU);
            result[i * 4U + 3U] =
                static_cast<std::uint8_t>(state_[i] & 0xffU);
        }
        return result;
    }

private:
    static constexpr std::uint32_t kRoundConstants[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    void transform(const std::uint8_t* block) {
        std::uint32_t words[64] = {};
        for (std::size_t i = 0; i < 16U; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4U]) << 24U) |
                       (static_cast<std::uint32_t>(block[i * 4U + 1U]) << 16U) |
                       (static_cast<std::uint32_t>(block[i * 4U + 2U]) << 8U) |
                       static_cast<std::uint32_t>(block[i * 4U + 3U]);
        }
        for (std::size_t i = 16U; i < 64U; ++i) {
            const std::uint32_t s0 =
                rotateRight(words[i - 15U], 7U) ^
                rotateRight(words[i - 15U], 18U) ^
                (words[i - 15U] >> 3U);
            const std::uint32_t s1 =
                rotateRight(words[i - 2U], 17U) ^
                rotateRight(words[i - 2U], 19U) ^
                (words[i - 2U] >> 10U);
            words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64U; ++i) {
            const std::uint32_t sum1 =
                rotateRight(e, 6U) ^ rotateRight(e, 11U) ^
                rotateRight(e, 25U);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sum1 + choose + kRoundConstants[i] + words[i];
            const std::uint32_t sum0 =
                rotateRight(a, 2U) ^ rotateRight(a, 13U) ^
                rotateRight(a, 22U);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sum0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::uint32_t state_[8] = {};
    std::uint8_t buffer_[64] = {};
    std::size_t buffer_length_ = 0;
    std::uint64_t total_length_ = 0;
};

std::array<std::uint8_t, kSha256DigestSize> sha256(
    const std::uint8_t* data, std::size_t length) {
    Sha256 hash;
    hash.update(data, length);
    return hash.finish();
}

void writeUint16(std::uint8_t* out, std::uint16_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    out[1] = static_cast<std::uint8_t>(value & 0xffU);
}

void writeUint32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    out[1] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    out[2] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    out[3] = static_cast<std::uint8_t>(value & 0xffU);
}

void writeUint64(std::uint8_t* out, std::uint64_t value) {
    for (std::size_t i = 0; i < 8U; ++i) {
        out[7U - i] =
            static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU);
    }
}

std::uint16_t readUint16(const std::uint8_t* in) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(in[0]) << 8U) |
        static_cast<std::uint16_t>(in[1]));
}

std::uint32_t readUint32(const std::uint8_t* in) {
    return (static_cast<std::uint32_t>(in[0]) << 24U) |
           (static_cast<std::uint32_t>(in[1]) << 16U) |
           (static_cast<std::uint32_t>(in[2]) << 8U) |
           static_cast<std::uint32_t>(in[3]);
}

std::uint64_t readUint64(const std::uint8_t* in) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(in[i]);
    }
    return value;
}

KeyIdentifier readKeyIdentifier(const std::uint8_t* in) {
    KeyIdentifier value = 0;
    for (std::size_t i = 0; i < 6U; ++i) {
        value = (value << 8U) | static_cast<KeyIdentifier>(in[i]);
    }
    return value;
}

void writeKeyIdentifier(std::uint8_t* out, KeyIdentifier value) {
    for (std::size_t i = 0; i < 6U; ++i) {
        out[5U - i] =
            static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU);
    }
}

bool checkedAdd(std::uint64_t base, std::uint64_t increment,
                std::uint64_t& result) {
    if (increment > std::numeric_limits<std::uint64_t>::max() - base) {
        result = std::numeric_limits<std::uint64_t>::max();
        return false;
    }
    result = base + increment;
    return true;
}

struct ReceiveWindow {
    bool initialized = false;
    bool require_handshake = false;
    bool exhausted = false;
    std::uint64_t highest = 0;
    std::uint64_t seen = 0;
};

struct KeyRecord {
    KeyMaterial material;
};

struct PendingChallenge {
    KeyIdentifier key_id = 0;
    std::uint32_t cookie = 0;
    std::uint64_t issued_ms = 0;
    std::uint64_t deadline_ms = 0;
    Bytes message;
};

struct PeerState {
    bool authentication_required = true;
    bool authentication_revoked = false;
    std::map<KeyIdentifier, KeyRecord> keys;
    std::map<KeyIdentifier, ReceiveWindow> receive;
    std::map<KeyIdentifier, SequenceNumber> outgoing;
    std::map<std::uint32_t, PendingChallenge> pending;
    std::map<std::uint32_t, std::uint64_t> consumed_cookies;
    std::optional<KeyIdentifier> send_key;
};

enum class SequenceCheck {
    Accept,
    Replay,
    Rollback,
    Wrap,
    HandshakeRequired,
};

SequenceCheck checkSequence(ReceiveWindow& window,
                            const SequenceNumber& incoming,
                            std::uint32_t replay_window,
                            bool challenge_on_epoch_change) {
    if (window.require_handshake) {
        return SequenceCheck::HandshakeRequired;
    }

    const std::uint64_t value = incoming.toUint64();
    if (window.exhausted || window.highest ==
                                std::numeric_limits<std::uint64_t>::max()) {
        if (value == window.highest && window.initialized) {
            return SequenceCheck::Replay;
        }
        return SequenceCheck::Wrap;
    }

    if (!window.initialized) {
        window.initialized = true;
        window.highest = value;
        window.seen = 1U;
        window.exhausted =
            value == std::numeric_limits<std::uint64_t>::max();
        return SequenceCheck::Accept;
    }

    const SequenceNumber highest =
        SequenceNumber::fromUint64(window.highest);
    if (incoming.restart_epoch > highest.restart_epoch &&
        challenge_on_epoch_change) {
        return SequenceCheck::HandshakeRequired;
    }

    if (value > window.highest) {
        const std::uint64_t delta = value - window.highest;
        if (delta >= 64U) {
            window.seen = 1U;
        } else {
            window.seen = (window.seen << delta) | 1U;
        }
        window.highest = value;
        window.exhausted =
            value == std::numeric_limits<std::uint64_t>::max();
        return SequenceCheck::Accept;
    }

    const std::uint64_t delta = window.highest - value;
    if (incoming.restart_epoch < highest.restart_epoch) {
        return SequenceCheck::Rollback;
    }
    if (delta >= replay_window) {
        return SequenceCheck::Replay;
    }
    if ((window.seen & (1ULL << delta)) != 0U) {
        return SequenceCheck::Replay;
    }
    window.seen |= (1ULL << delta);
    return SequenceCheck::Accept;
}

void rememberAuthenticatedCandidate(ReceiveWindow& window,
                                    std::uint64_t value) {
    if (!window.initialized) {
        window.initialized = true;
        window.highest = value;
        window.seen = 1U;
        window.exhausted =
            value == std::numeric_limits<std::uint64_t>::max();
        return;
    }
    if (value > window.highest) {
        const std::uint64_t delta = value - window.highest;
        if (delta >= 64U) {
            window.seen = 1U;
        } else {
            window.seen = (window.seen << delta) | 1U;
        }
        window.highest = value;
        window.exhausted =
            value == std::numeric_limits<std::uint64_t>::max();
    } else {
        const std::uint64_t delta = window.highest - value;
        if (delta < 64U) {
            window.seen |= (1ULL << delta);
        }
    }
}

}  // namespace

const char* toString(AuthError error) noexcept {
    switch (error) {
        case AuthError::None: return "none";
        case AuthError::InvalidArgument: return "invalid argument";
        case AuthError::MalformedMessage: return "malformed message";
        case AuthError::InvalidVersion: return "invalid RSVP version";
        case AuthError::InvalidMessageLength: return "invalid message length";
        case AuthError::MalformedObject: return "malformed object";
        case AuthError::UnknownObject: return "unknown object";
        case AuthError::MissingIntegrity: return "missing INTEGRITY object";
        case AuthError::DuplicateIntegrity:
            return "more than one INTEGRITY object";
        case AuthError::InvalidIntegrity: return "invalid INTEGRITY object";
        case AuthError::MissingChallenge: return "missing CHALLENGE object";
        case AuthError::DuplicateChallenge:
            return "more than one CHALLENGE object";
        case AuthError::InvalidChallenge: return "invalid CHALLENGE object";
        case AuthError::UnknownKey: return "unknown key identifier";
        case AuthError::DuplicateKey: return "duplicate key identifier";
        case AuthError::KeyRevoked: return "revoked key";
        case AuthError::KeyNotYetValid: return "key not yet valid";
        case AuthError::KeyExpired: return "key outside receive window";
        case AuthError::AuthenticationRequired:
            return "authentication required";
        case AuthError::AuthenticationRevoked:
            return "authentication revoked";
        case AuthError::DigestMismatch: return "message digest mismatch";
        case AuthError::Replay: return "sequence replay";
        case AuthError::SequenceRollback: return "sequence rollback";
        case AuthError::SequenceWrap: return "64-bit sequence wrap";
        case AuthError::SequenceExhausted: return "sequence exhausted";
        case AuthError::HandshakeRequired: return "integrity handshake required";
        case AuthError::ChallengeUnknown: return "unknown challenge cookie";
        case AuthError::ChallengeExpired: return "expired challenge cookie";
        case AuthError::ChallengeReplayed:
            return "challenge cookie already consumed";
        case AuthError::ChallengeMismatch:
            return "challenge cookie or key mismatch";
        case AuthError::InvalidResponse: return "invalid INTEGRITY response";
        case AuthError::UnexpectedMessageType:
            return "unexpected message type";
        case AuthError::PendingChallengeLimit:
            return "pending challenge limit reached";
    }
    return "unknown authentication error";
}

const char* toString(MessageType type) noexcept {
    switch (type) {
        case MessageType::Path: return "Path";
        case MessageType::Resv: return "Resv";
        case MessageType::ResvError: return "ResvError";
        case MessageType::ResvTear: return "ResvTear";
        case MessageType::ResvConfirm: return "ResvConfirm";
        case MessageType::Bundle:
            return "Bundle/IntegrityResponseLegacy (12)";
        case MessageType::IntegrityChallenge: return "IntegrityChallenge";
        case MessageType::IntegrityResponse: return "IntegrityResponse";
    }
    return "Unknown";
}

SequenceNumber SequenceNumber::fromUint64(std::uint64_t value) noexcept {
    SequenceNumber result;
    result.restart_epoch =
        static_cast<std::uint32_t>((value >> 32U) & 0xffffffffU);
    result.message_counter = static_cast<std::uint32_t>(value & 0xffffffffU);
    return result;
}

SequenceNumber SequenceNumber::fromParts(std::uint32_t epoch,
                                         std::uint32_t counter) noexcept {
    SequenceNumber result;
    result.restart_epoch = epoch;
    result.message_counter = counter;
    return result;
}

std::uint64_t SequenceNumber::toUint64() const noexcept {
    return (static_cast<std::uint64_t>(restart_epoch) << 32U) |
           static_cast<std::uint64_t>(message_counter);
}

bool operator==(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return lhs.restart_epoch == rhs.restart_epoch &&
           lhs.message_counter == rhs.message_counter;
}

bool operator!=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return !(lhs == rhs);
}

bool operator<(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return lhs.toUint64() < rhs.toUint64();
}

bool operator<=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return lhs.toUint64() <= rhs.toUint64();
}

bool operator>(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return lhs.toUint64() > rhs.toUint64();
}

bool operator>=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept {
    return lhs.toUint64() >= rhs.toUint64();
}

std::array<std::uint8_t, kSha256DigestSize> hmacSha256(
    const std::uint8_t* key, std::size_t key_length,
    const std::uint8_t* data, std::size_t data_length) noexcept {
    std::uint8_t normalized_key[64] = {};
    if (key_length > 64U) {
        const auto hashed = sha256(key, key_length);
        std::memcpy(normalized_key, hashed.data(), hashed.size());
    } else if (key_length != 0U && key != nullptr) {
        std::memcpy(normalized_key, key, key_length);
    }

    std::uint8_t inner_pad[64];
    std::uint8_t outer_pad[64];
    for (std::size_t i = 0; i < 64U; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cU);
    }

    Sha256 inner;
    inner.update(inner_pad, sizeof(inner_pad));
    inner.update(data, data_length);
    const auto inner_digest = inner.finish();

    Sha256 outer;
    outer.update(outer_pad, sizeof(outer_pad));
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finish();
}

std::array<std::uint8_t, kSha256DigestSize> sha256Digest(
    const std::uint8_t* data, std::size_t length) noexcept {
    return sha256(data, length);
}

std::array<std::uint8_t, kSha256DigestSize> hmacSha256(
    const Bytes& key, const Bytes& data) noexcept {
    return hmacSha256(key.data(), key.size(), data.data(), data.size());
}

bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept {
    if (length == 0U) {
        return true;
    }
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference | (lhs[i] ^ rhs[i]));
    }
    return difference == 0U;
}

bool constantTimeEqual(
    const std::array<std::uint8_t, kSha256DigestSize>& lhs,
    const std::array<std::uint8_t, kSha256DigestSize>& rhs) noexcept {
    return constantTimeEqual(lhs.data(), rhs.data(), lhs.size());
}

bool MessageCodec::encode(MessageType type,
                          const std::vector<RsvpObject>& objects,
                          Bytes& output, AuthError& error,
                          std::uint8_t send_ttl,
                          std::uint8_t common_flags) {
    output.clear();
    error = AuthError::None;
    if (common_flags != 0U ||
        static_cast<std::uint8_t>(type) == 0U) {
        error = AuthError::InvalidArgument;
        return false;
    }

    std::size_t total = kRsvpCommonHeaderSize;
    for (const auto& object : objects) {
        if (object.value.size() > 65531U ||
            ((object.value.size() + 4U) % 4U) != 0U) {
            error = AuthError::MalformedObject;
            return false;
        }
        if (total > 65535U - (object.value.size() + 4U)) {
            error = AuthError::InvalidMessageLength;
            return false;
        }
        total += object.value.size() + 4U;
    }

    output.reserve(total);
    output.push_back(
        static_cast<std::uint8_t>(1U << 4U));
    output.push_back(static_cast<std::uint8_t>(type));
    output.push_back(0U);
    output.push_back(0U);
    output.push_back(send_ttl);
    output.push_back(0U);
    output.push_back(static_cast<std::uint8_t>((total >> 8U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>(total & 0xffU));

    for (const auto& object : objects) {
        const std::uint16_t object_length =
            static_cast<std::uint16_t>(object.value.size() + 4U);
        output.push_back(
            static_cast<std::uint8_t>((object_length >> 8U) & 0xffU));
        output.push_back(static_cast<std::uint8_t>(object_length & 0xffU));
        output.push_back(object.class_num);
        output.push_back(object.c_type);
        output.insert(output.end(), object.value.begin(), object.value.end());
    }
    return true;
}

bool MessageCodec::decode(const Bytes& message, DecodedMessage& decoded,
                          AuthError& error) {
    return decodeInternal(message, decoded, error);
}

bool MessageCodec::decodeInternal(const Bytes& message,
                                  DecodedMessage& decoded,
                                  AuthError& error) {
    decoded = DecodedMessage{};
    error = AuthError::None;
    if (message.size() < kRsvpCommonHeaderSize) {
        error = AuthError::MalformedMessage;
        return false;
    }

    const std::uint8_t first = message[0];
    decoded.version = static_cast<std::uint8_t>((first >> 4U) & 0x0fU);
    decoded.common_flags = static_cast<std::uint8_t>(first & 0x0fU);
    decoded.type = static_cast<MessageType>(message[1]);
    decoded.checksum = readUint16(message.data() + 2U);
    decoded.send_ttl = message[4];
    decoded.reserved = message[5];
    decoded.length = readUint16(message.data() + 6U);

    if (decoded.version != 1U) {
        error = AuthError::InvalidVersion;
        return false;
    }
    if (decoded.common_flags != 0U || decoded.reserved != 0U ||
        static_cast<std::uint8_t>(decoded.type) == 0U) {
        error = AuthError::MalformedMessage;
        return false;
    }
    if (decoded.length != message.size() ||
        decoded.length < kRsvpCommonHeaderSize ||
        (decoded.length % 4U) != 0U) {
        error = AuthError::InvalidMessageLength;
        return false;
    }

    std::size_t offset = kRsvpCommonHeaderSize;
    bool saw_integrity = false;
    bool saw_challenge = false;
    while (offset < message.size()) {
        if (message.size() - offset < 4U) {
            error = AuthError::MalformedObject;
            return false;
        }
        const std::uint16_t object_length =
            readUint16(message.data() + offset);
        if (object_length < 4U || (object_length % 4U) != 0U ||
            object_length > message.size() - offset) {
            error = AuthError::MalformedObject;
            return false;
        }

        const std::uint8_t class_num = message[offset + 2U];
        const std::uint8_t c_type = message[offset + 3U];
        if (class_num == kIntegrityClassNumber && c_type == kIntegrityCType) {
            if (object_length != kIntegrityObjectSize) {
                error = AuthError::InvalidIntegrity;
                return false;
            }
            if (saw_integrity) {
                error = AuthError::DuplicateIntegrity;
                return false;
            }
            if (message[offset + 5U] != 0U ||
                (message[offset + 4U] & 0xfeU) != 0U) {
                error = AuthError::InvalidIntegrity;
                return false;
            }
            ParsedIntegrity parsed;
            parsed.object_offset = offset;
            parsed.object.flags = message[offset + 4U];
            parsed.object.key_id =
                readKeyIdentifier(message.data() + offset + 6U);
            parsed.object.sequence = SequenceNumber::fromUint64(
                readUint64(message.data() + offset + 12U));
            parsed.digest_offset = offset + 20U;
            std::memcpy(parsed.object.digest.data(),
                        message.data() + parsed.digest_offset,
                        parsed.object.digest.size());
            decoded.integrity.push_back(parsed);
            saw_integrity = true;
        } else if (class_num == kChallengeClassNumber &&
                   c_type == kChallengeCType) {
            if (object_length != kChallengeObjectSize) {
                error = AuthError::InvalidChallenge;
                return false;
            }
            if (saw_challenge) {
                error = AuthError::DuplicateChallenge;
                return false;
            }
            if (readUint16(message.data() + offset + 4U) != 0U) {
                error = AuthError::InvalidChallenge;
                return false;
            }
            ParsedChallenge parsed;
            parsed.object_offset = offset;
            parsed.object.reserved = 0U;
            parsed.object.key_id =
                readKeyIdentifier(message.data() + offset + 6U);
            parsed.object.cookie = readUint32(message.data() + offset + 12U);
            decoded.challenge.push_back(parsed);
            saw_challenge = true;
        } else if (class_num == kIntegrityClassNumber ||
                   class_num == kChallengeClassNumber) {
            error = (class_num == kIntegrityClassNumber)
                        ? AuthError::InvalidIntegrity
                        : AuthError::InvalidChallenge;
            return false;
        }

        ++decoded.object_count;
        offset += object_length;
    }
    if (offset != message.size()) {
        error = AuthError::MalformedObject;
        return false;
    }
    return true;
}

Bytes MessageCodec::makeIntegrityObject(const IntegrityObject& integrity) {
    Bytes object(kIntegrityObjectSize, 0U);
    writeUint16(object.data(), static_cast<std::uint16_t>(kIntegrityObjectSize));
    object[2] = kIntegrityClassNumber;
    object[3] = kIntegrityCType;
    object[4] = integrity.flags;
    object[5] = 0U;
    writeKeyIdentifier(object.data() + 6U, integrity.key_id);
    writeUint64(object.data() + 12U, integrity.sequence.toUint64());
    std::memcpy(object.data() + 20U, integrity.digest.data(),
                integrity.digest.size());
    return object;
}

Bytes MessageCodec::makeChallengeObject(const ChallengeObject& challenge) {
    Bytes object(kChallengeObjectSize, 0U);
    writeUint16(object.data(), static_cast<std::uint16_t>(kChallengeObjectSize));
    object[2] = kChallengeClassNumber;
    object[3] = kChallengeCType;
    writeUint16(object.data() + 4U, challenge.reserved);
    writeKeyIdentifier(object.data() + 6U, challenge.key_id);
    writeUint32(object.data() + 12U, challenge.cookie);
    return object;
}

bool MessageCodec::appendAndSign(Bytes& message,
                                 const IntegrityObject& integrity,
                                 const Bytes& key,
                                 AuthError& error) {
    return insertAndSign(message, message.size(), integrity, key, error);
}

bool MessageCodec::insertAndSign(Bytes& message, std::size_t object_offset,
                                 const IntegrityObject& integrity,
                                 const Bytes& key, AuthError& error) {
    error = AuthError::None;
    if (key.empty()) {
        error = AuthError::InvalidArgument;
        return false;
    }
    if (integrity.key_id > kMaxKeyIdentifier ||
        (integrity.flags & 0xfeU) != 0U ||
        object_offset < kRsvpCommonHeaderSize ||
        object_offset > message.size() ||
        (object_offset != kRsvpCommonHeaderSize &&
         object_offset != message.size())) {
        error = AuthError::InvalidArgument;
        return false;
    }
    if (message.size() < kRsvpCommonHeaderSize ||
        message.size() > 65535U - kIntegrityObjectSize ||
        readUint16(message.data() + 6U) != message.size()) {
        error = AuthError::InvalidMessageLength;
        return false;
    }

    DecodedMessage decoded;
    AuthError decode_error = AuthError::None;
    if (!decodeInternal(message, decoded, decode_error) ||
        !decoded.integrity.empty()) {
        error = !decoded.integrity.empty() ? AuthError::DuplicateIntegrity
                                           : decode_error;
        return false;
    }

    IntegrityObject object = integrity;
    object.digest.fill(0U);
    const Bytes object_bytes = makeIntegrityObject(object);
    message.insert(message.begin() + static_cast<std::ptrdiff_t>(object_offset),
                   object_bytes.begin(), object_bytes.end());
    const std::uint16_t new_length =
        static_cast<std::uint16_t>(message.size());
    writeUint16(message.data() + 6U, new_length);

    const auto digest = hmacSha256(key.data(), key.size(), message.data(),
                                   message.size());
    std::memcpy(message.data() + object_offset + 20U,
                digest.data(), digest.size());
    return true;
}

bool MessageCodec::verifyIntegrity(const Bytes& message,
                                   const ParsedIntegrity& parsed,
                                   const Bytes& key,
                                   AuthError& error) {
    error = AuthError::None;
    if (key.empty() || parsed.digest_offset <
                           kRsvpCommonHeaderSize + 20U ||
        parsed.digest_offset + kSha256DigestSize > message.size() ||
        parsed.object_offset + kIntegrityObjectSize > message.size()) {
        error = AuthError::InvalidIntegrity;
        return false;
    }

    Bytes zeroed = message;
    std::memset(zeroed.data() + parsed.digest_offset, 0, kSha256DigestSize);
    const auto digest = hmacSha256(key.data(), key.size(), zeroed.data(),
                                   zeroed.size());
    if (!constantTimeEqual(digest.data(),
                           message.data() + parsed.digest_offset,
                           digest.size())) {
        error = AuthError::DigestMismatch;
        return false;
    }
    return true;
}

struct SessionManager::Impl {
    explicit Impl(SessionConfig config)
        : config_(std::move(config)),
          restart_epoch_(config_.initial_restart_epoch) {
        std::uint64_t seed =
            static_cast<std::uint64_t>(
                std::chrono::high_resolution_clock::now()
                    .time_since_epoch()
                    .count());
        seed ^= reinterpret_cast<std::uintptr_t>(this);
        try {
            std::random_device random;
            for (std::size_t i = 0; i < cookie_secret_.size(); i += 4U) {
                const std::uint32_t value = random();
                cookie_secret_[i] =
                    static_cast<std::uint8_t>((value >> 24U) & 0xffU);
                cookie_secret_[i + 1U] =
                    static_cast<std::uint8_t>((value >> 16U) & 0xffU);
                cookie_secret_[i + 2U] =
                    static_cast<std::uint8_t>((value >> 8U) & 0xffU);
                cookie_secret_[i + 3U] =
                    static_cast<std::uint8_t>(value & 0xffU);
            }
        } catch (...) {
            seed = mixSeed(seed);
            for (std::size_t i = 0; i < cookie_secret_.size(); ++i) {
                cookie_secret_[i] =
                    static_cast<std::uint8_t>((seed >> ((i % 8U) * 8U)) &
                                              0xffU);
            }
        }
        seed ^= mixSeed(seed ^ 0x9e3779b97f4a7c15ULL);
        for (std::size_t i = 0; i < cookie_secret_.size(); ++i) {
            cookie_secret_[i] ^=
                static_cast<std::uint8_t>((seed >> ((i % 8U) * 8U)) & 0xffU);
        }
        cookie_counter_ = seed;
    }

    static std::uint64_t mixSeed(std::uint64_t value) {
        value += 0x9e3779b97f4a7c15ULL;
        value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31U);
    }

    PeerState& ensurePeer(const std::string& peer_name) {
        auto found = peers_.find(peer_name);
        if (found != peers_.end()) {
            return found->second;
        }
        PeerState created;
        created.authentication_required = config_.require_authentication;
        return peers_.emplace(peer_name, std::move(created)).first->second;
    }

    static bool keyReceiveValid(const KeyRecord& key, std::uint64_t now_ms) {
        return !key.material.revoked && now_ms >= key.material.valid_from_ms &&
               now_ms <= key.material.valid_until_ms;
    }

    static bool keySendValid(const KeyRecord& key, std::uint64_t now_ms) {
        return !key.material.revoked && key.material.can_send &&
               now_ms >= key.material.valid_from_ms &&
               now_ms <= key.material.valid_until_ms;
    }

    static bool validateMaterial(const KeyMaterial& key, AuthError& error) {
        if (key.key_id > kMaxKeyIdentifier || key.secret.empty() ||
            key.valid_from_ms > key.valid_until_ms) {
            error = AuthError::InvalidArgument;
            return false;
        }
        error = AuthError::None;
        return true;
    }

    bool installKey(const std::string& peer_name, const KeyMaterial& material,
                    AuthError& error) {
        if (!validateMaterial(material, error)) {
            return false;
        }
        PeerState& peer = ensurePeer(peer_name);
        if (peer.keys.find(material.key_id) != peer.keys.end()) {
            error = AuthError::DuplicateKey;
            return false;
        }
        KeyRecord record;
        record.material = material;
        if (record.material.revoked) {
            record.material.can_send = false;
        }
        if (record.material.can_send) {
            if (peer.send_key.has_value()) {
                auto old = peer.keys.find(*peer.send_key);
                if (old != peer.keys.end()) {
                    old->second.material.can_send = false;
                }
            }
            peer.send_key = record.material.key_id;
        }
        peer.keys.emplace(record.material.key_id, std::move(record));
        error = AuthError::None;
        return true;
    }

    bool nextSequence(const std::string& peer_name, KeyIdentifier key_id,
                      std::uint64_t now_ms, SequenceNumber& sequence,
                      AuthError& error) {
        PeerState& peer = ensurePeer(peer_name);
        auto key = peer.keys.find(key_id);
        if (key == peer.keys.end()) {
            error = AuthError::UnknownKey;
            return false;
        }
        if (key->second.material.revoked) {
            error = AuthError::KeyRevoked;
            return false;
        }
        if (now_ms < key->second.material.valid_from_ms) {
            error = AuthError::KeyNotYetValid;
            return false;
        }
        if (now_ms > key->second.material.valid_until_ms) {
            error = AuthError::KeyExpired;
            return false;
        }
        if (!key->second.material.can_send) {
            error = AuthError::InvalidArgument;
            return false;
        }

        auto outgoing = peer.outgoing.find(key_id);
        if (outgoing == peer.outgoing.end()) {
            sequence = SequenceNumber::fromParts(
                restart_epoch_, config_.initial_message_counter);
            peer.outgoing.emplace(key_id, sequence);
            error = AuthError::None;
            return true;
        }

        if (outgoing->second.message_counter ==
            std::numeric_limits<std::uint32_t>::max()) {
            error = AuthError::SequenceExhausted;
            return false;
        }
        ++outgoing->second.message_counter;
        sequence = outgoing->second;
        error = AuthError::None;
        return true;
    }

    std::uint32_t generateCookie(const std::string& peer_name,
                                 KeyIdentifier key_id,
                                 std::uint64_t now_ms) {
        std::uint8_t input[24] = {};
        writeUint64(input, cookie_counter_++);
        writeUint64(input + 8U, now_ms);
        writeKeyIdentifier(input + 16U, key_id);
        const auto digest = hmacSha256(cookie_secret_.data(),
                                       cookie_secret_.size(), input,
                                       sizeof(input));
        (void)peer_name;
        return readUint32(digest.data());
    }

    void cleanupPeer(PeerState& peer, std::uint64_t now_ms) {
        for (auto it = peer.pending.begin(); it != peer.pending.end();) {
            if (now_ms > it->second.deadline_ms) {
                peer.consumed_cookies[it->first] = it->second.deadline_ms;
                it = peer.pending.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = peer.consumed_cookies.begin();
             it != peer.consumed_cookies.end();) {
            if (now_ms > it->second) {
                it = peer.consumed_cookies.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::optional<ChallengeTicket> issueChallenge(
        const std::string& peer_name, KeyIdentifier key_id,
        std::uint64_t now_ms, AuthError* error) {
        AuthError local_error = AuthError::None;
        auto fail = [&](AuthError value) {
            if (error != nullptr) {
                *error = value;
            }
            return std::optional<ChallengeTicket>{};
        };

        PeerState& peer = ensurePeer(peer_name);
        if (peer.authentication_revoked) {
            return fail(AuthError::AuthenticationRevoked);
        }
        auto key = peer.keys.find(key_id);
        if (key == peer.keys.end()) {
            return fail(AuthError::UnknownKey);
        }
        if (key->second.material.revoked) {
            return fail(AuthError::KeyRevoked);
        }
        if (now_ms < key->second.material.valid_from_ms) {
            return fail(AuthError::KeyNotYetValid);
        }
        if (now_ms > key->second.material.valid_until_ms) {
            return fail(AuthError::KeyExpired);
        }

        cleanupPeer(peer, now_ms);
        for (const auto& entry : peer.pending) {
            if (entry.second.key_id == key_id) {
                ChallengeTicket ticket;
                ticket.message = entry.second.message;
                ticket.key_id = key_id;
                ticket.cookie = entry.first;
                if (error != nullptr) {
                    *error = AuthError::None;
                }
                return ticket;
            }
        }

        if (peer.pending.size() >= 32U) {
            return fail(AuthError::PendingChallengeLimit);
        }

        std::uint32_t cookie = 0;
        bool unique = false;
        for (std::size_t attempt = 0; attempt < 128U; ++attempt) {
            cookie = generateCookie(peer_name, key_id, now_ms);
            if (peer.pending.find(cookie) == peer.pending.end() &&
                peer.consumed_cookies.find(cookie) ==
                    peer.consumed_cookies.end()) {
                unique = true;
                break;
            }
        }
        if (!unique) {
            return fail(AuthError::InvalidArgument);
        }

        ChallengeObject challenge;
        challenge.key_id = key_id;
        challenge.cookie = cookie;
        const Bytes full_object = MessageCodec::makeChallengeObject(challenge);
        RsvpObject object;
        object.class_num = kChallengeClassNumber;
        object.c_type = kChallengeCType;
        object.value.assign(full_object.begin() + 4, full_object.end());
        Bytes message;
        if (!MessageCodec::encode(MessageType::IntegrityChallenge,
                                  {object}, message, local_error)) {
            return fail(local_error);
        }

        PendingChallenge pending;
        pending.key_id = key_id;
        pending.cookie = cookie;
        pending.issued_ms = now_ms;
        if (!checkedAdd(now_ms, config_.challenge_timeout_ms,
                        pending.deadline_ms)) {
            pending.deadline_ms = std::numeric_limits<std::uint64_t>::max();
        }
        pending.message = message;
        peer.pending[cookie] = pending;

        ChallengeTicket ticket;
        ticket.message = std::move(message);
        ticket.key_id = key_id;
        ticket.cookie = cookie;
        if (error != nullptr) {
            *error = AuthError::None;
        }
        return ticket;
    }

    void attachChallenge(VerifyResult& result, const std::string& peer_name,
                         KeyIdentifier key_id, std::uint64_t now_ms) {
        if (!config_.auto_issue_challenges) {
            return;
        }
        auto ticket = issueChallenge(peer_name, key_id, now_ms, nullptr);
        if (ticket.has_value()) {
            result.challenge_to_send = ticket->message;
        }
    }

    VerifyResult processResponse(const std::string& peer_name,
                                 const Bytes& message,
                                 const DecodedMessage& decoded,
                                 std::uint64_t now_ms) {
        VerifyResult result;
        result.message_type = decoded.type;
        if (decoded.integrity.size() != 1U ||
            decoded.challenge.size() != 1U ||
            decoded.object_count != 2U) {
            result.error = AuthError::InvalidResponse;
            result.detail = toString(result.error);
            return result;
        }

        auto peer_found = peers_.find(peer_name);
        if (peer_found == peers_.end()) {
            result.error = AuthError::UnknownKey;
            result.detail = toString(result.error);
            return result;
        }
        PeerState& peer = peer_found->second;
        if (peer.authentication_revoked) {
            result.error = AuthError::AuthenticationRevoked;
            result.detail = toString(result.error);
            return result;
        }

        const ParsedIntegrity& integrity = decoded.integrity.front();
        const ParsedChallenge& challenge = decoded.challenge.front();
        auto key = peer.keys.find(integrity.object.key_id);
        if (key == peer.keys.end()) {
            result.error = AuthError::UnknownKey;
            result.detail = toString(result.error);
            return result;
        }
        if (key->second.material.revoked) {
            result.error = AuthError::KeyRevoked;
            result.detail = toString(result.error);
            return result;
        }
        if (now_ms < key->second.material.valid_from_ms) {
            result.error = AuthError::KeyNotYetValid;
            result.detail = toString(result.error);
            return result;
        }
        if (now_ms > key->second.material.valid_until_ms) {
            result.error = AuthError::KeyExpired;
            result.detail = toString(result.error);
            return result;
        }

        AuthError verify_error = AuthError::None;
        if (!MessageCodec::verifyIntegrity(message, integrity,
                                           key->second.material.secret,
                                           verify_error)) {
            result.error = verify_error;
            result.detail = toString(result.error);
            return result;
        }

        const std::uint32_t cookie = challenge.object.cookie;
        auto pending = peer.pending.find(cookie);
        if (pending == peer.pending.end()) {
            cleanupPeer(peer, now_ms);
            auto consumed = peer.consumed_cookies.find(cookie);
            result.error = (consumed != peer.consumed_cookies.end())
                               ? AuthError::ChallengeReplayed
                               : AuthError::ChallengeUnknown;
            result.detail = toString(result.error);
            return result;
        }
        if (pending->second.key_id != integrity.object.key_id ||
            challenge.object.key_id != integrity.object.key_id) {
            result.error = AuthError::ChallengeMismatch;
            result.detail = toString(result.error);
            return result;
        }
        if (now_ms > pending->second.deadline_ms) {
            const std::uint64_t deadline = pending->second.deadline_ms;
            peer.consumed_cookies[cookie] = deadline;
            peer.pending.erase(pending);
            result.error = AuthError::ChallengeExpired;
            result.detail = toString(result.error);
            return result;
        }

        const std::uint64_t deadline = pending->second.deadline_ms;
        peer.pending.erase(pending);
        peer.consumed_cookies[cookie] = deadline;

        ReceiveWindow& window = peer.receive[integrity.object.key_id];
        const bool had_window = window.initialized;
        const std::uint64_t old_highest = window.highest;
        const std::uint64_t old_seen = window.seen;
        const std::uint64_t new_highest =
            integrity.object.sequence.toUint64();
        window.initialized = true;
        window.require_handshake = false;
        window.highest = new_highest;
        window.seen = 1U;
        if (had_window && new_highest == old_highest) {
            window.seen = old_seen | 1U;
        } else if (had_window && new_highest > old_highest) {
            const std::uint64_t delta = new_highest - old_highest;
            if (delta < 64U) {
                window.seen = (old_seen << delta) | 1U;
            }
        }
        window.exhausted =
            window.highest == std::numeric_limits<std::uint64_t>::max();

        result.accepted = true;
        result.authenticated = true;
        result.handshake = true;
        result.sequence = integrity.object.sequence;
        result.error = AuthError::None;
        return result;
    }

    VerifyResult processNormal(const std::string& peer_name,
                               const Bytes& message,
                               const DecodedMessage& decoded,
                               std::uint64_t now_ms) {
        VerifyResult result;
        result.message_type = decoded.type;
        if (!decoded.challenge.empty()) {
            result.error = AuthError::InvalidChallenge;
            result.detail = toString(result.error);
            return result;
        }

        auto peer_found = peers_.find(peer_name);
        if (peer_found == peers_.end()) {
            result.error = AuthError::UnknownKey;
            result.detail = toString(result.error);
            return result;
        }
        PeerState& peer = peer_found->second;
        if (peer.authentication_revoked) {
            result.error = AuthError::AuthenticationRevoked;
            result.detail = toString(result.error);
            return result;
        }

        if (decoded.integrity.empty()) {
            if (!peer.authentication_required) {
                result.accepted = true;
                result.authenticated = false;
                result.error = AuthError::None;
                return result;
            }
            result.error = AuthError::MissingIntegrity;
            result.detail = toString(result.error);
            return result;
        }
        if (decoded.integrity.size() != 1U) {
            result.error = AuthError::DuplicateIntegrity;
            result.detail = toString(result.error);
            return result;
        }

        const ParsedIntegrity& integrity = decoded.integrity.front();
        auto key = peer.keys.find(integrity.object.key_id);
        if (key == peer.keys.end()) {
            result.error = AuthError::UnknownKey;
            result.detail = toString(result.error);
            return result;
        }
        if (key->second.material.revoked) {
            result.error = AuthError::KeyRevoked;
            result.detail = toString(result.error);
            return result;
        }
        if (now_ms < key->second.material.valid_from_ms) {
            result.error = AuthError::KeyNotYetValid;
            result.detail = toString(result.error);
            return result;
        }
        if (now_ms > key->second.material.valid_until_ms) {
            result.error = AuthError::KeyExpired;
            result.detail = toString(result.error);
            return result;
        }

        AuthError verify_error = AuthError::None;
        if (!MessageCodec::verifyIntegrity(message, integrity,
                                           key->second.material.secret,
                                           verify_error)) {
            result.error = verify_error;
            result.detail = toString(result.error);
            return result;
        }

        ReceiveWindow& window = peer.receive[integrity.object.key_id];
        const SequenceCheck check =
            checkSequence(window, integrity.object.sequence,
                          config_.replay_window,
                          config_.challenge_on_restart_epoch_change);
        switch (check) {
            case SequenceCheck::Accept:
                result.accepted = true;
                result.authenticated = true;
                result.error = AuthError::None;
                result.sequence = integrity.object.sequence;
                return result;
            case SequenceCheck::HandshakeRequired:
                rememberAuthenticatedCandidate(
                    window, integrity.object.sequence.toUint64());
                window.require_handshake = true;
                attachChallenge(result, peer_name,
                                integrity.object.key_id, now_ms);
                result.error = AuthError::HandshakeRequired;
                result.detail = toString(result.error);
                return result;
            case SequenceCheck::Wrap:
                rememberAuthenticatedCandidate(
                    window, integrity.object.sequence.toUint64());
                window.require_handshake = true;
                attachChallenge(result, peer_name,
                                integrity.object.key_id, now_ms);
                result.error = AuthError::SequenceWrap;
                result.detail = toString(result.error);
                return result;
            case SequenceCheck::Rollback:
                rememberAuthenticatedCandidate(
                    window, integrity.object.sequence.toUint64());
                window.require_handshake = true;
                attachChallenge(result, peer_name,
                                integrity.object.key_id, now_ms);
                result.error = AuthError::SequenceRollback;
                result.detail = toString(result.error);
                return result;
            case SequenceCheck::Replay:
                result.error = AuthError::Replay;
                result.detail = toString(result.error);
                return result;
        }

        result.error = AuthError::InvalidArgument;
        result.detail = toString(result.error);
        return result;
    }

    SessionConfig config_;
    std::uint32_t restart_epoch_ = 1;
    std::map<std::string, PeerState> peers_;
    std::array<std::uint8_t, kSha256DigestSize> cookie_secret_{};
    std::uint64_t cookie_counter_ = 0;
};

SessionManager::SessionManager(SessionConfig config)
    : config_(std::move(config)) {
    if (config_.replay_window == 0U) {
        config_.replay_window = 1U;
    } else if (config_.replay_window > 64U) {
        config_.replay_window = 64U;
    }
    impl_.reset(new Impl(config_));
}

SessionManager::~SessionManager() = default;
SessionManager::SessionManager(SessionManager&&) noexcept = default;
SessionManager& SessionManager::operator=(SessionManager&&) noexcept =
    default;

bool SessionManager::addKey(const std::string& peer, const KeyMaterial& key,
                            std::uint64_t now_ms, AuthError* error) {
    (void)now_ms;
    AuthError local_error = AuthError::None;
    const bool okay = impl_->installKey(peer, key, local_error);
    if (error != nullptr) {
        *error = local_error;
    }
    return okay;
}

bool SessionManager::rotateKey(const std::string& peer,
                               const KeyMaterial& new_key,
                               std::uint64_t now_ms,
                               std::uint64_t overlap_ms,
                               AuthError* error) {
    AuthError local_error = AuthError::None;
    if (!Impl::validateMaterial(new_key, local_error)) {
        if (error != nullptr) {
            *error = local_error;
        }
        return false;
    }
    if (new_key.revoked) {
        if (error != nullptr) {
            *error = AuthError::KeyRevoked;
        }
        return false;
    }

    PeerState& peer_state = impl_->ensurePeer(peer);
    if (peer_state.keys.find(new_key.key_id) != peer_state.keys.end()) {
        if (error != nullptr) {
            *error = AuthError::DuplicateKey;
        }
        return false;
    }

    if (peer_state.send_key.has_value()) {
        auto old = peer_state.keys.find(*peer_state.send_key);
        if (old != peer_state.keys.end()) {
            old->second.material.can_send = false;
            std::uint64_t retire_at = now_ms;
            if (overlap_ms == 0U) {
                if (now_ms != 0U) {
                    retire_at = now_ms - 1U;
                }
            } else if (!checkedAdd(now_ms, overlap_ms, retire_at)) {
                retire_at = std::numeric_limits<std::uint64_t>::max();
            }
            old->second.material.valid_until_ms =
                std::min(old->second.material.valid_until_ms, retire_at);
        }
    }

    KeyMaterial material = new_key;
    material.can_send = true;
    if (!impl_->installKey(peer, material, local_error)) {
        if (error != nullptr) {
            *error = local_error;
        }
        return false;
    }
    if (error != nullptr) {
        *error = AuthError::None;
    }
    return true;
}

bool SessionManager::revokeKey(const std::string& peer, KeyIdentifier key_id,
                               std::uint64_t now_ms) {
    (void)now_ms;
    auto peer_found = impl_->peers_.find(peer);
    if (peer_found == impl_->peers_.end()) {
        return false;
    }
    PeerState& state = peer_found->second;
    auto key = state.keys.find(key_id);
    if (key == state.keys.end()) {
        return false;
    }
    key->second.material.revoked = true;
    key->second.material.can_send = false;
    if (state.send_key.has_value() && *state.send_key == key_id) {
        state.send_key.reset();
    }
    for (auto it = state.pending.begin(); it != state.pending.end();) {
        if (it->second.key_id == key_id) {
            it = state.pending.erase(it);
        } else {
            ++it;
        }
    }
    return true;
}

void SessionManager::revokeAuthentication(const std::string& peer) {
    PeerState& state = impl_->ensurePeer(peer);
    state.authentication_required = true;
    state.authentication_revoked = true;
}

void SessionManager::setAuthenticationRequired(const std::string& peer,
                                                bool required) {
    impl_->ensurePeer(peer).authentication_required = required;
}

std::vector<ChallengeTicket> SessionManager::restart(std::uint64_t now_ms,
                                                     AuthError* error) {
    std::vector<ChallengeTicket> tickets;
    if (impl_->restart_epoch_ ==
        std::numeric_limits<std::uint32_t>::max()) {
        if (error != nullptr) {
            *error = AuthError::SequenceExhausted;
        }
        return tickets;
    }
    ++impl_->restart_epoch_;

    AuthError issue_error = AuthError::None;
    for (auto& peer_entry : impl_->peers_) {
        PeerState& peer = peer_entry.second;
        peer.pending.clear();
        peer.consumed_cookies.clear();
        peer.receive.clear();
        peer.outgoing.clear();
        for (const auto& key_entry : peer.keys) {
            if (!Impl::keyReceiveValid(key_entry.second, now_ms)) {
                continue;
            }
            ReceiveWindow window;
            window.require_handshake = true;
            peer.receive[key_entry.first] = window;
            if (impl_->config_.auto_issue_challenges) {
                auto ticket = impl_->issueChallenge(
                    peer_entry.first, key_entry.first, now_ms, &issue_error);
                if (ticket.has_value()) {
                    tickets.push_back(*ticket);
                }
            }
        }
    }
    if (error != nullptr) {
        *error = AuthError::None;
    }
    return tickets;
}

std::optional<ChallengeTicket> SessionManager::issueChallenge(
    const std::string& peer, KeyIdentifier key_id, std::uint64_t now_ms,
    AuthError* error) {
    return impl_->issueChallenge(peer, key_id, now_ms, error);
}

BuildResult SessionManager::buildAuthenticatedMessage(
    const std::string& peer, MessageType type,
    const std::vector<RsvpObject>& objects, std::uint64_t now_ms,
    bool handshake_flag, std::uint8_t send_ttl) {
    BuildResult result;
    if (type == MessageType::IntegrityChallenge ||
        type == MessageType::IntegrityResponse ||
        type == MessageType::IntegrityResponseLegacy) {
        result.error = AuthError::UnexpectedMessageType;
        result.detail = toString(result.error);
        return result;
    }
    for (const auto& object : objects) {
        if (object.class_num == kIntegrityClassNumber ||
            object.class_num == kChallengeClassNumber) {
            result.error = AuthError::InvalidArgument;
            result.detail = "protected object supplied by caller";
            return result;
        }
    }

    Bytes base;
    if (!MessageCodec::encode(type, objects, base, result.error, send_ttl)) {
        result.detail = toString(result.error);
        return result;
    }

    PeerState& peer_state = impl_->ensurePeer(peer);
    if (!peer_state.send_key.has_value()) {
        result.error = AuthError::UnknownKey;
        result.detail = toString(result.error);
        return result;
    }
    const KeyIdentifier key_id = *peer_state.send_key;
    auto key = peer_state.keys.find(key_id);
    if (key == peer_state.keys.end()) {
        result.error = AuthError::UnknownKey;
        result.detail = toString(result.error);
        return result;
    }
    if (!Impl::keySendValid(key->second, now_ms)) {
        if (key->second.material.revoked) {
            result.error = AuthError::KeyRevoked;
        } else if (now_ms < key->second.material.valid_from_ms) {
            result.error = AuthError::KeyNotYetValid;
        } else {
            result.error = AuthError::KeyExpired;
        }
        result.detail = toString(result.error);
        return result;
    }

    SequenceNumber sequence;
    if (!impl_->nextSequence(peer, key_id, now_ms, sequence,
                             result.error)) {
        result.detail = toString(result.error);
        return result;
    }

    IntegrityObject integrity;
    integrity.flags = handshake_flag ? kHandshakeFlag : 0U;
    integrity.key_id = key_id;
    integrity.sequence = sequence;
    if (!MessageCodec::appendAndSign(base, integrity,
                                     key->second.material.secret,
                                     result.error)) {
        result.detail = toString(result.error);
        return result;
    }

    result.ok = true;
    result.message = std::move(base);
    result.sequence = sequence;
    result.error = AuthError::None;
    return result;
}

std::optional<ResponseTicket> SessionManager::respondToChallenge(
    const std::string& peer, const Bytes& challenge_message,
    std::uint64_t now_ms, AuthError* error, std::string* detail) {
    AuthError local_error = AuthError::None;
    auto fail = [&](AuthError value, const char* text) {
        if (error != nullptr) {
            *error = value;
        }
        if (detail != nullptr) {
            *detail = text == nullptr ? toString(value) : text;
        }
        return std::optional<ResponseTicket>{};
    };

    DecodedMessage decoded;
    if (!MessageCodec::decode(challenge_message, decoded, local_error)) {
        return fail(local_error, nullptr);
    }
    if (decoded.type != MessageType::IntegrityChallenge ||
        !decoded.integrity.empty() || decoded.challenge.size() != 1U ||
        decoded.object_count != 1U) {
        return fail(AuthError::InvalidChallenge, nullptr);
    }

    auto peer_found = impl_->peers_.find(peer);
    if (peer_found == impl_->peers_.end()) {
        return fail(AuthError::UnknownKey, nullptr);
    }
    PeerState& peer_state = peer_found->second;
    if (peer_state.authentication_revoked) {
        return fail(AuthError::AuthenticationRevoked, nullptr);
    }
    const ChallengeObject challenge = decoded.challenge.front().object;
    auto key = peer_state.keys.find(challenge.key_id);
    if (key == peer_state.keys.end()) {
        return fail(AuthError::UnknownKey, nullptr);
    }
    if (key->second.material.revoked) {
        return fail(AuthError::KeyRevoked, nullptr);
    }
    if (now_ms < key->second.material.valid_from_ms) {
        return fail(AuthError::KeyNotYetValid, nullptr);
    }
    if (now_ms > key->second.material.valid_until_ms) {
        return fail(AuthError::KeyExpired, nullptr);
    }

    const Bytes full_challenge_object =
        MessageCodec::makeChallengeObject(challenge);
    RsvpObject echoed;
    echoed.class_num = kChallengeClassNumber;
    echoed.c_type = kChallengeCType;
    echoed.value.assign(full_challenge_object.begin() + 4,
                        full_challenge_object.end());
    Bytes response;
    if (!MessageCodec::encode(MessageType::IntegrityResponse, {echoed},
                              response, local_error)) {
        return fail(local_error, nullptr);
    }

    SequenceNumber sequence;
    if (!impl_->nextSequence(peer, challenge.key_id, now_ms, sequence,
                             local_error)) {
        return fail(local_error, nullptr);
    }
    IntegrityObject integrity;
    integrity.flags = kHandshakeFlag;
    integrity.key_id = challenge.key_id;
    integrity.sequence = sequence;
    if (!MessageCodec::insertAndSign(response, kRsvpCommonHeaderSize,
                                     integrity,
                                     key->second.material.secret,
                                     local_error)) {
        return fail(local_error, nullptr);
    }

    ResponseTicket ticket;
    ticket.message = std::move(response);
    ticket.key_id = challenge.key_id;
    ticket.sequence = sequence;
    ticket.cookie = challenge.cookie;
    if (error != nullptr) {
        *error = AuthError::None;
    }
    if (detail != nullptr) {
        detail->clear();
    }
    return ticket;
}

VerifyResult SessionManager::process(const std::string& peer,
                                     const Bytes& message,
                                     std::uint64_t now_ms) {
    VerifyResult result;
    DecodedMessage decoded;
    AuthError decode_error = AuthError::None;
    if (!MessageCodec::decode(message, decoded, decode_error)) {
        result.error = decode_error;
        result.detail = toString(result.error);
        result.message_type = decoded.type;
        return result;
    }
    result.message_type = decoded.type;

    if (decoded.type == MessageType::IntegrityChallenge) {
        if (!decoded.integrity.empty() || decoded.challenge.size() != 1U ||
            decoded.object_count != 1U) {
            result.error = AuthError::InvalidChallenge;
            result.detail = toString(result.error);
            return result;
        }
        auto peer_found = impl_->peers_.find(peer);
        if (peer_found == impl_->peers_.end()) {
            result.error = AuthError::UnknownKey;
            result.detail = toString(result.error);
            return result;
        }
        PeerState& peer_state = peer_found->second;
        if (peer_state.authentication_revoked) {
            result.error = AuthError::AuthenticationRevoked;
            result.detail = toString(result.error);
            return result;
        }
        AuthError response_error = AuthError::None;
        std::string response_detail;
        auto response = respondToChallenge(peer, message, now_ms,
                                           &response_error,
                                           &response_detail);
        if (!response.has_value()) {
            result.error = response_error;
            result.detail = std::move(response_detail);
            return result;
        }
        result.accepted = true;
        result.authenticated = false;
        result.handshake = true;
        result.sequence = response->sequence;
        result.response_to_send = response->message;
        result.error = AuthError::None;
        return result;
    }

    if (decoded.type == MessageType::IntegrityResponse ||
        (decoded.type == MessageType::IntegrityResponseLegacy &&
         impl_->config_.allow_legacy_response_type)) {
        return impl_->processResponse(peer, message, decoded, now_ms);
    }
    if (decoded.type == MessageType::IntegrityResponseLegacy) {
        result.error = AuthError::UnexpectedMessageType;
        result.detail = "message type 12 is reserved for Bundle by RFC 3097";
        return result;
    }

    return impl_->processNormal(peer, message, decoded, now_ms);
}

}  // namespace auth
}  // namespace rsvp
