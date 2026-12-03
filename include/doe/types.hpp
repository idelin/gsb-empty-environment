// SPDX-License-Identifier: MIT
//
// Core types and PCIe DOE (Data Object Exchange) wire constants.
//
// Wire format reference: PCI Express Base Specification, DOE mechanism
// (r6.0 section 6.30) and DOE Extended Capability (section 7.9.24),
// matching the Linux kernel UAPI definitions in include/uapi/linux/pci_regs.h
// (PCI_DOE_DATA_OBJECT_HEADER_1_* / HEADER_2_LENGTH).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace doe {

namespace spec {

// PCI-SIG owns Vendor ID 0x0001 for the canonical DOE-defined protocols.
constexpr std::uint16_t kPciSigVendorId = 0x0001U;

// PCI Express Extended Capability ID for DOE.
constexpr std::uint16_t kDoeExtendedCapabilityId = 0x002EU;

// Register offsets relative to the DOE Extended Capability base.
// The first DW is the PCIe Extended Capability header (cap ID + version +
// next-capability pointer), hence the DOE registers start at 0x04.
constexpr std::uint32_t kExtCapHeaderOffset = 0x00U;
constexpr std::uint32_t kCapOffset = 0x04U;   // DOE Capabilities Register
constexpr std::uint32_t kCtrlOffset = 0x08U;  // DOE Control Register
constexpr std::uint32_t kStatusOffset = 0x0CU; // DOE Status Register
constexpr std::uint32_t kWriteOffset = 0x10U; // DOE Write Data Mailbox
constexpr std::uint32_t kReadOffset = 0x14U;  // DOE Read Data Mailbox

// DOE Control Register bits.
constexpr std::uint32_t kCtrlAbort = 1U << 0;      // Software abort request
constexpr std::uint32_t kCtrlInterruptEnable = 1U << 1;
constexpr std::uint32_t kCtrlGo = 1U << 31;        // Start mailbox transaction

// DOE Status Register bits.
constexpr std::uint32_t kStatusBusy = 1U << 0;             // Hardware busy
constexpr std::uint32_t kStatusInterrupt = 1U << 1;         // RW1C
constexpr std::uint32_t kStatusError = 1U << 2;            // Protocol/link error
constexpr std::uint32_t kStatusDataReady = 1U << 31;        // Response DWs available

// Data Object Header, DW0 ("Header 1") field layout.
constexpr std::uint32_t kHeader1VendorMask = 0x0000FFFFU;
constexpr unsigned kHeader1VendorShift = 0;
constexpr std::uint32_t kHeader1TypeMask = 0x00FF0000U;
constexpr unsigned kHeader1TypeShift = 16;

// Data Object Header, DW1 ("Header 2") field layout.
// Length is an 18-bit field counted in Double Words (DWs, 4 bytes each),
// inclusive of the two header DWs. The field can encode 0..262143 directly;
// the value 0 encodes the maximum object length of 2^18 DWs (1 MiB), which
// is the convention used by the PCIe spec and the Linux kernel.
constexpr std::uint32_t kHeader2LengthMask = 0x0003FFFFU;
constexpr unsigned kHeader2LengthShift = 0;
constexpr std::uint32_t kLengthFieldMax = kHeader2LengthMask; // 2^18 - 1
constexpr std::uint32_t kMaxLengthDwords = 1U << 18;       // 262144 DWs
constexpr std::uint32_t kHeaderDwords = 2U;                  // Header is two DWs
constexpr std::uint32_t kMinLengthDwords = kHeaderDwords;
constexpr std::uint32_t kMaxObjectBytes = kMaxLengthDwords * 4U; // 1 MiB

// DOE Discovery request payload (third DW of the object).
constexpr std::uint32_t kDiscReqIndexMask = 0x000000FFU;
constexpr unsigned kDiscReqIndexShift = 0;
constexpr std::uint32_t kDiscReqVersionMask = 0x0000FF00U;
constexpr unsigned kDiscReqVersionShift = 8;

// DOE Discovery response entry payload (third DW of the object).
constexpr std::uint32_t kDiscRspVendorMask = 0x0000FFFFU;
constexpr std::uint32_t kDiscRspProtocolMask = 0x00FF0000U;
constexpr unsigned kDiscRspProtocolShift = 16;
constexpr std::uint32_t kDiscRspNextIndexMask = 0xFF000000U;
constexpr unsigned kDiscRspNextIndexShift = 24;
constexpr std::uint8_t kDiscEndIndex = 0xFFU; // Next Index = 0xFF ends listing

// PCI-SIG assigned Data Object Types for Vendor ID 0x0001.
constexpr std::uint8_t kTypeDiscovery = 0x00U; // DOE Discovery
constexpr std::uint8_t kTypeSpdm = 0x01U;      // SPDM authentication / secure session
constexpr std::uint8_t kTypeCma = 0x02U;       // Component Measurement & Authentication
// Types 0x03..0x05 are additional PCI-SIG assigned security/management objects.

} // namespace spec

// Stable error classification used across parsing, policy and sessions.
enum class ErrorCode {
    Ok = 0,
    NeedMoreData,          // Streaming parser needs additional DWs/bytes
    TruncatedHeader,       // Fewer than 8 bytes / two DWs for the header
    TruncatedObject,       // Declared length exceeds received data
    TrailingData,          // Buffer contains bytes beyond the declared frame
    LengthTooSmall,        // Declared DW length is below the 2-DW header minimum
    LengthTooLarge,        // Declared length exceeds spec or configured policy cap
    LengthMismatch,        // Reassembled/actual length differs from declared length
    PayloadOverflow,       // More fragments/DWs arrived than the declared length
    BadFragmentSequence,   // Sequenced chunk gap, duplicate or reorder
    FragmentSizeInvalid,   // Empty or otherwise invalid fragment chunk
    VendorNotAllowed,      // Vendor ID absent from the active whitelist
    ProtocolNotAllowed,    // (Vendor, Type) pair not authorized by policy
    WhitelistEmpty,        // Policy carries no authorized protocol pairs
    SessionNotFound,       // Unknown or already closed session id
    SessionBusy,           // Mailbox lease held by another session/party
    SessionClosed,         // Operation on a closed/failed session
    InvalidSessionState,   // State transition not allowed in current state
    MailboxBusy,           // Device still reports BUSY when a transaction starts
    MailboxError,          // Device asserted DOE Status Error
    DataNotReady,          // Polling exhausted before DATA_READY
    IoError,               // Config-space transport read/write failure
    Aborted,               // Transaction aborted by software or device
    InvalidArgument,       // Caller supplied an invalid parameter
    PolicyViolation,       // Generic policy rejection
    Internal               // Library internal invariant failure
};

const char* toString(ErrorCode code);

// Outcome of an operation that does not return a value.
struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }
    static Status failure(ErrorCode code, std::string message = {}) {
        return Status{code, std::move(message)};
    }
};

// Lightweight result carrier. Callers must check ok() before accessing value().
template <typename T>
class Result {
public:
    Result(T value) : ok_(true), value_(std::move(value)) {}

    Result(ErrorCode code, std::string message = {})
        : ok_(false), status_(Status::failure(code, std::move(message))) {}

    Result(Status status) : ok_(status.ok()), status_(std::move(status)) {}

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const Status& status() const noexcept { return status_; }
    ErrorCode code() const noexcept { return status_.code; }
    const std::string& message() const { return status_.message; }

    T& value() & { return value_; }
    const T& value() const& { return value_; }
    T&& take() { return std::move(value_); }

private:
    bool ok_ = false;
    Status status_;
    T value_{};
};

// Uniquely identifies a DOE protocol object format: PCI Vendor ID plus the
// vendor-defined Data Object Type. The pair is the whitelist key.
struct ProtocolId {
    std::uint16_t vendor_id = 0;
    std::uint8_t type = 0;

    constexpr ProtocolId() = default;
    constexpr ProtocolId(std::uint16_t vid, std::uint8_t object_type)
        : vendor_id(vid), type(object_type) {}

    bool operator==(const ProtocolId& other) const {
        return vendor_id == other.vendor_id && type == other.type;
    }
    bool operator!=(const ProtocolId& other) const { return !(*this == other); }

    // Compact string form, e.g. "0001:01".
    std::string str() const;

    // 32-bit key suitable for hash sets: (vendor_id << 8) | type.
    std::uint32_t key() const {
        return (static_cast<std::uint32_t>(vendor_id) << 8) |
               static_cast<std::uint32_t>(type);
    }

    static ProtocolId fromKey(std::uint32_t key) {
        return ProtocolId{static_cast<std::uint16_t>(key >> 8),
                           static_cast<std::uint8_t>(key & 0xFFU)};
    }
};

// Decoded DOE Data Object Header.
struct DoeHeader {
    ProtocolId protocol;
    // Total object length in DWs including the two header DWs. The raw
    // 18-bit field value 0 is decoded to spec::kMaxLengthDwords.
    std::uint32_t length_dwords = spec::kMinLengthDwords;

    std::uint32_t totalBytes() const { return length_dwords * 4U; }
    std::uint32_t payloadDwords() const {
        return length_dwords >= spec::kHeaderDwords
                   ? length_dwords - spec::kHeaderDwords
                   : 0U;
    }
    std::size_t payloadBytes() const {
        return static_cast<std::size_t>(payloadDwords()) * 4U;
    }

    // Encode the two header DW values (host-order words with spec bit layout).
    std::uint32_t headerWord0() const;
    std::uint32_t headerWord1() const;

    // Serialize the 8-byte header in little-endian wire order.
    std::array<std::uint8_t, 8> encodeBytes() const;

    // Decode and validate a header from its two mailbox DW values.
    static Result<DoeHeader> fromWords(std::uint32_t word0, std::uint32_t word1);

    // Decode a header from at least 8 little-endian bytes.
    static Result<DoeHeader> fromBytes(const std::uint8_t* data, std::size_t size);
};

// A fully reassembled DOE data object: validated header plus DW-aligned
// payload bytes (any zero padding required for DW alignment is retained).
struct DoeDataObject {
    DoeHeader header;
    std::vector<std::uint8_t> payload;

    const ProtocolId& protocol() const { return header.protocol; }

    // Serialize the complete object (header + payload, DW-padded). Returns an
    // error if the payload cannot be represented within the spec length.
    Result<std::vector<std::uint8_t>> encode() const;
};

} // namespace doe
