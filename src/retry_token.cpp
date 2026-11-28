#include "quic_gateway/retry_token.hpp"

#include "quic_gateway/crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace quic_gateway {
namespace {

constexpr std::array<Byte, 4> kTokenMagic{{0x51U, 0x47U, 0x52U, 0x54U}};
constexpr Byte kTokenFormat = 1U;
constexpr std::size_t kMagicOffset = 0;
constexpr std::size_t kFormatOffset = 4;
constexpr std::size_t kFamilyOffset = 5;
constexpr std::size_t kAddressOffset = 6;
constexpr std::size_t kAddressSize = 16;
constexpr std::size_t kPortOffset = 22;
constexpr std::size_t kOriginalDcidLengthOffset = 24;
constexpr std::size_t kOriginalDcidOffset = 25;
constexpr std::size_t kFixedTailSize = 8U + 4U + 16U;
constexpr std::size_t kMinimumTokenSize =
    kOriginalDcidOffset + kFixedTailSize + RetryTokenCodec::kMacSize;
constexpr std::size_t kMaximumTokenSize =
    kOriginalDcidOffset + ConnectionId::kMaxLength + kFixedTailSize +
    RetryTokenCodec::kMacSize;

std::uint16_t read_u16(ByteView bytes, std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8U) |
        static_cast<std::uint16_t>(bytes[offset + 1U]));
}

std::uint32_t read_u32(ByteView bytes, std::size_t offset) noexcept {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3U]);
}

std::uint64_t read_u64(ByteView bytes, std::size_t offset) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        value = (value << 8U) |
                static_cast<std::uint64_t>(bytes[offset + i]);
    }
    return value;
}

void append_u16(std::vector<Byte>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<Byte>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<Byte>(value & 0xffU));
}

void append_u32(std::vector<Byte>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<Byte>((value >> 24U) & 0xffU));
    bytes.push_back(static_cast<Byte>((value >> 16U) & 0xffU));
    bytes.push_back(static_cast<Byte>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<Byte>(value & 0xffU));
}

void append_u64(std::vector<Byte>& bytes, std::uint64_t value) {
    for (std::size_t i = 0; i < 8U; ++i) {
        const std::uint32_t shift = static_cast<std::uint32_t>(56U - i * 8U);
        bytes.push_back(static_cast<Byte>((value >> shift) & 0xffU));
    }
}

std::uint64_t saturating_add(std::uint64_t lhs,
                             std::uint64_t rhs) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return lhs + rhs;
}

std::array<Byte, RetryTokenCodec::kNonceSize> random_nonce() {
    std::array<Byte, RetryTokenCodec::kNonceSize> nonce{};
    std::random_device device;
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<Byte>(device() & 0xffU);
    }
    return nonce;
}

}  // namespace

RetryReplayCache::RetryReplayCache(std::size_t capacity)
    : capacity_(capacity) {}

RetryReplayCache::InsertResult RetryReplayCache::consume(
    ByteView token, std::uint64_t expires_at, std::uint64_t now) {
    const Sha256Digest digest = sha256(token);

    std::lock_guard<std::mutex> lock(mutex_);
    prune_expired(now);

    if (seen_.find(digest) != seen_.end()) {
        return InsertResult::Replayed;
    }
    if (seen_.size() >= capacity_) {
        return InsertResult::Full;
    }

    seen_.emplace(digest, expires_at);
    return InsertResult::Inserted;
}

std::size_t RetryReplayCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seen_.size();
}

void RetryReplayCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    seen_.clear();
}

void RetryReplayCache::prune_expired(std::uint64_t now) noexcept {
    auto entry = seen_.begin();
    while (entry != seen_.end()) {
        if (entry->second < now) {
            entry = seen_.erase(entry);
        } else {
            ++entry;
        }
    }
}

RetryTokenCodec::RetryTokenCodec(ByteView secret,
                                 RetryTokenPolicy policy)
    : secret_(secret.begin(), secret.end()), policy_(policy) {}

std::vector<Byte> RetryTokenCodec::issue(
    const Endpoint& source, const ConnectionId& original_dcid,
    std::uint32_t quic_version, std::uint64_t issued_at,
    ByteView nonce) const {
    if (secret_.empty() || !source.valid() || !original_dcid.valid()) {
        return {};
    }
    if (!nonce.empty() && nonce.size() != kNonceSize) {
        return {};
    }

    std::array<Byte, kNonceSize> generated_nonce{};
    ByteView nonce_bytes = nonce;
    if (nonce_bytes.empty()) {
        generated_nonce = random_nonce();
        nonce_bytes =
            ByteView(generated_nonce.data(), generated_nonce.size());
    }

    std::vector<Byte> token;
    token.reserve(kMaximumTokenSize);
    token.insert(token.end(), kTokenMagic.begin(), kTokenMagic.end());
    token.push_back(kTokenFormat);
    token.push_back(static_cast<Byte>(source.family));
    token.insert(token.end(), source.address.begin(),
                 source.address.begin() +
                     static_cast<std::ptrdiff_t>(kAddressSize));
    append_u16(token, source.port);
    token.push_back(static_cast<Byte>(original_dcid.size()));
    token.insert(token.end(), original_dcid.data(),
                 original_dcid.data() +
                     static_cast<std::ptrdiff_t>(original_dcid.size()));
    append_u64(token, issued_at);
    append_u32(token, quic_version);
    token.insert(token.end(), nonce_bytes.begin(), nonce_bytes.end());

    const Sha256Digest mac = hmac_sha256(
        ByteView(secret_.data(), secret_.size()),
        ByteView(token.data(), token.size()));
    token.insert(token.end(), mac.begin(), mac.end());
    return token;
}

RetryTokenVerification RetryTokenCodec::inspect(
    ByteView token, const Endpoint& source,
    std::uint32_t expected_quic_version, std::uint64_t now) const noexcept {
    RetryTokenVerification verification;
    if (secret_.empty()) {
        verification.status = RetryTokenStatus::InvalidArgument;
        return verification;
    }
    if (token.size() < kMinimumTokenSize ||
        token.size() > kMaximumTokenSize) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    for (std::size_t i = 0; i < kTokenMagic.size(); ++i) {
        if (token[kMagicOffset + i] != kTokenMagic[i]) {
            verification.status = RetryTokenStatus::Malformed;
            return verification;
        }
    }
    if (token[kFormatOffset] != kTokenFormat) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const Byte family = token[kFamilyOffset];
    if (family != static_cast<Byte>(Endpoint::Family::Ipv4) &&
        family != static_cast<Byte>(Endpoint::Family::Ipv6)) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const std::size_t original_dcid_length =
        static_cast<std::size_t>(token[kOriginalDcidLengthOffset]);
    if (original_dcid_length > ConnectionId::kMaxLength) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const std::size_t expected_size =
        kOriginalDcidOffset + original_dcid_length + kFixedTailSize +
        kMacSize;
    if (token.size() != expected_size) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const std::size_t body_size = token.size() - kMacSize;
    const Sha256Digest actual_mac =
        hmac_sha256(ByteView(secret_.data(), secret_.size()),
                    ByteView(token.data(), body_size));
    if (!constant_time_equal(
            ByteView(actual_mac.data(), actual_mac.size()),
            ByteView(token.data() + static_cast<std::ptrdiff_t>(body_size),
                     kMacSize))) {
        verification.status = RetryTokenStatus::BadSignature;
        return verification;
    }

    Endpoint endpoint;
    endpoint.family = static_cast<Endpoint::Family>(family);
    for (std::size_t i = 0; i < kAddressSize; ++i) {
        endpoint.address[i] = token[kAddressOffset + i];
    }
    endpoint.port = read_u16(token, kPortOffset);
    if (!endpoint.valid()) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const std::size_t dcid_start = kOriginalDcidOffset;
    const auto original_dcid = ConnectionId::from_bytes(
        token.subspan(dcid_start, original_dcid_length));
    if (!original_dcid.has_value()) {
        verification.status = RetryTokenStatus::Malformed;
        return verification;
    }

    const std::size_t tail_offset = dcid_start + original_dcid_length;
    const std::uint64_t issued_at = read_u64(token, tail_offset);
    const std::uint32_t quic_version = read_u32(token, tail_offset + 8U);

    verification.metadata.source = endpoint;
    verification.metadata.original_dcid = *original_dcid;
    verification.metadata.issued_at = issued_at;
    verification.metadata.quic_version = quic_version;

    if (source != endpoint) {
        verification.status = RetryTokenStatus::WrongSource;
        return verification;
    }
    if (quic_version != expected_quic_version) {
        verification.status = RetryTokenStatus::VersionMismatch;
        return verification;
    }

    if (issued_at > now) {
        const std::uint64_t future_by = issued_at - now;
        if (future_by > policy_.max_future_skew_seconds) {
            verification.status = RetryTokenStatus::NotYetValid;
            return verification;
        }
    } else if (now - issued_at > policy_.ttl_seconds) {
        verification.status = RetryTokenStatus::Expired;
        return verification;
    }

    verification.status = RetryTokenStatus::Ok;
    return verification;
}

RetryTokenVerification RetryTokenCodec::verify(
    ByteView token, const Endpoint& source,
    std::uint32_t expected_quic_version, std::uint64_t now,
    RetryReplayCache& replay_cache) const {
    RetryTokenVerification verification =
        inspect(token, source, expected_quic_version, now);
    if (!verification.ok()) {
        return verification;
    }

    const std::uint64_t expires_at =
        saturating_add(verification.metadata.issued_at, policy_.ttl_seconds);
    const RetryReplayCache::InsertResult replay_result =
        replay_cache.consume(token, expires_at, now);
    if (replay_result == RetryReplayCache::InsertResult::Replayed) {
        verification.status = RetryTokenStatus::Replayed;
    } else if (replay_result == RetryReplayCache::InsertResult::Full) {
        verification.status = RetryTokenStatus::ReplayCacheFull;
    }
    return verification;
}

const char* to_string(RetryTokenStatus status) noexcept {
    switch (status) {
        case RetryTokenStatus::Ok:
            return "ok";
        case RetryTokenStatus::InvalidArgument:
            return "invalid Retry Token argument";
        case RetryTokenStatus::Malformed:
            return "malformed Retry Token";
        case RetryTokenStatus::BadSignature:
            return "invalid Retry Token signature";
        case RetryTokenStatus::WrongSource:
            return "Retry Token source address mismatch";
        case RetryTokenStatus::Expired:
            return "expired Retry Token";
        case RetryTokenStatus::NotYetValid:
            return "Retry Token timestamp is in the future";
        case RetryTokenStatus::VersionMismatch:
            return "Retry Token QUIC version mismatch";
        case RetryTokenStatus::Replayed:
            return "replayed Retry Token";
        case RetryTokenStatus::ReplayCacheFull:
            return "Retry Token replay cache is full";
    }
    return "unknown Retry Token status";
}

}  // namespace quic_gateway
