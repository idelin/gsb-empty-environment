#pragma once

#include "wg/cookie.hpp"
#include "wg/noise.hpp"
#include "wg/session.hpp"
#include "wg/tai64n.hpp"

#include <memory>
#include <optional>

namespace wg {

enum class HandshakeStatus {
    Drop,
    CookieReply,
    Accepted
};

struct HandshakeResult {
    HandshakeStatus status = HandshakeStatus::Drop;
    std::vector<std::uint8_t> packet;
    std::unique_ptr<TransportSession> session;
    std::uint32_t local_index = 0;
};

// Stateless MAC1/MAC2 validation, per-static-key TAI64N replay rejection,
// Cookie generation, and responder-side transport key derivation.
// All now_ms values are monotonic milliseconds from one host-wide clock.
class HandshakeResponder {
public:
    HandshakeResponder(const CryptoSuite& crypto, const StaticKeyPair& local,
                       const Key& peer_static_public,
                       const Key& preshared_key, std::uint64_t now_ms,
                       std::uint32_t first_index = 1);

    void set_high_load(bool enabled) noexcept { high_load_ = enabled; }
    bool high_load() const noexcept { return high_load_; }

    HandshakeResult handle_initiation(ByteSpan packet,
                                      const SourceEndpoint& source,
                                      std::uint64_t now_ms);

    Tai64nReplayCache& replay_cache() noexcept { return replay_; }
    CookieChecker& cookie_checker() noexcept { return cookies_; }

private:
    CryptoSuite crypto_;
    StaticKeyPair local_{};
    Key peer_static_{};
    Key preshared_key_{};
    CookieChecker cookies_;
    Tai64nReplayCache replay_;
    std::uint32_t next_index_ = 1;
    bool high_load_ = false;
};

class HandshakeInitiator {
public:
    HandshakeInitiator(const CryptoSuite& crypto, const StaticKeyPair& local,
                       const Key& peer_static_public,
                       const Key& preshared_key);

    std::vector<std::uint8_t> create_initiation(std::uint32_t sender_index,
                                                const Tai64n& timestamp);
    std::vector<std::uint8_t> retransmit_initiation() const;
    std::unique_ptr<TransportSession> handle_response(ByteSpan response,
                                                      std::uint64_t now_ms);
    bool handle_cookie_reply(ByteSpan reply);

    bool pending() const noexcept { return pending_; }
    std::uint32_t sender_index() const noexcept { return sender_index_; }
    bool has_cookie() const noexcept { return cookie_.has_value(); }

private:
    CryptoSuite crypto_;
    StaticKeyPair local_{};
    Key peer_static_{};
    Key preshared_key_{};
    std::unique_ptr<NoiseHandshake> handshake_;
    std::optional<Mac> cookie_;
    Mac sent_mac1_{};
    std::vector<std::uint8_t> last_initiation_;
    std::uint32_t sender_index_ = 0;
    bool pending_ = false;
};

}  // namespace wg
