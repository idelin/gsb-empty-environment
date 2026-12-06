#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace mavlink_guard {

inline constexpr std::uint8_t kMavlinkV2Magic = 0xFD;
inline constexpr std::uint8_t kMavlinkIflagSigned = 0x01;
inline constexpr std::size_t kMavlinkV2HeaderSize = 10;
inline constexpr std::size_t kMavlinkV2CrcSize = 2;
inline constexpr std::size_t kMavlinkV2SignatureSize = 13;
inline constexpr std::uint64_t kDefaultMaxFutureTicks = 6'000'000;
inline constexpr std::size_t kSecretKeySize = 32;

using SecretKey = std::array<std::uint8_t, kSecretKeySize>;
using Sha256Digest = std::array<std::uint8_t, 32>;
using Signature = std::array<std::uint8_t, 6>;

enum class Status : std::uint8_t {
    ok = 0,
    null_input,
    bad_magic,
    truncated_header,
    truncated_frame,
    trailing_bytes,
    unsupported_incompat_flags,
    crc_extra_unknown,
    crc_mismatch,
    key_not_configured,
    signature_required,
    signature_mismatch,
    timestamp_replayed,
    timestamp_in_future,
};

const char* status_message(Status status) noexcept;

struct Frame {
    std::uint8_t payload_len = 0;
    std::uint8_t incompat_flags = 0;
    std::uint8_t compat_flags = 0;
    std::uint8_t seq = 0;
    std::uint8_t sysid = 0;
    std::uint8_t compid = 0;
    std::uint32_t msgid = 0;

    std::uint16_t checksum = 0;
    bool has_signature = false;
    std::uint8_t link_id = 0;
    std::uint64_t timestamp_10us = 0;
    Signature signature{};

    std::size_t frame_size = 0;
    std::size_t payload_offset = kMavlinkV2HeaderSize;
    std::size_t crc_offset = 0;
};

struct Result {
    Status status = Status::ok;
    Frame frame{};

    [[nodiscard]] bool ok() const noexcept { return status == Status::ok; }
    explicit operator bool() const noexcept { return ok(); }
};

[[nodiscard]] Sha256Digest sha256(const std::uint8_t* data, std::size_t size) noexcept;

// CRC-16/MCRF4XX update used by MAVLink. The polynomial and reflection match
// CRC-16/X.25; MAVLink omits the final XOR.
[[nodiscard]] std::uint16_t crc16_mavlink_accumulate(std::uint16_t crc,
                                                      std::uint8_t byte) noexcept;
[[nodiscard]] std::uint16_t crc16_mavlink_update(std::uint16_t crc,
                                                 const std::uint8_t* data,
                                                 std::size_t size) noexcept;
[[nodiscard]] std::uint16_t crc16_mavlink(const std::uint8_t* data,
                                          std::size_t size) noexcept;

// Standard CRC-16/X.25 check value (init 0xFFFF, final XOR 0xFFFF).
[[nodiscard]] std::uint16_t crc16_x25(const std::uint8_t* data,
                                      std::size_t size) noexcept;

// Parses exactly one MAVLink v2 frame and validates its structural fields.
// Checksum and signature authentication are intentionally left to Verifier.
[[nodiscard]] Result parse_frame(const std::uint8_t* data, std::size_t size) noexcept;

class Verifier {
public:
    Verifier() = default;
    explicit Verifier(const SecretKey& key);

    bool set_secret_key(const SecretKey& key) noexcept;
    bool set_secret_key(const std::uint8_t* key, std::size_t size) noexcept;
    void clear_secret_key() noexcept;
    [[nodiscard]] bool has_secret_key() const noexcept { return has_key_; }

    void set_crc_extra(std::uint32_t msgid, std::uint8_t crc_extra);
    void erase_crc_extra(std::uint32_t msgid);
    [[nodiscard]] std::optional<std::uint8_t> crc_extra(std::uint32_t msgid) const;

    void require_signature(std::uint32_t msgid, bool required = true);
    [[nodiscard]] bool signature_required(std::uint32_t msgid) const;

    void set_max_future_ticks(std::uint64_t ticks) noexcept;
    [[nodiscard]] std::uint64_t max_future_ticks() const noexcept {
        return max_future_ticks_;
    }

    // Verifies structure, CRC_EXTRA, authentication and replay policy. The
    // caller supplies its monotonic 10-microsecond clock in now_ticks.
    [[nodiscard]] Result verify(const std::uint8_t* data,
                                std::size_t size,
                                std::uint64_t now_ticks);

    // Same as verify(), but uses this CRC_EXTRA instead of the registered map.
    [[nodiscard]] Result verify_with_crc_extra(const std::uint8_t* data,
                                               std::size_t size,
                                               std::uint64_t now_ticks,
                                               std::uint8_t expected_crc_extra);

    void reset_link_state() noexcept;
    bool reset_link(std::uint8_t link_id) noexcept;
    [[nodiscard]] std::optional<std::uint64_t> last_timestamp(
        std::uint8_t link_id) const noexcept;

private:
    [[nodiscard]] Result verify_impl(const std::uint8_t* data,
                                     std::size_t size,
                                     std::uint64_t now_ticks,
                                     std::optional<std::uint8_t> explicit_crc_extra);

    SecretKey key_{};
    bool has_key_ = false;
    std::uint64_t max_future_ticks_ = kDefaultMaxFutureTicks;
    std::unordered_map<std::uint32_t, std::uint8_t> crc_extras_;
    std::unordered_set<std::uint32_t> signature_required_msgids_;
    std::unordered_map<std::uint8_t, std::uint64_t> last_timestamps_;
};

}  // namespace mavlink_guard
