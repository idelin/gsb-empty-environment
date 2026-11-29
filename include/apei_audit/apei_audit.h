// SPDX-License-Identifier: MIT
//
// apei_audit - embeddable static security verifier for ACPI APEI tables
// (BERT / HEST / EINJ), Generic Address Structures and the Generic Error
// Status Block. The library is self-contained (C++17, no third-party
// dependencies) and never throws across its public boundary.
#ifndef APEI_AUDIT_APEI_AUDIT_H
#define APEI_AUDIT_APEI_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apei {

// Minimal std::span replacement (the project targets C++17).
template <typename T>
class Span {
public:
    constexpr Span() noexcept : data_(nullptr), size_(0) {}
    constexpr Span(const T* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <std::size_t N>
    constexpr Span(const T (&array)[N]) noexcept : data_(array), size_(N) {}

    Span(const std::vector<typename std::remove_const<T>::type>& v) noexcept
        : data_(v.data()), size_(v.size()) {}

    constexpr const T* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }
    constexpr const T* begin() const noexcept { return data_; }
    constexpr const T* end() const noexcept {
        return data_ == nullptr ? nullptr : data_ + size_;
    }
    constexpr const T& operator[](std::size_t index) const noexcept {
        return data_[index];
    }

private:
    const T* data_;
    std::size_t size_;
};

// ---------------------------------------------------------------------------
// Platform physical memory description (UEFI memory map / E820 derived)
// ---------------------------------------------------------------------------

enum class MemoryType : std::uint8_t {
    Ram = 0,              // E820_RAM: ordinary kernel / system RAM
    Reserved = 1,         // E820 reserved / MMIO firmware area
    AcpiNvs = 2,          // ACPI NVS, the preferred APEI log location
    AcpiReclaim = 3,      // ACPI reclaim memory
    Unusable = 4,         // E820 bad memory
    FirmwareReserved = 5, // UEFI runtime / firmware reserved
    Other = 6
};

enum class ProtectedKind : std::uint8_t {
    Smram = 0,            // SMRAM / TSEG
    TpmCrb = 1,           // TPM CRB MMIO window
    SecureController = 2, // Security controller MMIO
    Other = 3
};

struct MemoryRegion {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    MemoryType type = MemoryType::Reserved;
};

struct ProtectedRegion {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    ProtectedKind kind = ProtectedKind::Other;
    std::string name;
};

// Whitelisted firmware register that an EINJ write instruction is allowed
// to target. A register is identified by address space id plus an inclusive
// physical byte range [base, base + size).
struct RegisterWhitelist {
    std::uint8_t address_space = 0;
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::string name;
};

struct PlatformMap {
    std::vector<MemoryRegion> memory;
    std::vector<ProtectedRegion> protected_regions;
    std::vector<RegisterWhitelist> register_whitelist;
};

// ---------------------------------------------------------------------------
// Audit findings
// ---------------------------------------------------------------------------

enum class Severity : std::uint8_t { Error = 0, Warning = 1, Note = 2 };

enum class FindingCode : int {
    None = 0,
    // Generic table / header / checksum
    TableTooShort,
    SignatureMismatch,
    HeaderLengthTooSmall,
    HeaderLengthMismatch,
    LengthArithmeticOverflow,
    ChecksumMismatch,
    InvalidReservedField,
    // BERT
    BertSizeInvalid,
    BertRegionZeroLength,
    // HEST
    HestSourceCountMismatch,
    HestUnknownDescriptorType,
    HestDescriptorTruncated,
    HestTrailingBytes,
    // EINJ
    EinjHeaderSizeInvalid,
    EinjLengthMismatch,
    EinjEntryTruncated,
    EinjUnknownInstruction,
    EinjUnauthorizedWrite,
    EinjWriteToRam,
    EinjWriteToProtected,
    EinjWriteToUnmapped,
    EinjPrivilegedAction,
    EinjBlockedErrorType,
    // GAS
    GasUnknownAddressSpace,
    GasInvalidAccessSize,
    GasInvalidBitField,
    GasMisaligned,
    GasAddressOverflow,
    GasOutsideAddressSpace,
    PhysicalRangeOverflow,
    // Physical error buffers
    BufferNotInNvsOrReserved,
    BufferInRam,
    BufferInProtectedRegion,
    BufferInUnmappedHole,
    BuffersOverlap,
    BufferInvalidGas,
    // Generic Error Status Block
    GesbTooShort,
    GesbInvalidSeverity,
    GesbDataLengthOverflow,
    GesbRawDataInconsistent,
    GesbRawDataOverlap,
    GesbRawDataOverflow,
    // Platform map configuration
    WhitelistInvalid
};

struct Finding {
    Severity severity = Severity::Error;
    FindingCode code = FindingCode::None;
    std::string table;
    std::string message;
    std::uint64_t offset = 0;
};

struct AuditResult {
    std::vector<Finding> findings;

    bool ok() const noexcept;
    std::size_t error_count() const noexcept;
    std::size_t count(FindingCode code) const noexcept;
};

// ---------------------------------------------------------------------------
// Audit policy
// ---------------------------------------------------------------------------

struct AuditPolicy {
    // Production default: runtime error injection is not authorized.
    bool allow_error_injection = false;
    // Privileged injection actions (SET_ERROR_TYPE_WITH_ADDRESS and
    // EXECUTE_OPERATION) require an explicit opt-in even when injection is
    // otherwise allowed.
    bool allow_privileged_actions = false;
    // Wire size of one EINJ instruction entry. The compact audit profile
    // mandated by this module uses 32-byte entries (action/instruction/
    // flags/reserved + 12-byte GAS + 64-bit value, mask implicitly all-ones).
    // ACPI 6.x compliant tables carry an additional 64-bit mask and use 40.
    std::uint8_t einj_entry_size = 32;
    // EINJ error-type bits that must never be enabled in production.
    // Default: Memory (bit 1) | PCI Express (bit 2) | Platform Memory (bit 21).
    std::uint32_t blocked_error_type_mask = 0x00200006U;
    // Reject GAS entries whose AddressSpaceId is reserved/unknown.
    bool reject_unknown_address_space = true;
};

// ---------------------------------------------------------------------------
// ACPI / APEI wire constants
// ---------------------------------------------------------------------------

constexpr std::size_t kAcpiHeaderSize = 36;
constexpr std::size_t kChecksumModulo = 256U;

constexpr std::size_t kBertTableSize = 48;
constexpr std::size_t kHestHeaderSize = 40;
constexpr std::size_t kEinjHeaderSize = 48;
constexpr std::size_t kGasSize = 12;
constexpr std::size_t kGesbHeaderSize = 20;

// HEST descriptor types.
constexpr std::uint16_t kHestIa32Mce = 0;
constexpr std::uint16_t kHestIa32CorrectedMc = 1;
constexpr std::uint16_t kHestIa32Nmi = 2;
constexpr std::uint16_t kHestGhes = 9;
constexpr std::uint16_t kHestGhesV2 = 10;

// GAS Address Space IDs.
constexpr std::uint8_t kGasSystemMemory = 0;
constexpr std::uint8_t kGasSystemIo = 1;
constexpr std::uint8_t kGasPciConfig = 2;
constexpr std::uint8_t kGasPcc = 10;
constexpr std::uint8_t kGasMaxKnownAsid = 10;

// EINJ instruction encodings.
constexpr std::uint32_t kEinjReadRegister = 0;
constexpr std::uint32_t kEinjReadRegisterValue = 1;
constexpr std::uint32_t kEinjWriteRegister = 2;
constexpr std::uint32_t kEinjWriteRegisterValue = 3;
constexpr std::uint32_t kEinjNop = 4;

// EINJ action encodings (ACPI 6.x).
constexpr std::uint32_t kEinjActionBeginOperation = 0;
constexpr std::uint32_t kEinjActionSetErrorType = 2;
constexpr std::uint32_t kEinjActionSetErrorTypeWithAddress = 4;
constexpr std::uint32_t kEinjActionExecuteOperation = 6;

// EINJ error-type bits.
constexpr std::uint32_t kEinjErrProcessor = 0x00000001U;
constexpr std::uint32_t kEinjErrMemory = 0x00000002U;
constexpr std::uint32_t kEinjErrPcie = 0x00000004U;
constexpr std::uint32_t kEinjErrPlatformMemory = 0x00200000U;

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

struct TableSet {
    Span<const std::uint8_t> bert;
    Span<const std::uint8_t> hest;
    Span<const std::uint8_t> einj;
    bool has_bert = false;
    bool has_hest = false;
    bool has_einj = false;
};

// Unsigned 8-bit additive checksum over every byte of the table. A valid
// ACPI table returns 0.
std::uint8_t acpi_checksum(Span<const std::uint8_t> table) noexcept;

// Individual table audits. Each performs structural, checksum, boundary and
// (where applicable) physical-memory security checks.
AuditResult audit_bert(Span<const std::uint8_t> table,
                       const PlatformMap& map,
                       const AuditPolicy& policy = {});
AuditResult audit_hest(Span<const std::uint8_t> table,
                       const PlatformMap& map,
                       const AuditPolicy& policy = {});
AuditResult audit_einj(Span<const std::uint8_t> table,
                       const PlatformMap& map,
                       const AuditPolicy& policy = {});

// Combined audit. In addition to the per-table checks it enforces pairwise
// zero-overlap isolation between every BERT/GHES error buffer and every
// protected physical region.
AuditResult audit_apei(const TableSet& tables,
                       const PlatformMap& map,
                       const AuditPolicy& policy = {});

// Validate a 20-byte Generic Error Status Block header plus its data/raw-data
// ranges against the containing BERT/GHES region length. `block` may cover
// only the 20-byte header; region_length is the full error region size.
AuditResult audit_generic_error_status_block(
    Span<const std::uint8_t> block, std::uint64_t region_length);

}  // namespace apei

#endif  // APEI_AUDIT_APEI_AUDIT_H
