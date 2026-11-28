#include "mptcp/dss.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace mptcp {
namespace {

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        const auto byte = static_cast<std::uint8_t>(
            (value >> static_cast<unsigned>(shift)) & 0xFFU);
        out.push_back(byte);
    }
}

[[nodiscard]] std::uint16_t read_u16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8U) |
        static_cast<std::uint16_t>(p[1]));
}

[[nodiscard]] std::uint32_t read_u32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24U) |
           (static_cast<std::uint32_t>(p[1]) << 16U) |
           (static_cast<std::uint32_t>(p[2]) << 8U) |
           static_cast<std::uint32_t>(p[3]);
}

[[nodiscard]] std::uint64_t read_u64(const std::uint8_t* p) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(p[i]);
    }
    return value;
}

[[nodiscard]] std::size_t encoded_length(const DssOption& option) noexcept {
    std::size_t length = 4U;
    if (option.has_data_ack) {
        length += option.data_ack_64 ? 8U : 4U;
    }
    if (option.has_dsn) {
        length += option.dsn_64 ? 8U : 4U;
        length += 6U;  // SSN (4) + Data-Level Length (2)
        if (option.has_checksum) {
            length += 2U;
        }
    }
    return length;
}

[[nodiscard]] std::uint32_t checksum_accumulate(std::uint32_t sum,
                                                std::uint16_t word) noexcept {
    sum += static_cast<std::uint32_t>(word);
    while ((sum >> 16U) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16U);
    }
    return sum;
}

}  // namespace

bool DssOption::valid() const noexcept {
    if (data_ack_64 && !has_data_ack) {
        return false;
    }
    if (dsn_64 && !has_dsn) {
        return false;
    }
    if (data_fin && !has_dsn) {
        return false;
    }
    if (data_fin && data_level_length == 0U) {
        return false;
    }
    if (has_checksum && !has_dsn) {
        return false;
    }
    if (!has_data_ack && !has_dsn) {
        return false;
    }
    return true;
}

std::vector<std::uint8_t> encode_dss(const DssOption& option) {
    if (!option.valid()) {
        throw std::invalid_argument("inconsistent RFC 8684 DSS option");
    }

    const std::size_t length = encoded_length(option);
    if (length > 255U) {
        throw std::invalid_argument("DSS option exceeds 255 octets");
    }

    std::vector<std::uint8_t> out;
    out.reserve(length);
    out.push_back(kMptcpOptionKind);
    out.push_back(static_cast<std::uint8_t>(length));
    out.push_back(static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(kDssSubtype) << 4U) |
        (option.reserved & 0x0FU)));

    std::uint8_t flags = 0;
    if (option.has_data_ack) {
        flags = static_cast<std::uint8_t>(flags | kDssFlagDataAck);
    }
    if (option.data_ack_64) {
        flags = static_cast<std::uint8_t>(flags | kDssFlagDataAck64);
    }
    if (option.has_dsn) {
        flags = static_cast<std::uint8_t>(flags | kDssFlagDsn);
    }
    if (option.dsn_64) {
        flags = static_cast<std::uint8_t>(flags | kDssFlagDsn64);
    }
    if (option.data_fin) {
        flags = static_cast<std::uint8_t>(flags | kDssFlagDataFin);
    }
    out.push_back(static_cast<std::uint8_t>((option.reserved_flags & 0xE0U) |
                                            flags));

    if (option.has_data_ack) {
        if (option.data_ack_64) {
            append_u64(out, option.data_ack);
        } else {
            append_u32(out, static_cast<std::uint32_t>(option.data_ack));
        }
    }

    if (option.has_dsn) {
        if (option.dsn_64) {
            append_u64(out, option.dsn);
        } else {
            append_u32(out, static_cast<std::uint32_t>(option.dsn));
        }
        append_u32(out, option.ssn);
        append_u16(out, option.data_level_length);
        if (option.has_checksum) {
            append_u16(out, option.checksum);
        }
    }

    return out;
}

DssDecodeResult decode_dss(ByteView bytes) noexcept {
    DssDecodeResult result{};

    if (bytes.size_bytes < 1U) {
        result.status = DssDecodeStatus::Truncated;
        return result;
    }
    if (bytes[0] != kMptcpOptionKind) {
        result.status = DssDecodeStatus::WrongKind;
        return result;
    }
    if (bytes.size_bytes < 2U) {
        result.status = DssDecodeStatus::Truncated;
        return result;
    }

    const std::size_t length = bytes[1];
    if (length < 4U) {
        result.status = DssDecodeStatus::BadLength;
        return result;
    }
    if (bytes.size_bytes < length) {
        result.status = DssDecodeStatus::Truncated;
        return result;
    }

    const std::uint8_t subtype = static_cast<std::uint8_t>(bytes[2] >> 4U);
    if (subtype != kDssSubtype) {
        result.status = DssDecodeStatus::WrongSubtype;
        return result;
    }

    DssOption option{};
    option.reserved = static_cast<std::uint8_t>(bytes[2] & 0x0FU);
    const std::uint8_t flags = bytes[3];
    option.reserved_flags = static_cast<std::uint8_t>(flags & 0xE0U);
    option.has_data_ack = (flags & kDssFlagDataAck) != 0U;
    option.data_ack_64 = (flags & kDssFlagDataAck64) != 0U;
    option.has_dsn = (flags & kDssFlagDsn) != 0U;
    option.dsn_64 = (flags & kDssFlagDsn64) != 0U;
    option.data_fin = (flags & kDssFlagDataFin) != 0U;

    if ((option.data_ack_64 && !option.has_data_ack) ||
        (option.dsn_64 && !option.has_dsn) ||
        (option.data_fin && !option.has_dsn)) {
        result.status = DssDecodeStatus::InvalidFlags;
        return result;
    }
    if (!option.has_data_ack && !option.has_dsn) {
        result.status = DssDecodeStatus::BadLength;
        return result;
    }

    std::size_t expected = 4U;
    if (option.has_data_ack) {
        expected += option.data_ack_64 ? 8U : 4U;
    }
    if (option.has_dsn) {
        expected += option.dsn_64 ? 8U : 4U;
        expected += 6U;
    }

    if (length == expected + 2U) {
        if (!option.has_dsn) {
            result.status = DssDecodeStatus::BadLength;
            return result;
        }
        option.has_checksum = true;
    } else if (length != expected) {
        result.status = DssDecodeStatus::BadLength;
        return result;
    }

    std::size_t offset = 4U;
    if (option.has_data_ack) {
        if (option.data_ack_64) {
            option.data_ack = read_u64(bytes.data_ptr + offset);
            offset += 8U;
        } else {
            option.data_ack = read_u32(bytes.data_ptr + offset);
            offset += 4U;
        }
    }

    if (option.has_dsn) {
        if (option.dsn_64) {
            option.dsn = read_u64(bytes.data_ptr + offset);
            offset += 8U;
        } else {
            option.dsn = read_u32(bytes.data_ptr + offset);
            offset += 4U;
        }
        option.ssn = read_u32(bytes.data_ptr + offset);
        offset += 4U;
        option.data_level_length = read_u16(bytes.data_ptr + offset);
        offset += 2U;
        if (option.has_checksum) {
            option.checksum = read_u16(bytes.data_ptr + offset);
            offset += 2U;
        }
    }

    if (option.data_fin && option.data_level_length == 0U) {
        result.status = DssDecodeStatus::BadLength;
        return result;
    }

    result.status = DssDecodeStatus::Ok;
    result.option = option;
    result.consumed = length;
    return result;
}

std::uint16_t compute_dss_checksum(const DssOption& option,
                                   ByteView protected_data) {
    DssOption checksum_option = option;
    checksum_option.has_checksum = true;
    checksum_option.checksum = 0;
    if (!checksum_option.has_dsn) {
        throw std::invalid_argument("DSS checksum requires a mapping");
    }

    const std::vector<std::uint8_t> encoded = encode_dss(checksum_option);
    std::uint32_t sum = 0;
    std::size_t index = 0;

    const auto add_byte_pair = [&sum](std::uint8_t high,
                                      std::uint8_t low) noexcept {
        const std::uint16_t word = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(high) << 8U) |
            static_cast<std::uint16_t>(low));
        sum = checksum_accumulate(sum, word);
    };

    while (index + 1U < encoded.size()) {
        add_byte_pair(encoded[index], encoded[index + 1U]);
        index += 2U;
    }

    std::size_t data_index = 0;
    if (index < encoded.size()) {
        if (data_index < protected_data.size_bytes) {
            add_byte_pair(encoded[index], protected_data[data_index]);
            ++data_index;
        } else {
            add_byte_pair(encoded[index], 0U);
        }
        ++index;
    }

    while (data_index + 1U < protected_data.size_bytes) {
        add_byte_pair(protected_data[data_index],
                      protected_data[data_index + 1U]);
        data_index += 2U;
    }
    if (data_index < protected_data.size_bytes) {
        add_byte_pair(protected_data[data_index], 0U);
    }

    return static_cast<std::uint16_t>(~sum & 0xFFFFU);
}

bool verify_dss_checksum(const DssOption& option,
                         ByteView protected_data) noexcept {
    if (!option.has_checksum || !option.has_dsn) {
        return false;
    }
    try {
        return compute_dss_checksum(option, protected_data) == option.checksum;
    } catch (...) {
        return false;
    }
}

DssMapping mapping_from_option(const DssOption& option) noexcept {
    DssMapping mapping{};
    if (!option.has_dsn) {
        return mapping;
    }
    mapping.dsn = option.dsn;
    mapping.ssn = option.ssn;
    mapping.data_level_length = option.data_level_length;
    mapping.data_fin = option.data_fin;
    return mapping;
}

DssOption make_dss_mapping(const DssMapping& mapping,
                           bool include_data_ack,
                           std::uint64_t data_ack,
                           bool data_ack_64) {
    DssOption option{};
    option.has_data_ack = include_data_ack;
    option.data_ack_64 = include_data_ack && data_ack_64;
    option.has_dsn = true;
    option.dsn_64 = mapping.dsn > 0xFFFFFFFFULL;
    option.data_fin = mapping.data_fin;
    option.data_ack = data_ack;
    option.dsn = mapping.dsn;
    option.ssn = mapping.ssn;
    option.data_level_length = mapping.data_level_length;
    return option;
}

}  // namespace mptcp
