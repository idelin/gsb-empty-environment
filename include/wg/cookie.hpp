#pragma once

#include "wg/crypto.hpp"
#include "wg/messages.hpp"

#include <array>
#include <mutex>

namespace wg {

inline constexpr std::uint64_t kCookieRotationMs = 120000;
inline constexpr std::uint64_t kCookieRotationSeconds = 120;

struct SourceEndpoint {
    std::array<std::uint8_t, 16> address{};
    std::uint8_t address_length = 0;
    std::uint16_t port = 0;

    static SourceEndpoint ipv4(const std::array<std::uint8_t, 4>& address,
                               std::uint16_t port) noexcept;
    static SourceEndpoint ipv6(const std::array<std::uint8_t, 16>& address,
                               std::uint16_t port) noexcept;

    std::vector<std::uint8_t> serialize() const;
};

Key derive_mac1_key(const Hash32& hash, const Key& receiver_static_public);
Key derive_cookie_key(const Hash32& hash,
                      const Key& receiver_static_public);

Mac compute_mac1(const Hash32& hash, const Key& receiver_static_public,
                 ByteSpan message_without_mac2);
Mac compute_mac2(const Hash32& hash, const Mac& cookie,
                 ByteSpan message_without_mac2);

bool verify_mac1(const Hash32& hash, const Key& receiver_static_public,
                 ByteSpan packet, std::size_t mac1_offset) noexcept;
bool verify_mac2(const Hash32& hash, const Mac& cookie, ByteSpan packet,
                 std::size_t mac2_offset) noexcept;

class CookieChecker {
public:
    // now_ms is a monotonic millisecond clock chosen by the host.
    CookieChecker(const CryptoSuite& crypto, const Key& local_static_public,
                  std::uint64_t now_ms);
    ~CookieChecker();

    bool verify_mac1(ByteSpan packet, std::size_t mac1_offset) const;
    bool verify_mac2(ByteSpan packet, std::size_t mac2_offset,
                     const SourceEndpoint& source, std::uint64_t now_ms);

    Mac cookie_for(const SourceEndpoint& source, std::uint64_t now_ms);
    std::vector<std::uint8_t> make_cookie_reply(
        const Mac& incoming_mac1, std::uint32_t receiver_index,
        const SourceEndpoint& source, std::uint64_t now_ms);

    std::uint64_t generation() const noexcept { return generation_; }

private:
    void refresh(std::uint64_t now_ms);

    CryptoSuite crypto_;
    Key local_static_public_{};
    Key secret_{};
    std::uint64_t secret_birth_ms_ = 0;
    std::uint64_t generation_ = 0;
    bool initialized_ = false;
    std::mutex mutex_;
};

bool decrypt_cookie_reply(const CryptoSuite& crypto,
                          const Key& responder_static_public,
                          ByteSpan reply, const Mac& sent_mac1,
                          Mac& cookie_out);

}  // namespace wg
