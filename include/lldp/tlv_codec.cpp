#include "lldp/tlv_codec.hpp"

#include <cstring>

namespace lldp {

namespace {

DecodeResult MakeError(DecodeError error, std::size_t offset) {
    DecodeResult result;
    result.error = error;
    result.offset = offset;
    return result;
}

bool IsValidChassisSubtype(std::uint8_t subtype) noexcept {
    return subtype >= 1 && subtype <= 7;
}

bool IsValidPortSubtype(std::uint8_t subtype) noexcept {
    return subtype >= 1 && subtype <= 7;
}

std::string CopyString(const std::uint8_t* data, std::size_t length) {
    std::string text;
    text.resize(length);
    if (length > 0) {
        std::memcpy(text.data(), data, length);
    }
    return text;
}

} // namespace

const char* DecodeErrorName(DecodeError error) noexcept {
    switch (error) {
    case DecodeError::kNone: return "none";
    case DecodeError::kTruncatedHeader: return "truncatedHeader";
    case DecodeError::kTruncatedValue: return "truncatedValue";
    case DecodeError::kMissingChassisId: return "missingChassisId";
    case DecodeError::kMissingPortId: return "missingPortId";
    case DecodeError::kMissingTtl: return "missingTtl";
    case DecodeError::kDuplicateChassisId: return "duplicateChassisId";
    case DecodeError::kDuplicatePortId: return "duplicatePortId";
    case DecodeError::kDuplicateTtl: return "duplicateTtl";
    case DecodeError::kDuplicateOptional: return "duplicateOptional";
    case DecodeError::kChassisIdMalformed: return "chassisIdMalformed";
    case DecodeError::kPortIdMalformed: return "portIdMalformed";
    case DecodeError::kTtlMalformed: return "ttlMalformed";
    case DecodeError::kSystemCapabilitiesMalformed:
        return "systemCapabilitiesMalformed";
    case DecodeError::kManagementAddressMalformed:
        return "managementAddressMalformed";
    case DecodeError::kOrganizationSpecificMalformed:
        return "organizationSpecificMalformed";
    case DecodeError::kTlvValueTooLong: return "tlvValueTooLong";
    case DecodeError::kMissingEndOfLldpdu: return "missingEndOfLldpdu";
    case DecodeError::kUnexpectedEndOfLldpdu: return "unexpectedEndOfLldpdu";
    }
    return "unknown";
}

void AppendTlvHeader(std::vector<std::uint8_t>& out,
                     std::uint8_t type, std::uint16_t length) {
    const std::uint16_t header =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(type & 0x7F) << 9) |
                                   (length & 0x01FF));
    out.push_back(static_cast<std::uint8_t>(header >> 8));
    out.push_back(static_cast<std::uint8_t>(header & 0xFF));
}

bool AppendTlv(std::vector<std::uint8_t>& out,
               std::uint8_t type,
               const std::uint8_t* value,
               std::size_t length) {
    if (type > kMaxTlvType || length > kMaxTlvLength) {
        return false;
    }
    AppendTlvHeader(out, type, static_cast<std::uint16_t>(length));
    if (length > 0) {
        out.insert(out.end(), value, value + length);
    }
    return true;
}

bool FrameCursor::readTlvHeader(std::uint8_t& type, std::uint16_t& length) {
    if (remaining() < 2) {
        failed_ = true;
        return false;
    }
    const std::uint8_t high = data_[position_];
    const std::uint8_t low = data_[position_ + 1];
    type = static_cast<std::uint8_t>(high >> 1);
    length = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(high & 0x01) << 8 | low);
    position_ += 2;
    return true;
}

bool FrameCursor::readBytes(std::uint8_t* dst, std::size_t count) {
    if (remaining() < count) {
        failed_ = true;
        return false;
    }
    if (count > 0) {
        std::memcpy(dst, data_ + position_, count);
        position_ += count;
    }
    return true;
}

bool FrameCursor::readU8(std::uint8_t& value) {
    if (remaining() < 1) {
        failed_ = true;
        return false;
    }
    value = data_[position_++];
    return true;
}

bool FrameCursor::readU16(std::uint16_t& value) {
    if (remaining() < 2) {
        failed_ = true;
        return false;
    }
    value = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data_[position_]) << 8 |
        data_[position_ + 1]);
    position_ += 2;
    return true;
}

bool FrameCursor::readU32(std::uint32_t& value) {
    if (remaining() < 4) {
        failed_ = true;
        return false;
    }
    value = (static_cast<std::uint32_t>(data_[position_]) << 24) |
            (static_cast<std::uint32_t>(data_[position_ + 1]) << 16) |
            (static_cast<std::uint32_t>(data_[position_ + 2]) << 8) |
            static_cast<std::uint32_t>(data_[position_ + 3]);
    position_ += 4;
    return true;
}

bool FrameCursor::skip(std::size_t count) {
    if (remaining() < count) {
        failed_ = true;
        return false;
    }
    position_ += count;
    return true;
}

DecodeResult DecodeFrame(const std::uint8_t* data,
                         std::size_t size,
                         LldpFrame& frame,
                         const DecodeOptions& options) {
    frame = LldpFrame{};
    if (data == nullptr && size > 0) {
        return MakeError(DecodeError::kTruncatedHeader, 0);
    }

    FrameCursor cursor(data, size);
    bool have_chassis = false;
    bool have_port = false;
    bool have_ttl = false;
    bool have_port_description = false;
    bool have_system_name = false;
    bool have_system_description = false;
    bool have_system_capabilities = false;

    while (true) {
        if (cursor.remaining() == 0) {
            if (!have_chassis) {
                return MakeError(DecodeError::kMissingChassisId, size);
            }
            if (!have_port) {
                return MakeError(DecodeError::kMissingPortId, size);
            }
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, size);
            }
            if (options.require_end_of_lldpdu) {
                return MakeError(DecodeError::kMissingEndOfLldpdu, size);
            }
            return MakeError(DecodeError::kNone, 0);
        }

        const std::size_t header_offset = cursor.position();
        std::uint8_t type = 0;
        std::uint16_t length = 0;
        if (!cursor.readTlvHeader(type, length)) {
            return MakeError(DecodeError::kTruncatedHeader, header_offset);
        }

        if (type == static_cast<std::uint8_t>(TlvType::kEndOfLldpdu)) {
            if (length != 0) {
                return MakeError(DecodeError::kUnexpectedEndOfLldpdu,
                                 header_offset);
            }
            if (!have_chassis) {
                return MakeError(DecodeError::kMissingChassisId, header_offset);
            }
            if (!have_port) {
                return MakeError(DecodeError::kMissingPortId, header_offset);
            }
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            return MakeError(DecodeError::kNone, 0);
        }

        if (cursor.remaining() < length) {
            return MakeError(DecodeError::kTruncatedValue, header_offset);
        }

        const std::uint8_t* value = data + cursor.position();
        FrameCursor field(value, length);

        // Reserved TLV types (9..126) are retained byte-for-byte and skip
        // every semantic check, so encoded frames never lose information.
        if (type >= 9 && type <= 126) {
            RawTlv raw;
            raw.type = type;
            raw.value.assign(value, value + length);
            frame.unknown_tlvs.push_back(std::move(raw));
            cursor.skip(length);
            continue;
        }

        switch (static_cast<TlvType>(type)) {
        case TlvType::kChassisId: {
            if (have_chassis) {
                return MakeError(DecodeError::kDuplicateChassisId,
                                 header_offset);
            }
            if (have_port || have_ttl) {
                return MakeError(DecodeError::kMissingChassisId, header_offset);
            }
            std::uint8_t subtype = 0;
            if (!field.readU8(subtype) || field.remaining() == 0 ||
                !IsValidChassisSubtype(subtype) ||
                (subtype ==
                     static_cast<std::uint8_t>(ChassisIdSubtype::kMacAddress) &&
                 field.remaining() != 6)) {
                return MakeError(DecodeError::kChassisIdMalformed,
                                 header_offset);
            }
            frame.chassis_id.subtype = subtype;
            frame.chassis_id.value.assign(value + 1, value + length);
            have_chassis = true;
            break;
        }
        case TlvType::kPortId: {
            if (have_port) {
                return MakeError(DecodeError::kDuplicatePortId, header_offset);
            }
            if (!have_chassis) {
                return MakeError(DecodeError::kMissingChassisId, header_offset);
            }
            if (have_ttl) {
                return MakeError(DecodeError::kMissingPortId, header_offset);
            }
            std::uint8_t subtype = 0;
            if (!field.readU8(subtype) || field.remaining() == 0 ||
                !IsValidPortSubtype(subtype) ||
                (subtype ==
                     static_cast<std::uint8_t>(PortIdSubtype::kMacAddress) &&
                 field.remaining() != 6)) {
                return MakeError(DecodeError::kPortIdMalformed, header_offset);
            }
            frame.port_id.subtype = subtype;
            frame.port_id.value.assign(value + 1, value + length);
            have_port = true;
            break;
        }
        case TlvType::kTimeToLive: {
            if (have_ttl) {
                return MakeError(DecodeError::kDuplicateTtl, header_offset);
            }
            if (!have_chassis) {
                return MakeError(DecodeError::kMissingChassisId, header_offset);
            }
            if (!have_port) {
                return MakeError(DecodeError::kMissingPortId, header_offset);
            }
            if (length != 2) {
                return MakeError(DecodeError::kTtlMalformed, header_offset);
            }
            std::uint16_t ttl = 0;
            field.readU16(ttl);
            frame.ttl_seconds = ttl;
            have_ttl = true;
            break;
        }
        case TlvType::kPortDescription: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            if (have_port_description) {
                return MakeError(DecodeError::kDuplicateOptional, header_offset);
            }
            frame.port_description = CopyString(value, length);
            frame.has_port_description = true;
            have_port_description = true;
            break;
        }
        case TlvType::kSystemName: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            if (have_system_name) {
                return MakeError(DecodeError::kDuplicateOptional, header_offset);
            }
            frame.system_name = CopyString(value, length);
            frame.has_system_name = true;
            have_system_name = true;
            break;
        }
        case TlvType::kSystemDescription: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            if (have_system_description) {
                return MakeError(DecodeError::kDuplicateOptional, header_offset);
            }
            frame.system_description = CopyString(value, length);
            frame.has_system_description = true;
            have_system_description = true;
            break;
        }
        case TlvType::kSystemCapabilities: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            if (have_system_capabilities) {
                return MakeError(DecodeError::kDuplicateOptional, header_offset);
            }
            if (length != 4) {
                return MakeError(DecodeError::kSystemCapabilitiesMalformed,
                                 header_offset);
            }
            frame.system_capabilities.supported =
                static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(value[0]) << 8) | value[1]);
            frame.system_capabilities.enabled =
                static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(value[2]) << 8) | value[3]);
            frame.has_system_capabilities = true;
            have_system_capabilities = true;
            break;
        }
        case TlvType::kManagementAddress: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            std::size_t pos = 0;
            if (length < 1) {
                return MakeError(DecodeError::kManagementAddressMalformed,
                                 header_offset);
            }
            const std::uint8_t address_length = value[pos++];
            constexpr std::size_t kManagementSuffix =
                1 + 4 + 1; // subtype + interface number + OID length
            if (address_length == 0 ||
                length < static_cast<std::size_t>(1) + address_length +
                             kManagementSuffix) {
                return MakeError(DecodeError::kManagementAddressMalformed,
                                 header_offset);
            }
            ManagementAddress management;
            management.management_address_subtype = value[pos++];
            if (management.management_address_subtype == 0) {
                return MakeError(DecodeError::kManagementAddressMalformed,
                                 header_offset);
            }
            management.management_address.assign(
                value + pos, value + pos + address_length);
            pos += address_length;
            management.interface_numbering_subtype = value[pos++];
            management.interface_number =
                (static_cast<std::uint32_t>(value[pos]) << 24) |
                (static_cast<std::uint32_t>(value[pos + 1]) << 16) |
                (static_cast<std::uint32_t>(value[pos + 2]) << 8) |
                static_cast<std::uint32_t>(value[pos + 3]);
            pos += 4;
            management.object_identifier_length = value[pos++];
            if (length != pos + management.object_identifier_length) {
                return MakeError(DecodeError::kManagementAddressMalformed,
                                 header_offset);
            }
            management.object_identifier.assign(
                value + pos, value + pos + management.object_identifier_length);
            frame.management_addresses.push_back(std::move(management));
            break;
        }
        case TlvType::kOrganizationSpecific: {
            if (!have_ttl) {
                return MakeError(DecodeError::kMissingTtl, header_offset);
            }
            if (length < 4) {
                return MakeError(DecodeError::kOrganizationSpecificMalformed,
                                 header_offset);
            }
            OrganizationSpecificTlv org;
            org.oui[0] = value[0];
            org.oui[1] = value[1];
            org.oui[2] = value[2];
            org.subtype = value[3];
            org.payload.assign(value + 4, value + length);
            frame.organization_specific.push_back(std::move(org));
            break;
        }
        default:
            return MakeError(DecodeError::kUnexpectedEndOfLldpdu,
                             header_offset);
        }

        if (cursor.failed() || !cursor.skip(length)) {
            return MakeError(DecodeError::kTruncatedValue, header_offset);
        }
    }
}

namespace {

bool AppendU8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
    return true;
}

bool AppendU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    return true;
}

bool AppendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    return true;
}

} // namespace

DecodeResult EncodeFrame(const LldpFrame& frame,
                         std::vector<std::uint8_t>& out) {
    out.clear();

    if (frame.chassis_id.subtype == 0 || frame.chassis_id.value.empty() ||
        !IsValidChassisSubtype(frame.chassis_id.subtype) ||
        frame.chassis_id.value.size() > kMaxTlvLength - 1) {
        return MakeError(DecodeError::kChassisIdMalformed, 1);
    }
    if (frame.port_id.subtype == 0 || frame.port_id.value.empty() ||
        !IsValidPortSubtype(frame.port_id.subtype) ||
        frame.port_id.value.size() > kMaxTlvLength - 1) {
        return MakeError(DecodeError::kPortIdMalformed, 2);
    }

    std::vector<std::uint8_t> value;

    value.clear();
    AppendU8(value, frame.chassis_id.subtype);
    value.insert(value.end(), frame.chassis_id.value.begin(),
                 frame.chassis_id.value.end());
    if (!AppendTlv(out, static_cast<std::uint8_t>(TlvType::kChassisId),
                   value)) {
        return MakeError(DecodeError::kTlvValueTooLong, 1);
    }

    value.clear();
    AppendU8(value, frame.port_id.subtype);
    value.insert(value.end(), frame.port_id.value.begin(),
                 frame.port_id.value.end());
    if (!AppendTlv(out, static_cast<std::uint8_t>(TlvType::kPortId), value)) {
        return MakeError(DecodeError::kTlvValueTooLong, 2);
    }

    value.clear();
    AppendU16(value, frame.ttl_seconds);
    AppendTlv(out, static_cast<std::uint8_t>(TlvType::kTimeToLive), value);

    if (frame.has_port_description) {
        if (!AppendTlv(
                out,
                static_cast<std::uint8_t>(TlvType::kPortDescription),
                reinterpret_cast<const std::uint8_t*>(
                    frame.port_description.data()),
                frame.port_description.size())) {
            return MakeError(DecodeError::kTlvValueTooLong, 4);
        }
    }
    if (frame.has_system_name) {
        if (!AppendTlv(out,
                       static_cast<std::uint8_t>(TlvType::kSystemName),
                       reinterpret_cast<const std::uint8_t*>(
                           frame.system_name.data()),
                       frame.system_name.size())) {
            return MakeError(DecodeError::kTlvValueTooLong, 5);
        }
    }
    if (frame.has_system_description) {
        if (!AppendTlv(out,
                       static_cast<std::uint8_t>(TlvType::kSystemDescription),
                       reinterpret_cast<const std::uint8_t*>(
                           frame.system_description.data()),
                       frame.system_description.size())) {
            return MakeError(DecodeError::kTlvValueTooLong, 6);
        }
    }
    if (frame.has_system_capabilities) {
        value.clear();
        AppendU16(value, frame.system_capabilities.supported);
        AppendU16(value, frame.system_capabilities.enabled);
        AppendTlv(out,
                  static_cast<std::uint8_t>(TlvType::kSystemCapabilities),
                  value);
    }

    for (const ManagementAddress& management : frame.management_addresses) {
        if (management.management_address_subtype == 0 ||
            management.management_address.empty() ||
            management.management_address.size() > 31 ||
            management.object_identifier.size() > 255) {
            return MakeError(DecodeError::kManagementAddressMalformed, 8);
        }
        value.clear();
        AppendU8(value,
                 static_cast<std::uint8_t>(management.management_address.size()));
        AppendU8(value, management.management_address_subtype);
        value.insert(value.end(), management.management_address.begin(),
                     management.management_address.end());
        AppendU8(value, management.interface_numbering_subtype);
        AppendU32(value, management.interface_number);
        AppendU8(value, static_cast<std::uint8_t>(
                            management.object_identifier.size()));
        value.insert(value.end(), management.object_identifier.begin(),
                     management.object_identifier.end());
        if (!AppendTlv(
                out,
                static_cast<std::uint8_t>(TlvType::kManagementAddress),
                value)) {
            return MakeError(DecodeError::kTlvValueTooLong, 8);
        }
    }

    for (const RawTlv& raw : frame.unknown_tlvs) {
        if (raw.type < 9 || raw.type > 126) {
            return MakeError(DecodeError::kUnexpectedEndOfLldpdu, 9);
        }
        if (!AppendTlv(out, raw.type, raw.value)) {
            return MakeError(DecodeError::kTlvValueTooLong, 9);
        }
    }

    for (const OrganizationSpecificTlv& org : frame.organization_specific) {
        if (org.payload.size() > kMaxTlvLength - 4) {
            return MakeError(DecodeError::kTlvValueTooLong, 127);
        }
        value.clear();
        AppendU8(value, org.oui[0]);
        AppendU8(value, org.oui[1]);
        AppendU8(value, org.oui[2]);
        AppendU8(value, org.subtype);
        value.insert(value.end(), org.payload.begin(), org.payload.end());
        if (!AppendTlv(
                out,
                static_cast<std::uint8_t>(TlvType::kOrganizationSpecific),
                value)) {
            return MakeError(DecodeError::kTlvValueTooLong, 127);
        }
    }

    AppendTlvHeader(out,
                    static_cast<std::uint8_t>(TlvType::kEndOfLldpdu), 0);
    return MakeError(DecodeError::kNone, 0);
}

} // namespace lldp
