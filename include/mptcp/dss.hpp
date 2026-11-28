#pragma once

#include "mptcp/byte_view.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mptcp {

inline constexpr std::uint8_t kMptcpOptionKind = 30U;
inline constexpr std::uint8_t kDssSubtype = 0x2U;
inline constexpr std::uint8_t kMpPrioSubtype = 0x5U;
inline constexpr std::uint8_t kMpFailSubtype = 0x6U;

/// Flag bits in the fourth byte of a DSS option.
inline constexpr std::uint8_t kDssFlagDataAck = 0x01U;  // A
inline constexpr std::uint8_t kDssFlagDataAck64 = 0x02U;  // a
inline constexpr std::uint8_t kDssFlagDsn = 0x04U;  // M
inline constexpr std::uint8_t kDssFlagDsn64 = 0x08U;  // m
inline constexpr std::uint8_t kDssFlagDataFin = 0x10U;  // F

/// Decoded RFC 8684 DSS option.  The reserved bits are retained so that a
/// decode/encode round trip is bit-exact (important for checksum validation).
struct DssOption {
    bool has_data_ack = false;
    bool data_ack_64 = false;
    bool has_dsn = false;
    bool dsn_64 = false;
    bool data_fin = false;
    bool has_checksum = false;
    std::uint8_t reserved = 0;
    std::uint8_t reserved_flags = 0;
    std::uint64_t data_ack = 0;
    std::uint64_t dsn = 0;
    std::uint32_t ssn = 0;
    std::uint16_t data_level_length = 0;
    std::uint16_t checksum = 0;

    [[nodiscard]] bool valid() const noexcept;
};

/// A single data-level mapping carried by a DSS option.
struct DssMapping {
    std::uint64_t dsn = 0;
    std::uint32_t ssn = 0;
    std::uint16_t data_level_length = 0;
    bool data_fin = false;

    /// Number of real payload octets in the mapping.  A DATA_FIN consumes one
    /// virtual DSN/SSN position, so it is excluded from the payload length.
    [[nodiscard]] constexpr std::uint32_t payload_length() const noexcept {
        const std::uint32_t total = data_level_length;
        return data_fin ? (total == 0U ? 0U : total - 1U) : total;
    }
};

enum class DssDecodeStatus {
    Ok,
    Truncated,
    WrongKind,
    WrongSubtype,
    BadLength,
    InvalidFlags
};

struct DssDecodeResult {
    DssDecodeStatus status = DssDecodeStatus::Ok;
    DssOption option{};
    std::size_t consumed = 0;

    [[nodiscard]] bool ok() const noexcept { return status == DssDecodeStatus::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

/// Encode a complete DSS option including Kind and Length.  Throws
/// std::invalid_argument when the option is internally inconsistent (for
/// example an 'a' flag without 'A', or DATA_FIN without a mapping).
[[nodiscard]] std::vector<std::uint8_t> encode_dss(const DssOption& option);

/// Decode one DSS option from the beginning of `bytes`.  `bytes` may contain
/// subsequent TCP options; only Length octets are consumed.
[[nodiscard]] DssDecodeResult decode_dss(ByteView bytes) noexcept;
inline DssDecodeResult decode_dss(const std::vector<std::uint8_t>& bytes) noexcept {
    return decode_dss(ByteView(bytes));
}

/// RFC 8684 DSS checksum: one's-complement sum over the complete DSS option
/// with the checksum field zeroed, followed by the data being protected.  The
/// option is re-encoded with has_checksum=true for the calculation.
[[nodiscard]] std::uint16_t compute_dss_checksum(const DssOption& option,
                                                 ByteView protected_data);

[[nodiscard]] bool verify_dss_checksum(const DssOption& option,
                                       ByteView protected_data) noexcept;

[[nodiscard]] DssMapping mapping_from_option(const DssOption& option) noexcept;

/// Build a DSS option carrying a mapping.  `data_ack` is only included when
/// include_data_ack is true.
[[nodiscard]] DssOption make_dss_mapping(const DssMapping& mapping,
                                         bool include_data_ack = false,
                                         std::uint64_t data_ack = 0,
                                         bool data_ack_64 = false);

}  // namespace mptcp
