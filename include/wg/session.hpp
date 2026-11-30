#pragma once

#include "wg/crypto.hpp"
#include "wg/replay.hpp"

#include <limits>

namespace wg {

inline constexpr std::uint64_t REJECT_AFTER_MESSAGES =
    std::numeric_limits<std::uint64_t>::max() - 8192ULL;
inline constexpr std::uint64_t REJECT_AFTER_TIME = 180ULL;

// Full-duplex data plane. Sender and receiver counters are independent, but
// either counter reaching REJECT_AFTER_MESSAGES invalidates and zeroes the
// whole session. now_ms is a monotonic millisecond clock.
class TransportSession {
public:
    static constexpr std::uint64_t kRejectAfterMessages =
        REJECT_AFTER_MESSAGES;
    static constexpr std::uint64_t kRejectAfterTimeMs =
        REJECT_AFTER_TIME * 1000ULL;

    TransportSession(const CryptoSuite& crypto, std::uint32_t local_index,
                     std::uint32_t remote_index, const Key& send_key,
                     const Key& recv_key, std::uint64_t created_ms);
    ~TransportSession();

    TransportSession(const TransportSession&) = delete;
    TransportSession& operator=(const TransportSession&) = delete;

    std::vector<std::uint8_t> encrypt(ByteSpan plaintext,
                                      std::uint64_t now_ms);
    bool decrypt(ByteSpan packet, std::uint64_t now_ms,
                 std::vector<std::uint8_t>& plaintext);

    bool is_valid(std::uint64_t now_ms);
    bool key_material_cleared() const noexcept;
    void clear() noexcept;

    std::uint64_t send_counter() const noexcept { return send_counter_; }
    std::uint64_t receive_counter() const noexcept {
        return receive_counter_;
    }
    std::uint64_t highest_received() const noexcept {
        return window_.highest();
    }

    // Deterministic boundary testing hook. Counters must be below
    // kRejectAfterMessages.
    void set_counters_for_testing(std::uint64_t send,
                                  std::uint64_t receive) noexcept;

private:
    bool usable(std::uint64_t now_ms);

    CryptoSuite crypto_;
    Key send_key_{};
    Key recv_key_{};
    std::uint32_t local_index_ = 0;
    std::uint32_t remote_index_ = 0;
    std::uint64_t created_ms_ = 0;
    std::uint64_t send_counter_ = 0;
    std::uint64_t receive_counter_ = 0;
    ReplayWindow window_;
    bool valid_ = false;
};

}  // namespace wg
