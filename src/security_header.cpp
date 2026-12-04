#include "isa100/security_header.hpp"

namespace isa100 {

SecurityLevelInfo security_level_info(SecurityLevel level) {
    switch (level) {
        case SecurityLevel::Mic32:
            return {4, false, true};
        case SecurityLevel::Mic64:
            return {8, false, true};
        case SecurityLevel::Mic128:
            return {16, false, true};
        case SecurityLevel::EncOnly:
            return {0, true, false};
        case SecurityLevel::EncMic32:
            return {4, true, true};
        case SecurityLevel::EncMic64:
            return {8, true, true};
        case SecurityLevel::EncMic128:
            return {16, true, true};
        case SecurityLevel::None:
        default:
            return {0, false, false};
    }
}

Byte make_security_control(SecurityLevel level, KeyIdMode mode) {
    return static_cast<Byte>((static_cast<unsigned>(level) & 0x07u) |
                             ((static_cast<unsigned>(mode) & 0x03u) << 3));
}

std::size_t AuxSecurityHeader::encoded_size() const {
    std::size_t size = 1; // Security Control
    if (key_mode != KeyIdMode::Implicit) {
        size += 1; // Key Index
        if (key_mode == KeyIdMode::KeySource4Index) {
            size += 4;
        } else if (key_mode == KeyIdMode::KeySource8Index) {
            size += 8;
        }
    }
    return size;
}

Status AuxSecurityHeader::encode_into(Bytes& output) const {
    if (key_mode == KeyIdMode::KeySource4Index && key_source.size() != 4) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "KeySource4Index requires a 4-byte key source");
    }
    if (key_mode == KeyIdMode::KeySource8Index && key_source.size() != 8) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "KeySource8Index requires an 8-byte key source");
    }
    if (key_mode == KeyIdMode::KeyIndex && !key_source.empty()) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "KeyIndex mode must not carry a key source");
    }

    output.push_back(make_security_control(level, key_mode));
    if (key_mode == KeyIdMode::KeySource4Index || key_mode == KeyIdMode::KeySource8Index) {
        output.insert(output.end(), key_source.begin(), key_source.end());
    }
    if (key_mode != KeyIdMode::Implicit) {
        output.push_back(static_cast<Byte>(key_index));
    }
    return Status::success();
}

Bytes AuxSecurityHeader::encode() const {
    Bytes output;
    const Status status = encode_into(output);
    if (!status.ok()) {
        return {};
    }
    return output;
}

Result<DecodedSecurityHeader> decode_aux_security_header(ByteSpan data) {
    if (data.empty()) {
        return Result<DecodedSecurityHeader>(
            Status::failure(ErrorCode::MalformedSecurityHeader, "missing Security Control octet"));
    }

    DecodedSecurityHeader decoded;
    AuxSecurityHeader& header = decoded.header;
    header.control_raw = data[0];
    header.level = static_cast<SecurityLevel>(header.control_raw & 0x07u);
    header.key_mode = static_cast<KeyIdMode>((header.control_raw >> 3) & 0x03u);

    std::size_t position = 1;
    const auto need = [&](std::size_t count) -> bool {
        return position + count <= data.size();
    };

    switch (header.key_mode) {
        case KeyIdMode::Implicit:
            break;

        case KeyIdMode::KeyIndex:
            if (!need(1)) {
                return Result<DecodedSecurityHeader>(
                    Status::failure(ErrorCode::MalformedSecurityHeader, "truncated Key Index"));
            }
            header.key_index = data[position++];
            break;

        case KeyIdMode::KeySource4Index:
            if (!need(4 + 1)) {
                return Result<DecodedSecurityHeader>(
                    Status::failure(ErrorCode::MalformedSecurityHeader,
                                    "truncated 4-byte Key Source / Key Index"));
            }
            header.key_source.assign(data.begin() + static_cast<std::ptrdiff_t>(position),
                                      data.begin() + static_cast<std::ptrdiff_t>(position + 4));
            position += 4;
            header.key_index = data[position++];
            break;

        case KeyIdMode::KeySource8Index:
            if (!need(8 + 1)) {
                return Result<DecodedSecurityHeader>(
                    Status::failure(ErrorCode::MalformedSecurityHeader,
                                    "truncated 8-byte Key Source / Key Index"));
            }
            header.key_source.assign(data.begin() + static_cast<std::ptrdiff_t>(position),
                                      data.begin() + static_cast<std::ptrdiff_t>(position + 8));
            position += 8;
            header.key_index = data[position++];
            break;
    }

    decoded.consumed = position;
    return Result<DecodedSecurityHeader>(std::move(decoded));
}

} // namespace isa100
