#ifndef MPTCP_RFC8684_HPP
#define MPTCP_RFC8684_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace mptcp {
namespace rfc8684 {

inline constexpr std::uint8_t option_kind = 30U;

inline constexpr std::uint8_t subtype_dss = 0x2U;
inline constexpr std::uint8_t subtype_add_addr = 0x3U;
inline constexpr std::uint8_t subtype_remove_addr = 0x4U;
inline constexpr std::uint8_t subtype_mp_fail = 0x6U;

inline constexpr std::uint8_t dss_flag_data_fin = 0x10U;
inline constexpr std::uint8_t dss_flag_dsn_64 = 0x08U;
inline constexpr std::uint8_t dss_flag_has_dsn = 0x04U;
inline constexpr std::uint8_t dss_flag_has_ack = 0x02U;
inline constexpr std::uint8_t dss_flag_ack_64 = 0x01U;
inline constexpr std::uint8_t dss_flag_mask = 0x1FU;

inline constexpr std::uint8_t add_addr_flag_echo = 0x08U;

enum class CodecError {
    none = 0,
    truncated,
    invalid_kind,
    invalid_length,
    invalid_subtype,
    reserved_bits_nonzero,
    inconsistent_flags,
    empty_option,
    invalid_mapping_length,
    invalid_address,
    unsupported_address_length,
    unsupported_hmac_length
};

struct DssOption {
    bool data_fin = false;

    bool data_ack_present = false;
    bool data_ack_64 = false;
    std::uint64_t data_ack = 0U;

    bool data_sequence_present = false;
    bool data_sequence_64 = false;
    std::uint64_t data_sequence_number = 0U;

    std::uint32_t subflow_sequence_number = 0U;
    std::uint16_t data_level_length = 0U;

    bool checksum_present = false;
    std::uint16_t checksum = 0U;

    bool has_mapping() const noexcept
    {
        return data_sequence_present;
    }

    bool infinite_mapping() const noexcept
    {
        return data_sequence_present && data_level_length == 0U;
    }

    std::size_t mapped_payload_length() const noexcept
    {
        if (!data_sequence_present || data_level_length == 0U) {
            return 0U;
        }
        const std::size_t length = static_cast<std::size_t>(data_level_length);
        return data_fin ? length - 1U : length;
    }
};

struct DssEncodeResult {
    CodecError error = CodecError::none;
    std::vector<std::uint8_t> bytes;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

struct DssDecodeResult {
    CodecError error = CodecError::none;
    DssOption option;
    std::size_t consumed = 0U;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

inline CodecError validate_dss(const DssOption& option) noexcept
{
    if (!option.data_ack_present && option.data_ack_64) {
        return CodecError::inconsistent_flags;
    }
    if (!option.data_sequence_present) {
        if (option.data_sequence_64 || option.data_fin ||
            option.data_level_length != 0U || option.checksum_present ||
            option.subflow_sequence_number != 0U) {
            return CodecError::inconsistent_flags;
        }
    } else {
        if (option.data_fin && option.data_level_length == 0U) {
            return CodecError::invalid_mapping_length;
        }
    }
    if (!option.data_ack_present && !option.data_sequence_present &&
        !option.data_fin) {
        return CodecError::empty_option;
    }
    return CodecError::none;
}

inline DssEncodeResult encode_dss(const DssOption& option)
{
    DssEncodeResult result;
    result.error = validate_dss(option);
    if (result.error != CodecError::none) {
        return result;
    }

    const std::size_t ack_bytes =
        option.data_ack_present ? (option.data_ack_64 ? 8U : 4U) : 0U;
    const std::size_t dsn_bytes =
        option.data_sequence_present
            ? (option.data_sequence_64 ? 8U : 4U)
            : 0U;
    const std::size_t mapping_bytes =
        option.data_sequence_present ? (dsn_bytes + 6U) : 0U;
    const std::size_t checksum_bytes = option.checksum_present ? 2U : 0U;
    const std::size_t total = 4U + ack_bytes + mapping_bytes + checksum_bytes;

    if (total > 28U) {
        result.error = CodecError::invalid_length;
        return result;
    }

    result.bytes.reserve(total);
    result.bytes.push_back(option_kind);
    result.bytes.push_back(static_cast<std::uint8_t>(total));
    result.bytes.push_back(
        static_cast<std::uint8_t>(subtype_dss << 4U));

    std::uint8_t flags = 0U;
    if (option.data_fin) {
        flags = static_cast<std::uint8_t>(flags | dss_flag_data_fin);
    }
    if (option.data_sequence_present) {
        flags = static_cast<std::uint8_t>(flags | dss_flag_has_dsn);
        if (option.data_sequence_64) {
            flags = static_cast<std::uint8_t>(flags | dss_flag_dsn_64);
        }
    }
    if (option.data_ack_present) {
        flags = static_cast<std::uint8_t>(flags | dss_flag_has_ack);
        if (option.data_ack_64) {
            flags = static_cast<std::uint8_t>(flags | dss_flag_ack_64);
        }
    }
    result.bytes.push_back(flags);

    const auto put_u32 = [&result](std::uint32_t value) {
        result.bytes.push_back(
            static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
        result.bytes.push_back(
            static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
        result.bytes.push_back(
            static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        result.bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    };
    const auto put_u64 = [&put_u32](std::uint64_t value) {
        put_u32(static_cast<std::uint32_t>(value >> 32U));
        put_u32(static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    };
    const auto put_u16 = [&result](std::uint16_t value) {
        result.bytes.push_back(
            static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        result.bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    };

    if (option.data_ack_present) {
        if (option.data_ack_64) {
            put_u64(option.data_ack);
        } else {
            put_u32(static_cast<std::uint32_t>(option.data_ack & 0xFFFFFFFFULL));
        }
    }
    if (option.data_sequence_present) {
        if (option.data_sequence_64) {
            put_u64(option.data_sequence_number);
        } else {
            put_u32(static_cast<std::uint32_t>(
                option.data_sequence_number & 0xFFFFFFFFULL));
        }
        put_u32(option.subflow_sequence_number);
        put_u16(option.data_level_length);
    }
    if (option.checksum_present) {
        put_u16(option.checksum);
    }
    return result;
}

inline DssDecodeResult decode_dss(const std::uint8_t* data,
                                  std::size_t size)
{
    DssDecodeResult result;
    if (data == nullptr || size < 4U) {
        result.error = CodecError::truncated;
        return result;
    }
    if (data[0] != option_kind) {
        result.error = CodecError::invalid_kind;
        return result;
    }

    const std::size_t declared = static_cast<std::size_t>(data[1]);
    if (declared < 4U || declared > 28U || declared > size) {
        result.error =
            declared > size ? CodecError::truncated : CodecError::invalid_length;
        return result;
    }

    if ((data[2] >> 4U) != subtype_dss) {
        result.error = CodecError::invalid_subtype;
        return result;
    }
    if ((data[2] & 0x0FU) != 0U) {
        result.error = CodecError::reserved_bits_nonzero;
        return result;
    }
    if ((data[3] & static_cast<std::uint8_t>(~dss_flag_mask)) != 0U) {
        result.error = CodecError::reserved_bits_nonzero;
        return result;
    }

    DssOption option;
    const std::uint8_t flags = data[3];
    option.data_fin = (flags & dss_flag_data_fin) != 0U;
    option.data_sequence_present = (flags & dss_flag_has_dsn) != 0U;
    option.data_sequence_64 = (flags & dss_flag_dsn_64) != 0U;
    option.data_ack_present = (flags & dss_flag_has_ack) != 0U;
    option.data_ack_64 = (flags & dss_flag_ack_64) != 0U;

    std::size_t offset = 4U;
    const auto get_u16 = [&data, &offset, declared](
                             std::uint16_t& value) -> bool {
        if (offset > declared || declared - offset < 2U) {
            return false;
        }
        value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[offset]) << 8U) |
            static_cast<std::uint16_t>(data[offset + 1U]));
        offset += 2U;
        return true;
    };
    const auto get_u32 = [&data, &offset, declared](
                             std::uint32_t& value) -> bool {
        if (offset > declared || declared - offset < 4U) {
            return false;
        }
        value = (static_cast<std::uint32_t>(data[offset]) << 24U) |
                (static_cast<std::uint32_t>(data[offset + 1U]) << 16U) |
                (static_cast<std::uint32_t>(data[offset + 2U]) << 8U) |
                static_cast<std::uint32_t>(data[offset + 3U]);
        offset += 4U;
        return true;
    };
    const auto get_u64 = [&get_u32](std::uint64_t& value) -> bool {
        std::uint32_t high = 0U;
        std::uint32_t low = 0U;
        if (!get_u32(high) || !get_u32(low)) {
            return false;
        }
        value = (static_cast<std::uint64_t>(high) << 32U) |
                static_cast<std::uint64_t>(low);
        return true;
    };

    if (option.data_ack_present) {
        if (option.data_ack_64) {
            if (!get_u64(option.data_ack)) {
                result.error = CodecError::truncated;
                return result;
            }
        } else {
            std::uint32_t ack32 = 0U;
            if (!get_u32(ack32)) {
                result.error = CodecError::truncated;
                return result;
            }
            option.data_ack = static_cast<std::uint64_t>(ack32);
        }
    }

    if (option.data_sequence_present) {
        if (option.data_sequence_64) {
            if (!get_u64(option.data_sequence_number)) {
                result.error = CodecError::truncated;
                return result;
            }
        } else {
            std::uint32_t dsn32 = 0U;
            if (!get_u32(dsn32)) {
                result.error = CodecError::truncated;
                return result;
            }
            option.data_sequence_number = static_cast<std::uint64_t>(dsn32);
        }
        if (offset > declared || declared - offset < 6U) {
            result.error = CodecError::truncated;
            return result;
        }
        if (!get_u32(option.subflow_sequence_number) ||
            !get_u16(option.data_level_length)) {
            result.error = CodecError::truncated;
            return result;
        }
    }

    const std::size_t remaining = declared - offset;
    if (option.data_sequence_present) {
        if (remaining == 2U) {
            option.checksum_present = true;
            if (!get_u16(option.checksum)) {
                result.error = CodecError::truncated;
                return result;
            }
        } else if (remaining != 0U) {
            result.error = CodecError::invalid_length;
            return result;
        }
    } else if (remaining != 0U) {
        result.error = CodecError::invalid_length;
        return result;
    }

    const CodecError validation = validate_dss(option);
    if (validation != CodecError::none) {
        result.error = validation;
        return result;
    }

    result.option = option;
    result.consumed = declared;
    return result;
}

inline DssDecodeResult decode_dss(const std::vector<std::uint8_t>& bytes)
{
    return decode_dss(bytes.data(), bytes.size());
}

inline std::uint16_t rfc1071_checksum(const std::uint8_t* data,
                                     std::size_t size,
                                     std::uint16_t initial = 0U)
{
    std::uint32_t sum = static_cast<std::uint32_t>(initial);
    std::size_t index = 0U;
    while (size - index >= 2U) {
        sum += (static_cast<std::uint32_t>(data[index]) << 8U) |
               static_cast<std::uint32_t>(data[index + 1U]);
        index += 2U;
    }
    if (index < size) {
        sum += static_cast<std::uint32_t>(data[index]) << 8U;
    }
    while ((sum >> 16U) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16U);
    }
    return static_cast<std::uint16_t>((~sum) & 0xFFFFU);
}

inline std::vector<std::uint8_t> dss_checksum_pseudo_header(
    std::uint64_t data_sequence_number,
    std::uint32_t subflow_sequence_number,
    std::uint16_t data_level_length)
{
    std::vector<std::uint8_t> header(16U, 0U);
    for (std::size_t index = 0U; index < 8U; ++index) {
        const unsigned int shift =
            static_cast<unsigned int>((7U - index) * 8U);
        header[index] = static_cast<std::uint8_t>(
            (data_sequence_number >> shift) & 0xFFULL);
    }
    for (std::size_t index = 0U; index < 4U; ++index) {
        const unsigned int shift =
            static_cast<unsigned int>((3U - index) * 8U);
        header[8U + index] = static_cast<std::uint8_t>(
            (subflow_sequence_number >> shift) & 0xFFU);
    }
    header[12U] =
        static_cast<std::uint8_t>((data_level_length >> 8U) & 0xFFU);
    header[13U] = static_cast<std::uint8_t>(data_level_length & 0xFFU);
    return header;
}

inline std::uint16_t dss_checksum(std::uint64_t data_sequence_number,
                                  std::uint32_t subflow_sequence_number,
                                  std::uint16_t data_level_length,
                                  const std::uint8_t* payload,
                                  std::size_t payload_size)
{
    const std::vector<std::uint8_t> header = dss_checksum_pseudo_header(
        data_sequence_number, subflow_sequence_number, data_level_length);
    std::vector<std::uint8_t> covered;
    covered.reserve(header.size() + payload_size);
    covered.insert(covered.end(), header.begin(), header.end());
    if (payload != nullptr && payload_size != 0U) {
        covered.insert(covered.end(), payload, payload + payload_size);
    }
    return rfc1071_checksum(covered.data(), covered.size());
}

inline bool dss_checksum_matches(const DssOption& option,
                                 const std::uint8_t* payload,
                                 std::size_t payload_size)
{
    if (!option.checksum_present || !option.data_sequence_present) {
        return false;
    }
    return dss_checksum(option.data_sequence_number,
                        option.subflow_sequence_number,
                        option.data_level_length, payload,
                        payload_size) == option.checksum;
}

struct MpFailOption {
    std::uint64_t data_sequence_number = 0U;
};

struct MpFailEncodeResult {
    CodecError error = CodecError::none;
    std::vector<std::uint8_t> bytes;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

struct MpFailDecodeResult {
    CodecError error = CodecError::none;
    MpFailOption option;
    std::size_t consumed = 0U;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

inline MpFailEncodeResult encode_mp_fail(const MpFailOption& option)
{
    MpFailEncodeResult result;
    result.bytes.reserve(12U);
    result.bytes.push_back(option_kind);
    result.bytes.push_back(12U);
    result.bytes.push_back(
        static_cast<std::uint8_t>(subtype_mp_fail << 4U));
    result.bytes.push_back(0U);
    for (std::size_t index = 0U; index < 8U; ++index) {
        const unsigned int shift =
            static_cast<unsigned int>((7U - index) * 8U);
        result.bytes.push_back(static_cast<std::uint8_t>(
            (option.data_sequence_number >> shift) & 0xFFULL));
    }
    return result;
}

inline MpFailDecodeResult decode_mp_fail(const std::uint8_t* data,
                                         std::size_t size)
{
    MpFailDecodeResult result;
    if (data == nullptr || size < 12U) {
        result.error = CodecError::truncated;
        return result;
    }
    if (data[0] != option_kind) {
        result.error = CodecError::invalid_kind;
        return result;
    }
    if (data[1] != 12U) {
        result.error = CodecError::invalid_length;
        return result;
    }
    if ((data[2] >> 4U) != subtype_mp_fail || (data[2] & 0x0FU) != 0U ||
        data[3] != 0U) {
        result.error = CodecError::reserved_bits_nonzero;
        return result;
    }
    std::uint64_t dsn = 0U;
    for (std::size_t index = 0U; index < 8U; ++index) {
        dsn = (dsn << 8U) |
              static_cast<std::uint64_t>(data[4U + index]);
    }
    result.option.data_sequence_number = dsn;
    result.consumed = 12U;
    return result;
}

inline MpFailDecodeResult decode_mp_fail(
    const std::vector<std::uint8_t>& bytes)
{
    return decode_mp_fail(bytes.data(), bytes.size());
}

struct AddAddrOption {
    bool echo = false;
    std::uint8_t address_id = 0U;
    std::vector<std::uint8_t> address;
    bool port_present = false;
    std::uint16_t port = 0U;
    bool hmac_present = false;
    std::vector<std::uint8_t> hmac;
};

struct AddAddrEncodeResult {
    CodecError error = CodecError::none;
    std::vector<std::uint8_t> bytes;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

struct AddAddrDecodeResult {
    CodecError error = CodecError::none;
    AddAddrOption option;
    std::size_t consumed = 0U;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

inline CodecError validate_add_addr(const AddAddrOption& option) noexcept
{
    if (option.address.size() != 4U && option.address.size() != 16U) {
        return CodecError::unsupported_address_length;
    }
    if (option.hmac_present) {
        if (option.hmac.size() != 8U) {
            return CodecError::unsupported_hmac_length;
        }
    } else if (!option.hmac.empty()) {
        return CodecError::inconsistent_flags;
    }
    const std::size_t total = 4U + option.address.size() +
        (option.port_present ? 2U : 0U) + option.hmac.size();
    if (total > 255U) {
        return CodecError::invalid_length;
    }
    return CodecError::none;
}

inline AddAddrEncodeResult encode_add_addr(const AddAddrOption& option)
{
    AddAddrEncodeResult result;
    result.error = validate_add_addr(option);
    if (result.error != CodecError::none) {
        return result;
    }
    const std::size_t total = 4U + option.address.size() +
        (option.port_present ? 2U : 0U) + option.hmac.size();
    result.bytes.reserve(total);
    result.bytes.push_back(option_kind);
    result.bytes.push_back(static_cast<std::uint8_t>(total));
    std::uint8_t flags = static_cast<std::uint8_t>(subtype_add_addr << 4U);
    if (option.echo) {
        flags = static_cast<std::uint8_t>(flags | add_addr_flag_echo);
    }
    result.bytes.push_back(flags);
    result.bytes.push_back(option.address_id);
    result.bytes.insert(result.bytes.end(), option.address.begin(),
                        option.address.end());
    if (option.port_present) {
        result.bytes.push_back(
            static_cast<std::uint8_t>((option.port >> 8U) & 0xFFU));
        result.bytes.push_back(
            static_cast<std::uint8_t>(option.port & 0xFFU));
    }
    result.bytes.insert(result.bytes.end(), option.hmac.begin(),
                        option.hmac.end());
    return result;
}

inline AddAddrDecodeResult decode_add_addr(const std::uint8_t* data,
                                           std::size_t size)
{
    AddAddrDecodeResult result;
    if (data == nullptr || size < 4U) {
        result.error = CodecError::truncated;
        return result;
    }
    if (data[0] != option_kind) {
        result.error = CodecError::invalid_kind;
        return result;
    }
    const std::size_t declared = static_cast<std::size_t>(data[1]);
    if (declared < 8U || declared > 255U || declared > size) {
        result.error =
            declared > size ? CodecError::truncated : CodecError::invalid_length;
        return result;
    }
    if ((data[2] >> 4U) != subtype_add_addr) {
        result.error = CodecError::invalid_subtype;
        return result;
    }
    if ((data[2] & 0x07U) != 0U) {
        result.error = CodecError::reserved_bits_nonzero;
        return result;
    }

    AddAddrOption option;
    option.echo = (data[2] & add_addr_flag_echo) != 0U;
    option.address_id = data[3];

    const std::size_t body = declared - 4U;
    std::size_t address_size = 0U;
    if (body == 4U || body == 6U || body == 12U || body == 14U) {
        address_size = 4U;
    } else if (body == 16U || body == 18U || body == 24U ||
               body == 26U) {
        address_size = 16U;
    }
    if (address_size == 0U) {
        result.error = CodecError::unsupported_address_length;
        return result;
    }
    if (body < address_size || body - address_size == 1U) {
        result.error = CodecError::invalid_length;
        return result;
    }

    option.address.assign(data + 4U, data + 4U + address_size);
    std::size_t offset = 4U + address_size;
    const std::size_t tail = declared - offset;
    if (tail == 2U || tail == 10U) {
        option.port_present = true;
        option.port = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[offset]) << 8U) |
            static_cast<std::uint16_t>(data[offset + 1U]));
        offset += 2U;
    }
    const std::size_t hmac_size = declared - offset;
    if (hmac_size != 0U) {
        option.hmac_present = true;
        option.hmac.assign(data + offset, data + offset + hmac_size);
    }
    const CodecError validation = validate_add_addr(option);
    if (validation != CodecError::none) {
        result.error = validation;
        return result;
    }
    result.option = option;
    result.consumed = declared;
    return result;
}

inline AddAddrDecodeResult decode_add_addr(
    const std::vector<std::uint8_t>& bytes)
{
    return decode_add_addr(bytes.data(), bytes.size());
}

struct RemoveAddrOption {
    std::vector<std::uint8_t> address_ids;
};

struct RemoveAddrEncodeResult {
    CodecError error = CodecError::none;
    std::vector<std::uint8_t> bytes;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

struct RemoveAddrDecodeResult {
    CodecError error = CodecError::none;
    RemoveAddrOption option;
    std::size_t consumed = 0U;

    bool ok() const noexcept
    {
        return error == CodecError::none;
    }
};

inline RemoveAddrEncodeResult encode_remove_addr(
    const RemoveAddrOption& option)
{
    RemoveAddrEncodeResult result;
    if (option.address_ids.empty() || option.address_ids.size() > 251U) {
        result.error = CodecError::invalid_address;
        return result;
    }
    const std::size_t total = 4U + option.address_ids.size();
    result.bytes.reserve(total);
    result.bytes.push_back(option_kind);
    result.bytes.push_back(static_cast<std::uint8_t>(total));
    result.bytes.push_back(
        static_cast<std::uint8_t>(subtype_remove_addr << 4U));
    result.bytes.push_back(0U);
    result.bytes.insert(result.bytes.end(), option.address_ids.begin(),
                        option.address_ids.end());
    return result;
}

inline RemoveAddrDecodeResult decode_remove_addr(const std::uint8_t* data,
                                                 std::size_t size)
{
    RemoveAddrDecodeResult result;
    if (data == nullptr || size < 5U) {
        result.error = CodecError::truncated;
        return result;
    }
    if (data[0] != option_kind) {
        result.error = CodecError::invalid_kind;
        return result;
    }
    const std::size_t declared = static_cast<std::size_t>(data[1]);
    if (declared < 5U || declared > 255U || declared > size) {
        result.error =
            declared > size ? CodecError::truncated : CodecError::invalid_length;
        return result;
    }
    if ((data[2] >> 4U) != subtype_remove_addr) {
        result.error = CodecError::invalid_subtype;
        return result;
    }
    if ((data[2] & 0x0FU) != 0U || data[3] != 0U) {
        result.error = CodecError::reserved_bits_nonzero;
        return result;
    }
    result.option.address_ids.assign(data + 4U, data + declared);
    result.consumed = declared;
    return result;
}

inline RemoveAddrDecodeResult decode_remove_addr(
    const std::vector<std::uint8_t>& bytes)
{
    return decode_remove_addr(bytes.data(), bytes.size());
}

enum class AddressRole {
    local,
    remote
};

struct AddressInfo {
    std::uint8_t address_id = 0U;
    std::vector<std::uint8_t> address;
    bool port_present = false;
    std::uint16_t port = 0U;
    AddressRole role = AddressRole::local;
    bool confirmed = false;
};

enum class AddressUpdate {
    added,
    updated,
    removed,
    invalid_id,
    already_exists,
    not_found
};

class AddressRegistry {
public:
    AddressUpdate add(const AddressInfo& info)
    {
        if (info.address_id == 0U ||
            (info.address.size() != 4U && info.address.size() != 16U)) {
            return AddressUpdate::invalid_id;
        }
        auto& table = table_for(info.role);
        const auto existing = table.find(info.address_id);
        if (existing != table.end()) {
            if (existing->second.address != info.address ||
                existing->second.port_present != info.port_present ||
                existing->second.port != info.port) {
                existing->second = info;
                return AddressUpdate::updated;
            }
            return AddressUpdate::already_exists;
        }
        table.emplace(info.address_id, info);
        return AddressUpdate::added;
    }

    AddressUpdate remove(AddressRole role, std::uint8_t address_id)
    {
        if (address_id == 0U) {
            return AddressUpdate::invalid_id;
        }
        auto& table = table_for(role);
        const auto erased = table.erase(address_id);
        return erased == 0U ? AddressUpdate::not_found : AddressUpdate::removed;
    }

    const AddressInfo* find(AddressRole role, std::uint8_t address_id) const
    {
        const auto& table = table_for(role);
        const auto it = table.find(address_id);
        return it == table.end() ? nullptr : &it->second;
    }

    std::optional<AddressInfo> remove_by_id(std::uint8_t address_id)
    {
        for (AddressRole role : {AddressRole::local, AddressRole::remote}) {
            auto& table = table_for(role);
            const auto it = table.find(address_id);
            if (it != table.end()) {
                const AddressInfo removed = it->second;
                table.erase(it);
                return removed;
            }
        }
        return std::nullopt;
    }

    std::size_t size(AddressRole role) const
    {
        return table_for(role).size();
    }

private:
    std::map<std::uint8_t, AddressInfo>& table_for(AddressRole role)
    {
        return role == AddressRole::local ? local_ : remote_;
    }

    const std::map<std::uint8_t, AddressInfo>& table_for(
        AddressRole role) const
    {
        return role == AddressRole::local ? local_ : remote_;
    }

    std::map<std::uint8_t, AddressInfo> local_;
    std::map<std::uint8_t, AddressInfo> remote_;
};

} // namespace rfc8684

using rfc8684::AddressInfo;
using rfc8684::AddressRegistry;
using rfc8684::AddressRole;
using rfc8684::AddressUpdate;
using rfc8684::AddAddrDecodeResult;
using rfc8684::AddAddrEncodeResult;
using rfc8684::AddAddrOption;
using rfc8684::CodecError;
using rfc8684::DssDecodeResult;
using rfc8684::DssEncodeResult;
using rfc8684::DssOption;
using rfc8684::MpFailDecodeResult;
using rfc8684::MpFailEncodeResult;
using rfc8684::MpFailOption;
using rfc8684::RemoveAddrDecodeResult;
using rfc8684::RemoveAddrEncodeResult;
using rfc8684::RemoveAddrOption;
using rfc8684::decode_add_addr;
using rfc8684::decode_dss;
using rfc8684::decode_mp_fail;
using rfc8684::decode_remove_addr;
using rfc8684::dss_checksum;
using rfc8684::dss_checksum_matches;
using rfc8684::encode_add_addr;
using rfc8684::encode_dss;
using rfc8684::encode_mp_fail;
using rfc8684::encode_remove_addr;
using rfc8684::rfc1071_checksum;
using rfc8684::validate_dss;

} // namespace mptcp

#endif
