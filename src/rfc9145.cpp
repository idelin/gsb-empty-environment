#include "nsh_guard/rfc9145.hpp"

#include <algorithm>
#include <cstring>

namespace nshguard {
namespace {

constexpr std::size_t kMacFixedValueSize = 4;

Status macAlgorithmStatus(MacAlgorithm algorithm) {
    if (algorithm == MacAlgorithm::HmacSha256_128 ||
        algorithm == MacAlgorithm::HmacSha256_256) {
        return Status::success();
    }
    return Status::failure(ErrorCode::UnsupportedAlgorithm, "Only HMAC-SHA256-128 and HMAC-SHA256-256 are supported");
}

}  // namespace

std::size_t macTagLength(MacAlgorithm algorithm) {
    if (algorithm == MacAlgorithm::HmacSha256_128) return 16;
    if (algorithm == MacAlgorithm::HmacSha256_256) return 32;
    return 0;
}

Status encodeMacValue(const MacInfo& mac, Bytes& output, bool zero_tag_slot) {
    Status algorithm_status = macAlgorithmStatus(mac.algorithm);
    if (!algorithm_status.ok()) return algorithm_status;

    if (mac.mode != MacMode::ImmutableHeadersAndMetadata &&
        mac.mode != MacMode::HeadersMetadataAndPayload) {
        return Status::failure(ErrorCode::UnsupportedMacMode, "MAC Mode must be 1 or 2");
    }

    const std::size_t tag_length = macTagLength(mac.algorithm);
    output.assign(kMacFixedValueSize + tag_length, 0);
    writeBe16(output.data(), mac.key_id);
    output[2] = static_cast<std::uint8_t>(mac.mode);
    output[3] = static_cast<std::uint8_t>(mac.algorithm);

    if (!zero_tag_slot) {
        if (mac.tag.size() != tag_length) {
            return Status::failure(ErrorCode::InvalidMacTlv, "MAC tag length does not match algorithm");
        }
        std::memcpy(output.data() + kMacFixedValueSize, mac.tag.data(), tag_length);
    }
    return Status::success();
}

Status decodeMacValue(const Tlv& tlv, MacInfo& mac) {
    if (!isRfc9145MacTlv(tlv)) {
        return Status::failure(ErrorCode::InvalidMacTlv, "TLV is not an RFC 9145 MAC TLV");
    }
    if (tlv.value.size() < kMacFixedValueSize) {
        return Status::failure(ErrorCode::InvalidMacTlv, "MAC TLV value is too short");
    }

    MacInfo decoded;
    decoded.key_id = readBe16(tlv.value.data());
    decoded.mode = static_cast<MacMode>(tlv.value[2]);
    const auto algorithm_byte = static_cast<MacAlgorithm>(tlv.value[3]);
    Status algorithm_status = macAlgorithmStatus(algorithm_byte);
    if (!algorithm_status.ok()) return algorithm_status;
    decoded.algorithm = algorithm_byte;

    if (decoded.mode != MacMode::ImmutableHeadersAndMetadata &&
        decoded.mode != MacMode::HeadersMetadataAndPayload) {
        return Status::failure(ErrorCode::UnsupportedMacMode, "MAC Mode must be 1 or 2");
    }

    const std::size_t tag_length = macTagLength(decoded.algorithm);
    if (tlv.value.size() != kMacFixedValueSize + tag_length) {
        return Status::failure(ErrorCode::InvalidMacTlv, "MAC TLV length does not match algorithm tag length");
    }

    decoded.tag.assign(tlv.value.begin() + static_cast<std::ptrdiff_t>(kMacFixedValueSize),
                       tlv.value.end());
    mac = std::move(decoded);
    return Status::success();
}

Status locateMacTlv(const Bytes& frame, const NshPacket& packet, MacLocation& location,
                    MacInfo* mac) {
    std::size_t offset = NSH_MIN_HEADER_SIZE;
    unsigned int mac_count = 0;

    for (const Tlv& tlv : packet.tlvs) {
        if (isRfc9145MacTlv(tlv)) {
            ++mac_count;
            if (mac_count > 1U) {
                return Status::failure(ErrorCode::DuplicateMacTlv, "Multiple MAC TLVs are present");
            }

            MacInfo decoded;
            Status decode_status = decodeMacValue(tlv, decoded);
            if (!decode_status.ok()) return decode_status;

            location.tlv_offset = offset;
            location.value_offset = offset + NSH_BASE_HEADER_SIZE;
            location.key_id_offset = location.value_offset;
            location.mode_offset = location.value_offset + 2U;
            location.algorithm_offset = location.value_offset + 3U;
            location.tag_offset = location.value_offset + kMacFixedValueSize;
            location.tag_length = decoded.tag.size();

            if (location.tag_offset + location.tag_length > frame.size()) {
                return Status::failure(ErrorCode::TruncatedFrame, "MAC tag extends beyond frame");
            }
            if (mac != nullptr) *mac = std::move(decoded);
        }
        offset += tlvWireSize(tlv);
    }

    if (mac_count == 0U) {
        return Status::failure(ErrorCode::MissingMacTlv, "No RFC 9145 MAC TLV is present");
    }
    return Status::success();
}

Bytes buildSignedInput(const Bytes& frame, std::size_t nsh_header_size,
                      const MacLocation& location, MacMode mode) {
    Bytes signed_input;
    signed_input.reserve(nsh_header_size + (mode == MacMode::HeadersMetadataAndPayload
                                                ? frame.size() - nsh_header_size
                                                : 0U));
    signed_input.insert(signed_input.end(), frame.begin(),
                        frame.begin() + static_cast<std::ptrdiff_t>(nsh_header_size));

    setTtlWire(signed_input, 0);
    setSiWire(signed_input, 0);
    std::fill(signed_input.begin() + static_cast<std::ptrdiff_t>(location.tag_offset),
              signed_input.begin() +
                  static_cast<std::ptrdiff_t>(location.tag_offset + location.tag_length),
              static_cast<std::uint8_t>(0));

    if (mode == MacMode::HeadersMetadataAndPayload && nsh_header_size < frame.size()) {
        signed_input.insert(signed_input.end(),
                            frame.begin() + static_cast<std::ptrdiff_t>(nsh_header_size),
                            frame.end());
    }
    return signed_input;
}

Bytes computeMacTag(const Bytes& signed_input, const Bytes& mac_key, MacAlgorithm algorithm) {
    return hmacSha256Tag(mac_key, signed_input, algorithm);
}

Status protectFrame(const NshPacket& packet, const Bytes& mac_key, std::uint16_t key_id,
                    MacMode mode, MacAlgorithm algorithm, Bytes& protected_frame,
                    MacInfo* produced_mac) {
    if (mac_key.empty()) {
        return Status::failure(ErrorCode::InvalidArgument, "MAC key must not be empty");
    }
    if (packet.md_type != static_cast<std::uint8_t>(MdType::VariableTlv)) {
        return Status::failure(ErrorCode::MdTypeOneBypass, "MAC protection requires MD Type 2 TLV context");
    }

    for (const Tlv& tlv : packet.tlvs) {
        if (isRfc9145MacTlv(tlv)) {
            return Status::failure(ErrorCode::DuplicateMacTlv, "Packet already contains a MAC TLV");
        }
    }

    MacInfo mac;
    mac.key_id = key_id;
    mac.mode = mode;
    mac.algorithm = algorithm;
    Bytes mac_value;
    Status encode_status = encodeMacValue(mac, mac_value, true);
    if (!encode_status.ok()) return encode_status;

    Tlv mac_tlv;
    mac_tlv.metadata_class = TLV_CLASS_STANDARD;
    mac_tlv.type = TLV_TYPE_MAC_RFC9145_MAC1;
    mac_tlv.critical = true;
    mac_tlv.value = std::move(mac_value);

    NshPacket working = packet;
    working.tlvs.push_back(std::move(mac_tlv));

    Bytes candidate;
    Status frame_status = encodeFrame(working, candidate);
    if (!frame_status.ok()) return frame_status;

    ParseResult parsed = parseFrame(candidate);
    if (!parsed.status.ok()) return parsed.status;

    MacLocation location;
    MacInfo decoded_mac;
    Status location_status = locateMacTlv(candidate, parsed.packet, location, &decoded_mac);
    if (!location_status.ok()) return location_status;

    const std::size_t header_size =
        static_cast<std::size_t>(candidate[1] & 0x3FU) * 4U;
    Bytes signed_input = buildSignedInput(candidate, header_size, location, mode);
    Bytes tag = computeMacTag(signed_input, mac_key, algorithm);

    if (tag.size() != location.tag_length) {
        return Status::failure(ErrorCode::InvalidMacTlv, "Generated tag has unexpected length");
    }
    std::memcpy(candidate.data() + location.tag_offset, tag.data(), tag.size());

    mac.tag = std::move(tag);
    protected_frame = std::move(candidate);
    if (produced_mac != nullptr) *produced_mac = mac;

    MacInfo verified;
    Status verify_status = verifyMac(protected_frame, mac_key, verified);
    if (!verify_status.ok()) return verify_status;
    return Status::success();
}

Status verifyMac(const Bytes& frame, const Bytes& mac_key, MacInfo& verified_mac) {
    if (mac_key.empty()) {
        return Status::failure(ErrorCode::InvalidArgument, "MAC key must not be empty");
    }

    ParseResult parsed = parseFrame(frame);
    if (!parsed.status.ok()) return parsed.status;

    MacLocation location;
    MacInfo mac;
    Status location_status = locateMacTlv(frame, parsed.packet, location, &mac);
    if (!location_status.ok()) return location_status;

    const std::size_t header_size =
        static_cast<std::size_t>(frame[1] & 0x3FU) * 4U;
    Bytes signed_input = buildSignedInput(frame, header_size, location, mac.mode);
    Bytes expected_tag = computeMacTag(signed_input, mac_key, mac.algorithm);

    if (expected_tag.size() != mac.tag.size() ||
        !constantTimeEqual(expected_tag.data(), mac.tag.data(), expected_tag.size())) {
        return Status::failure(ErrorCode::MacMismatch, "RFC 9145 MAC verification failed");
    }

    verified_mac = std::move(mac);
    return Status::success();
}

}  // namespace nshguard
