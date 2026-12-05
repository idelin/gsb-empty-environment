#pragma once

#include "nsh_guard/common.hpp"
#include "nsh_guard/hmac.hpp"
#include "nsh_guard/nsh.hpp"
#include "nsh_guard/status.hpp"

#include <cstddef>
#include <cstdint>

namespace nshguard {

enum class MacMode : std::uint8_t {
    ImmutableHeadersAndMetadata = 0x1,
    HeadersMetadataAndPayload = 0x2
};

struct MacInfo {
    std::uint16_t key_id = 0;
    MacMode mode = MacMode::HeadersMetadataAndPayload;
    MacAlgorithm algorithm = MacAlgorithm::HmacSha256_256;
    Bytes tag;
};

struct MacLocation {
    std::size_t tlv_offset = 0;
    std::size_t value_offset = 0;
    std::size_t key_id_offset = 0;
    std::size_t mode_offset = 0;
    std::size_t algorithm_offset = 0;
    std::size_t tag_offset = 0;
    std::size_t tag_length = 0;
};

std::size_t macTagLength(MacAlgorithm algorithm);

Status encodeMacValue(const MacInfo& mac, Bytes& output, bool zero_tag_slot = false);
Status decodeMacValue(const Tlv& tlv, MacInfo& mac);

Status locateMacTlv(const Bytes& frame, const NshPacket& packet, MacLocation& location,
                     MacInfo* mac = nullptr);

Bytes buildSignedInput(const Bytes& frame, std::size_t nsh_header_size,
                       const MacLocation& location, MacMode mode);
Bytes computeMacTag(const Bytes& signed_input, const Bytes& mac_key, MacAlgorithm algorithm);

Status protectFrame(const NshPacket& packet, const Bytes& mac_key, std::uint16_t key_id,
                    MacMode mode, MacAlgorithm algorithm, Bytes& protected_frame,
                    MacInfo* produced_mac = nullptr);

Status verifyMac(const Bytes& frame, const Bytes& mac_key, MacInfo& verified_mac);

}  // namespace nshguard
