#ifndef GSB_SRTP_H
#define GSB_SRTP_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "gsb/common.h"

namespace gsb {

constexpr std::size_t kSrtpMinimumPacketSize = kSrtpHeaderSize + kHmacSha180TagSize;

struct SrtpHeaderInfo {
    std::uint8_t version = 0;
    bool padding = false;
    bool extension = false;
    std::uint8_t csrc_count = 0;
    bool marker = false;
    std::uint8_t payload_type = 0;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    std::array<std::uint32_t, 15> csrc{};
    std::uint16_t extension_length_words = 0;
    std::size_t csrc_offset = kSrtpHeaderSize;
    std::size_t extension_offset = 0;
    std::size_t extension_total_length = 0;
    std::size_t rtp_header_length = kSrtpHeaderSize;
    std::size_t authenticated_length = 0;
    std::size_t tag_offset = 0;
};

struct SrtpVerifyOptions {
    const std::uint8_t* auth_key = nullptr;
    std::size_t auth_key_length = 0;
    bool verify_authentication = true;
};

Status parse_srtp_header(const std::uint8_t* packet,
                         std::size_t packet_size,
                         SrtpHeaderInfo& header);

Status estimate_srtp_index(std::uint32_t roc,
                           std::uint16_t last_sequence,
                           std::uint16_t sequence,
                           std::uint64_t& packet_index) noexcept;

class SrtpReplayGuard {
public:
    SrtpReplayGuard() noexcept;

    bool initialized() const noexcept;
    std::uint64_t highest_index() const noexcept;
    std::size_t window_bits() const noexcept;

    Status accept(std::uint64_t packet_index);
    void reset() noexcept;

private:
    std::uint64_t highest_index_;
    std::uint64_t bitmap_;
    bool initialized_;
};

Status verify_srtp_packet(const std::uint8_t* packet,
                          std::size_t packet_size,
                          const std::uint8_t* auth_key,
                          std::size_t auth_key_length,
                          std::uint32_t roc,
                          SrtpHeaderInfo* header = nullptr,
                          SrtpReplayGuard* replay_guard = nullptr);

class SrtpSession {
public:
    explicit SrtpSession(std::uint32_t initial_roc = 0U,
                        std::uint64_t max_forward_index_advance = 64U) noexcept;

    Status verify(const std::uint8_t* packet,
                  std::size_t packet_size,
                  const std::uint8_t* auth_key,
                  std::size_t auth_key_length,
                  SrtpHeaderInfo* header = nullptr);

    std::uint32_t roc() const noexcept;
    std::uint16_t last_sequence() const noexcept;
    std::uint64_t highest_index() const noexcept;
    const SrtpReplayGuard& replay_guard() const noexcept;

private:
    SrtpReplayGuard replay_guard_;
    std::uint32_t roc_;
    std::uint16_t last_sequence_;
    std::uint64_t max_forward_index_advance_;
    bool initialized_;
};

}  // namespace gsb

#endif
