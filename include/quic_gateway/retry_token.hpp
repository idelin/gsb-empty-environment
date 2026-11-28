#ifndef QUIC_GATEWAY_RETRY_TOKEN_HPP
#define QUIC_GATEWAY_RETRY_TOKEN_HPP

#include "quic_gateway/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>

namespace quic_gateway {

struct RetryTokenPolicy {
    std::uint64_t ttl_seconds = 30;
    std::uint64_t max_future_skew_seconds = 5;
};

struct RetryTokenMetadata {
    Endpoint source;
    ConnectionId original_dcid;
    std::uint64_t issued_at = 0;
    std::uint32_t quic_version = 0;
};

enum class RetryTokenStatus {
    Ok,
    InvalidArgument,
    Malformed,
    BadSignature,
    WrongSource,
    Expired,
    NotYetValid,
    VersionMismatch,
    Replayed,
    ReplayCacheFull
};

struct RetryTokenVerification {
    RetryTokenStatus status = RetryTokenStatus::Malformed;
    RetryTokenMetadata metadata{};

    bool ok() const noexcept { return status == RetryTokenStatus::Ok; }
};

class RetryReplayCache {
public:
    explicit RetryReplayCache(std::size_t capacity = 65536);

    enum class InsertResult {
        Inserted,
        Replayed,
        Full
    };

    InsertResult consume(ByteView token, std::uint64_t expires_at,
                         std::uint64_t now);

    std::size_t size() const;
    void clear();

private:
    using Digest = std::array<Byte, 32>;

    void prune_expired(std::uint64_t now) noexcept;

    mutable std::mutex mutex_;
    std::size_t capacity_;
    std::map<Digest, std::uint64_t> seen_;
};

class RetryTokenCodec {
public:
    static constexpr std::size_t kNonceSize = 16;
    static constexpr std::size_t kMacSize = 32;

    explicit RetryTokenCodec(ByteView secret,
                             RetryTokenPolicy policy = {});

    std::vector<Byte> issue(
        const Endpoint& source, const ConnectionId& original_dcid,
        std::uint32_t quic_version, std::uint64_t issued_at,
        ByteView nonce = ByteView{}) const;

    RetryTokenVerification verify(
        ByteView token, const Endpoint& source,
        std::uint32_t expected_quic_version, std::uint64_t now,
        RetryReplayCache& replay_cache) const;

    RetryTokenVerification inspect(ByteView token, const Endpoint& source,
                                   std::uint32_t expected_quic_version,
                                   std::uint64_t now) const noexcept;

    const RetryTokenPolicy& policy() const noexcept { return policy_; }

private:
    std::vector<Byte> secret_;
    RetryTokenPolicy policy_;
};

const char* to_string(RetryTokenStatus status) noexcept;

}  // namespace quic_gateway

#endif
