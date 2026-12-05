#include "nsh_guard/nsh.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <utility>

namespace nshguard {

std::uint16_t readBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t readBe24(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 16) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           static_cast<std::uint32_t>(data[2]);
}

std::uint32_t readBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

void writeBe16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 8);
    data[1] = static_cast<std::uint8_t>(value);
}

void writeBe24(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 16);
    data[1] = static_cast<std::uint8_t>(value >> 8);
    data[2] = static_cast<std::uint8_t>(value);
}

void writeBe32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 24);
    data[1] = static_cast<std::uint8_t>(value >> 16);
    data[2] = static_cast<std::uint8_t>(value >> 8);
    data[3] = static_cast<std::uint8_t>(value);
}

std::size_t tlvPaddingSize(std::size_t value_size) {
    return (4U - (value_size % 4U)) % 4U;
}

std::size_t tlvWireSize(const Tlv& tlv) {
    return NSH_BASE_HEADER_SIZE + tlv.value.size() + tlvPaddingSize(tlv.value.size());
}

std::size_t nshHeaderSize(const NshPacket& packet) {
    if (packet.md_type == static_cast<std::uint8_t>(MdType::FixedLength16)) {
        return NSH_BASE_HEADER_SIZE + NSH_PATH_HEADER_SIZE + NSH_MD1_CONTEXT_SIZE;
    }

    std::size_t size = NSH_BASE_HEADER_SIZE + NSH_PATH_HEADER_SIZE;
    for (const Tlv& tlv : packet.tlvs) {
        size += tlvWireSize(tlv);
    }
    return size;
}

bool isRfc9145MacTlv(const Tlv& tlv) {
    return tlv.metadata_class == TLV_CLASS_STANDARD &&
           (tlv.type == TLV_TYPE_MAC_RFC9145_MAC1 ||
            tlv.type == TLV_TYPE_MAC_RFC9145_MAC2);
}

bool isSingletonPolicyTlv(const Tlv& tlv) {
    if (tlv.metadata_class == TLV_CLASS_STANDARD &&
        tlv.type == TLV_TYPE_PERFORMANCE_POLICY_ID) {
        return true;
    }
    return tlv.metadata_class == POLICY_CONTEXT_CLASS &&
           tlv.type == POLICY_CONTEXT_TYPE;
}

bool isKnownCriticalTlv(const Tlv& tlv) {
    return isRfc9145MacTlv(tlv) || isSingletonPolicyTlv(tlv);
}

Status encodeNshHeader(const NshPacket& packet, Bytes& output) {
    if (packet.version != 0) {
        return Status::failure(ErrorCode::BadVersion, "NSH Version must be zero");
    }
    if (packet.u_bit != 0) {
        return Status::failure(ErrorCode::ReservedBitSet, "NSH U bit must be zero");
    }
    if (packet.ttl > 63U) {
        return Status::failure(ErrorCode::InvalidArgument, "NSH TTL is a 6-bit field");
    }
    if (packet.spi > 0x00FFFFFFU) {
        return Status::failure(ErrorCode::InvalidArgument, "NSH SPI is a 24-bit field");
    }
    if (packet.md_type != static_cast<std::uint8_t>(MdType::FixedLength16) &&
        packet.md_type != static_cast<std::uint8_t>(MdType::VariableTlv)) {
        return Status::failure(ErrorCode::UnsupportedMdType, "Only MD Type 1 and 2 are supported");
    }

    const std::size_t header_size = nshHeaderSize(packet);
    if ((header_size % 4U) != 0U || header_size < NSH_MIN_HEADER_SIZE) {
        return Status::failure(ErrorCode::InvalidLength, "NSH header size must be a positive multiple of four");
    }
    const std::size_t length_words = header_size / 4U;
    if (length_words > NSH_MAX_LENGTH_WORDS) {
        return Status::failure(ErrorCode::InvalidLength, "NSH Length field is six bits");
    }

    if (packet.md_type == static_cast<std::uint8_t>(MdType::VariableTlv)) {
        for (const Tlv& tlv : packet.tlvs) {
            if (tlv.type > 0x7FU) {
                return Status::failure(ErrorCode::InvalidArgument, "TLV type uses only the low seven bits");
            }
            if (tlv.value.size() > 0x7FU) {
                return Status::failure(ErrorCode::InvalidArgument, "TLV Metadata length is seven bits");
            }
        }
    }

    output.assign(header_size, 0);
    output[0] = static_cast<std::uint8_t>(
        (static_cast<unsigned int>(packet.version) & 0x03U) << 6 |
        (packet.oam ? 0x20U : 0U) |
        ((static_cast<unsigned int>(packet.u_bit) & 0x01U) << 4) |
        ((static_cast<unsigned int>(packet.ttl) >> 2) & 0x0FU));
    output[1] = static_cast<std::uint8_t>(
        ((static_cast<unsigned int>(packet.ttl) & 0x03U) << 6) |
        (length_words & NSH_MAX_LENGTH_WORDS));
    output[2] = static_cast<std::uint8_t>(packet.md_type & 0x0FU);
    output[3] = packet.next_protocol;

    writeBe24(output.data() + 4, packet.spi);
    output[7] = packet.si;

    std::size_t offset = NSH_MIN_HEADER_SIZE;
    if (packet.md_type == static_cast<std::uint8_t>(MdType::FixedLength16)) {
        std::memcpy(output.data() + offset, packet.fixed_context.data(), NSH_MD1_CONTEXT_SIZE);
        return Status::success();
    }

    for (const Tlv& tlv : packet.tlvs) {
        writeBe16(output.data() + offset, tlv.metadata_class);
        output[offset + 2U] = static_cast<std::uint8_t>(
            (tlv.critical ? 0x80U : 0U) | (tlv.type & 0x7FU));
        output[offset + 3U] = static_cast<std::uint8_t>(tlv.value.size() & 0x7FU);
        if (!tlv.value.empty()) {
            std::memcpy(output.data() + offset + 4U, tlv.value.data(), tlv.value.size());
        }
        const std::size_t padding = tlvPaddingSize(tlv.value.size());
        for (std::size_t i = 0; i < padding; ++i) {
            output[offset + 4U + tlv.value.size() + i] = 0;
        }
        offset += tlvWireSize(tlv);
    }

    return Status::success();
}

Status encodeFrame(const NshPacket& packet, Bytes& output) {
    Bytes header;
    Status status = encodeNshHeader(packet, header);
    if (!status.ok()) return status;

    output.clear();
    output.reserve(header.size() + packet.payload.size());
    output.insert(output.end(), header.begin(), header.end());
    output.insert(output.end(), packet.payload.begin(), packet.payload.end());
    return Status::success();
}

ParseResult parseFrame(const std::uint8_t* data, std::size_t size) {
    ParseResult result;
    if (data == nullptr || size < NSH_MIN_HEADER_SIZE) {
        result.status = Status::failure(ErrorCode::TruncatedFrame, "NSH base and path headers require eight bytes");
        return result;
    }

    const std::uint8_t base0 = data[0];
    const std::uint8_t base1 = data[1];
    const std::uint8_t base2 = data[2];

    if ((base0 & 0xC0U) != 0U) {
        result.status = Status::failure(ErrorCode::BadVersion, "NSH Version must be zero");
        return result;
    }
    if ((base0 & 0x10U) != 0U) {
        result.status = Status::failure(ErrorCode::ReservedBitSet, "NSH U reserved bit must be zero");
        return result;
    }
    if ((base2 & 0xF0U) != 0U) {
        result.status = Status::failure(ErrorCode::ReservedBitSet, "NSH base header reserved nibble must be zero");
        return result;
    }

    const std::uint8_t length_words = static_cast<std::uint8_t>(base1 & 0x3FU);
    if (length_words < 2U) {
        result.status = Status::failure(ErrorCode::InvalidLength, "NSH Length must include base and path headers");
        return result;
    }

    const std::size_t header_size = static_cast<std::size_t>(length_words) * 4U;
    if (header_size > size) {
        result.status = Status::failure(ErrorCode::TruncatedFrame, "Declared NSH header extends beyond frame");
        return result;
    }

    NshPacket& packet = result.packet;
    packet.version = static_cast<std::uint8_t>((base0 & 0xC0U) >> 6);
    packet.oam = (base0 & 0x20U) != 0U;
    packet.u_bit = static_cast<std::uint8_t>((base0 & 0x10U) >> 4);
    packet.ttl = static_cast<std::uint8_t>(((base0 & 0x0FU) << 2) | ((base1 & 0xC0U) >> 6));
    packet.declared_length_words = length_words;
    packet.md_type = static_cast<std::uint8_t>(base2 & 0x0FU);
    packet.next_protocol = data[3];
    packet.spi = readBe24(data + 4);
    packet.si = data[7];

    if (packet.md_type != static_cast<std::uint8_t>(MdType::FixedLength16) &&
        packet.md_type != static_cast<std::uint8_t>(MdType::VariableTlv)) {
        result.status = Status::failure(ErrorCode::UnsupportedMdType, "Only MD Type 1 and 2 are supported");
        return result;
    }

    if (packet.md_type == static_cast<std::uint8_t>(MdType::FixedLength16)) {
        if (header_size != NSH_BASE_HEADER_SIZE + NSH_PATH_HEADER_SIZE + NSH_MD1_CONTEXT_SIZE) {
            result.status = Status::failure(ErrorCode::InvalidLength,
                                            "MD Type 1 requires exactly sixteen context bytes");
            return result;
        }
        std::memcpy(packet.fixed_context.data(), data + NSH_MIN_HEADER_SIZE, NSH_MD1_CONTEXT_SIZE);
        packet.payload.assign(data + header_size, data + size);
        result.status = Status::success();
        return result;
    }

    std::size_t cursor = NSH_MIN_HEADER_SIZE;
    unsigned int mac_count = 0;
    std::map<std::pair<std::uint16_t, std::uint8_t>, unsigned int> singleton_counts;

    while (cursor < header_size) {
        if (header_size - cursor < NSH_BASE_HEADER_SIZE) {
            result.status = Status::failure(ErrorCode::TruncatedFrame, "Truncated NSH TLV header");
            return result;
        }

        const std::uint16_t metadata_class = readBe16(data + cursor);
        const std::uint8_t type_byte = data[cursor + 2U];
        const std::uint8_t length_byte = data[cursor + 3U];

        if ((length_byte & 0x80U) != 0U) {
            result.status = Status::failure(ErrorCode::TlvLengthReserved,
                                          "TLV Length high reserved bit must be zero");
            return result;
        }

        const std::size_t value_size = static_cast<std::size_t>(length_byte & 0x7FU);
        const std::size_t padding = tlvPaddingSize(value_size);
        const std::size_t tlv_size = NSH_BASE_HEADER_SIZE + value_size + padding;
        if (cursor + tlv_size > header_size) {
            result.status = Status::failure(ErrorCode::TlvOutOfBounds, "TLV extends beyond declared NSH Length");
            return result;
        }

        for (std::size_t i = 0; i < padding; ++i) {
            if (data[cursor + NSH_BASE_HEADER_SIZE + value_size + i] != 0) {
                result.status = Status::failure(ErrorCode::NonZeroPadding,
                                                "NSH TLV alignment padding must be zero");
                return result;
            }
        }

        Tlv tlv;
        tlv.metadata_class = metadata_class;
        tlv.critical = (type_byte & 0x80U) != 0U;
        tlv.type = static_cast<std::uint8_t>(type_byte & 0x7FU);
        tlv.value.assign(data + cursor + NSH_BASE_HEADER_SIZE,
                         data + cursor + NSH_BASE_HEADER_SIZE + value_size);

        if (isRfc9145MacTlv(tlv)) {
            ++mac_count;
            if (mac_count > 1U) {
                result.status = Status::failure(ErrorCode::DuplicateMacTlv,
                                                 "An NSH packet must contain at most one MAC TLV");
                return result;
            }
        }

        if (isSingletonPolicyTlv(tlv)) {
            const auto key = std::make_pair(tlv.metadata_class, tlv.type);
            ++singleton_counts[key];
            if (singleton_counts[key] > 1U) {
                result.status = Status::failure(ErrorCode::DuplicateSingletonTlv,
                                                 "Duplicate single-value policy TLV");
                return result;
            }
        }

        if (tlv.critical && !isKnownCriticalTlv(tlv)) {
            result.status = Status::failure(ErrorCode::CriticalUnknownTlv,
                                              "Unknown critical NSH TLV must be rejected");
            return result;
        }

        packet.tlvs.push_back(std::move(tlv));
        cursor += tlv_size;
    }

    if (cursor != header_size) {
        result.status = Status::failure(ErrorCode::LengthMismatch,
                                         "NSH Length does not match parsed TLV boundaries");
        return result;
    }
    if (nshHeaderSize(packet) != header_size) {
        result.status = Status::failure(ErrorCode::LengthMismatch,
                                         "NSH Length*4 does not equal base, path, and aligned TLV total");
        return result;
    }

    packet.payload.assign(data + header_size, data + size);
    result.status = Status::success();
    return result;
}

ParseResult parseFrame(const Bytes& frame) {
    return parseFrame(frame.data(), frame.size());
}

void setTtlWire(Bytes& frame, std::uint8_t ttl) {
    if (frame.size() < 2U) return;
    frame[0] = static_cast<std::uint8_t>((frame[0] & 0xF0U) | ((ttl >> 2) & 0x0FU));
    frame[1] = static_cast<std::uint8_t>((frame[1] & 0x3FU) | ((ttl & 0x03U) << 6));
}

void setSiWire(Bytes& frame, std::uint8_t si) {
    if (frame.size() >= 8U) frame[7] = si;
}

void setSpiWire(Bytes& frame, std::uint32_t spi) {
    if (frame.size() >= 7U) writeBe24(frame.data() + 4, spi & 0x00FFFFFFU);
}

}  // namespace nshguard
