// SPDX-License-Identifier: MIT
// IEEE 802.1AB (LLDP) TLV encoder/decoder, zero external dependencies, C++17.
//
// A TLV header is two octets: a 7-bit type followed by a 9-bit information
// string length. This module implements exact header packing for every
// standard TLV type (0..126) plus the organization-specific TLV (type 127,
// whose value begins with a 3-byte OUI and a one-byte organizationally
// defined subtype), and enforces the ordering rules for the three mandatory
// TLVs (Chassis ID, Port ID, TTL) described in 802.1AB clause 8.2.
#ifndef LLDP_TLV_CODEC_HPP
#define LLDP_TLV_CODEC_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lldp {

inline constexpr std::size_t kMaxTlvLength = 511;
inline constexpr std::uint8_t kMaxTlvType = 127;

// IEEE 802.1AB Table 8-1 / Table 8-2 TLV type assignments.
enum class TlvType : std::uint8_t {
    kEndOfLldpdu = 0,
    kChassisId = 1,
    kPortId = 2,
    kTimeToLive = 3,
    kPortDescription = 4,
    kSystemName = 5,
    kSystemDescription = 6,
    kSystemCapabilities = 7,
    kManagementAddress = 8,
    // 9..126 are reserved by the standard and are preserved verbatim.
    kOrganizationSpecific = 127,
};

// Chassis ID / Port ID subtype enumerations (802.1AB 8.5.2, 8.5.3).
enum class ChassisIdSubtype : std::uint8_t {
    kReserved = 0,
    kChassisComponent = 1,
    kInterfaceAlias = 2,
    kPortComponent = 3,
    kMacAddress = 4,
    kNetworkAddress = 5,
    kInterfaceName = 6,
    kLocallyAssigned = 7,
};

enum class PortIdSubtype : std::uint8_t {
    kReserved = 0,
    kInterfaceAlias = 1,
    kPortComponent = 2,
    kMacAddress = 3,
    kNetworkAddress = 4,
    kInterfaceName = 5,
    kAgentCircuitId = 6,
    kLocallyAssigned = 7,
};

struct ChassisId {
    std::uint8_t subtype = 0;
    std::vector<std::uint8_t> value;
};

struct PortId {
    std::uint8_t subtype = 0;
    std::vector<std::uint8_t> value;
};

struct SystemCapabilities {
    std::uint16_t supported = 0;
    std::uint16_t enabled = 0;
};

struct ManagementAddress {
    std::uint8_t management_address_subtype = 1; // IANA address family number
    std::vector<std::uint8_t> management_address;
    std::uint8_t interface_numbering_subtype = 2; // 1=unknown,2=ifIndex,3=system port
    std::uint32_t interface_number = 0;
    std::uint8_t object_identifier_length = 0;
    std::vector<std::uint8_t> object_identifier;
};

// Organization-specific TLV (type 127): 3-byte OUI + subtype + payload.
struct OrganizationSpecificTlv {
    std::uint8_t oui[3] = {0, 0, 0};
    std::uint8_t subtype = 0;
    std::vector<std::uint8_t> payload;
};

// A TLV whose type the standard reserves (9..126) or any TLV that this
// implementation does not model by name is retained byte-for-byte so that
// frames round-trip without information loss.
struct RawTlv {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> value;
};

struct LldpFrame {
    ChassisId chassis_id;
    PortId port_id;
    std::uint16_t ttl_seconds = 0;

    std::string port_description;
    bool has_port_description = false;
    std::string system_name;
    bool has_system_name = false;
    std::string system_description;
    bool has_system_description = false;

    SystemCapabilities system_capabilities{};
    bool has_system_capabilities = false;

    std::vector<ManagementAddress> management_addresses;
    std::vector<OrganizationSpecificTlv> organization_specific;
    std::vector<RawTlv> unknown_tlvs;
};

enum class DecodeError {
    kNone = 0,
    kTruncatedHeader,        // Fewer than two octets remain for a TLV header.
    kTruncatedValue,         // Declared length runs past the end of the frame.
    kMissingChassisId,       // First TLV was not Chassis ID.
    kMissingPortId,          // Chassis ID was not followed directly by Port ID.
    kMissingTtl,             // Port ID was not followed directly by TTL.
    kDuplicateChassisId,     // Mandatory TLV appeared more than once.
    kDuplicatePortId,
    kDuplicateTtl,
    kDuplicateOptional,      // Singleton optional TLV (4..7) repeated.
    kChassisIdMalformed,     // Empty value, bad subtype, or bad MAC length.
    kPortIdMalformed,
    kTtlMalformed,           // TTL value is not exactly two octets.
    kSystemCapabilitiesMalformed,
    kManagementAddressMalformed,
    kOrganizationSpecificMalformed, // Fewer than four octets (OUI+subtype).
    kTlvValueTooLong,        // Value exceeds 511 octets (unreachable on decode).
    kMissingEndOfLldpdu,     // Frame ended without an End Of LLDPDU TLV.
    kUnexpectedEndOfLldpdu,  // End TLV appeared before the mandatory three.
};

struct DecodeResult {
    DecodeError error = DecodeError::kNone;
    std::size_t offset = 0; // Header offset of the offending TLV, if any.

    explicit operator bool() const { return error == DecodeError::kNone; }
};

struct DecodeOptions {
    // Require an End Of LLDPDU TLV before the frame terminates. The standard
    // mandates it; the option exists only for diagnostic tooling.
    bool require_end_of_lldpdu = true;
};

const char* DecodeErrorName(DecodeError error) noexcept;

// Low-level primitives -----------------------------------------------------

// Writes the 16-bit TLV header (7-bit type, 9-bit length).
void AppendTlvHeader(std::vector<std::uint8_t>& out,
                     std::uint8_t type, std::uint16_t length);

// Writes a complete TLV (header + value). Returns false when the value does
// not fit in nine bits.
bool AppendTlv(std::vector<std::uint8_t>& out,
               std::uint8_t type,
               const std::uint8_t* value,
               std::size_t length);

inline bool AppendTlv(std::vector<std::uint8_t>& out,
                      std::uint8_t type,
                      const std::vector<std::uint8_t>& value) {
    return AppendTlv(out, type, value.data(), value.size());
}

// Bounds-checked cursor over a received byte string. All accessors fail
// closed: an over-read sets failed() and returns a zero value instead of
// touching memory outside the frame.
class FrameCursor {
public:
    FrameCursor(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool failed() const { return failed_; }
    std::size_t position() const { return position_; }
    std::size_t remaining() const {
        return failed_ || position_ > size_ ? 0 : size_ - position_;
    }

    bool readTlvHeader(std::uint8_t& type, std::uint16_t& length);
    bool readBytes(std::uint8_t* dst, std::size_t count);
    bool readU8(std::uint8_t& value);
    bool readU16(std::uint16_t& value);
    bool readU32(std::uint32_t& value);
    bool skip(std::size_t count);

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
    bool failed_ = false;
};

// Frame-level codec --------------------------------------------------------

DecodeResult DecodeFrame(const std::uint8_t* data,
                         std::size_t size,
                         LldpFrame& frame,
                         const DecodeOptions& options = {});

inline DecodeResult DecodeFrame(const std::vector<std::uint8_t>& data,
                                LldpFrame& frame,
                                const DecodeOptions& options = {}) {
    return DecodeFrame(data.data(), data.size(), frame, options);
}

// Encodes a frame in canonical TLV order and appends the End TLV. The
// returned offset is zero for success; otherwise it identifies which logical
// field could not be encoded (1 = chassis, 2 = port, ... 9 = management
// address / organization-specific content).
DecodeResult EncodeFrame(const LldpFrame& frame,
                         std::vector<std::uint8_t>& out);

} // namespace lldp

#endif // LLDP_TLV_CODEC_HPP
