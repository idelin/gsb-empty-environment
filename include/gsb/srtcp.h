#ifndef GSB_SRTCP_H
#define GSB_SRTCP_H

#include <cstddef>
#include <cstdint>

#include "gsb/common.h"

namespace gsb {

constexpr std::size_t kSrtcpMinimumPacketSize =
    8U + kSrtcpControlSize + kHmacSha180TagSize;

struct SrtcpPacketInfo {
    bool encrypted = false;
    std::uint32_t index = 0;
    std::size_t control_offset = 0;
    std::size_t tag_offset = 0;
    std::uint32_t control_word = 0;
};

class SrtcpIndexGuard {
public:
    SrtcpIndexGuard() noexcept;

    bool initialized() const noexcept;
    std::uint32_t last_index() const noexcept;
    Status accept(std::uint32_t index);
    void reset() noexcept;

private:
    std::uint32_t last_index_;
    bool initialized_;
};

Status parse_srtcp_packet(const std::uint8_t* packet,
                          std::size_t packet_size,
                          SrtcpPacketInfo& info);

Status verify_srtcp_packet(const std::uint8_t* packet,
                           std::size_t packet_size,
                           const std::uint8_t* auth_key,
                           std::size_t auth_key_length,
                           SrtcpPacketInfo* info = nullptr,
                           SrtcpIndexGuard* index_guard = nullptr);

class SrtcpSession {
public:
    SrtcpSession() noexcept;

    Status verify(const std::uint8_t* packet,
                  std::size_t packet_size,
                  const std::uint8_t* auth_key,
                  std::size_t auth_key_length,
                  SrtcpPacketInfo* info = nullptr);

    const SrtcpIndexGuard& index_guard() const noexcept;

private:
    SrtcpIndexGuard index_guard_;
};

}  // namespace gsb

#endif
