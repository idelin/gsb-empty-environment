// Implementation of the APEI static security verifier.
#include "apei_audit/apei_audit.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace apei {
namespace {

using Byte = std::uint8_t;
using Table = Span<const Byte>;

constexpr std::uint64_t kIoSpaceLimit = 0x10000ULL;        // 64 KiB I/O
constexpr std::uint64_t kPciConfigLimit = 0x100000000ULL;  // 4 GiB

template <typename U>
bool add_overflows(U a, U b) noexcept {
    return a > std::numeric_limits<U>::max() - b;
}

bool range_fits(std::uint64_t base, std::uint64_t size) noexcept {
    return size != 0 && !add_overflows(base, size);
}

bool read_u8(Table t, std::size_t offset, std::uint8_t& out) noexcept {
    if (offset >= t.size()) {
        return false;
    }
    out = t[offset];
    return true;
}

bool read_u16(Table t, std::size_t offset, std::uint16_t& out) noexcept {
    if (offset > t.size() || t.size() - offset < 2U) {
        return false;
    }
    out = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(t[offset]) |
        (static_cast<std::uint16_t>(t[offset + 1]) << 8));
    return true;
}

bool read_u32(Table t, std::size_t offset, std::uint32_t& out) noexcept {
    if (offset > t.size() || t.size() - offset < 4U) {
        return false;
    }
    out = static_cast<std::uint32_t>(t[offset]) |
          (static_cast<std::uint32_t>(t[offset + 1]) << 8) |
          (static_cast<std::uint32_t>(t[offset + 2]) << 16) |
          (static_cast<std::uint32_t>(t[offset + 3]) << 24);
    return true;
}

bool read_u64(Table t, std::size_t offset, std::uint64_t& out) noexcept {
    if (offset > t.size() || t.size() - offset < 8U) {
        return false;
    }
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 8) {
        const std::size_t byte_index =
            offset + static_cast<std::size_t>(shift / 8);
        value |= static_cast<std::uint64_t>(t[byte_index]) << shift;
    }
    out = value;
    return true;
}

bool bytes_zero(Table t, std::size_t offset, std::size_t count) noexcept {
    if (offset > t.size() || t.size() - offset < count) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (t[offset + i] != 0U) {
            return false;
        }
    }
    return true;
}

struct GasView {
    std::uint8_t address_space = 0;
    std::uint8_t bit_width = 0;
    std::uint8_t bit_offset = 0;
    std::uint8_t access_size = 0;
    std::uint64_t address = 0;
};

struct BufferRef {
    std::string name;
    std::uint64_t base = 0;
    std::uint64_t size = 0;
};

struct Context {
    const PlatformMap* map = nullptr;
    AuditPolicy policy;
    std::vector<Finding>* findings = nullptr;
    std::vector<BufferRef>* buffers = nullptr;

    void add(Severity severity, FindingCode code, const std::string& table,
             std::string message, std::uint64_t offset) {
        Finding finding;
        finding.severity = severity;
        finding.code = code;
        finding.table = table;
        finding.message = std::move(message);
        finding.offset = offset;
        findings->push_back(std::move(finding));
    }

    void error(FindingCode code, const std::string& table,
               std::string message, std::uint64_t offset = 0) {
        add(Severity::Error, code, table, std::move(message), offset);
    }

    void warn(FindingCode code, const std::string& table,
              std::string message, std::uint64_t offset = 0) {
        add(Severity::Warning, code, table, std::move(message), offset);
    }
};

bool signature_is(Table t, const char* sig) {
    if (t.size() < 4U) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (t[static_cast<std::size_t>(i)] !=
            static_cast<Byte>(sig[i])) {
            return false;
        }
    }
    return true;
}

// Validates the 36-byte ACPI header, the exact Length/buffer-size equality
// and the 8-bit additive checksum over every byte of the snapshot.
bool validate_common_header(Context& ctx, Table t, const char* expected_sig,
                            std::uint32_t& declared_length) {
    const std::string table(expected_sig);
    bool ok = true;
    if (t.size() < kAcpiHeaderSize) {
        ctx.error(FindingCode::TableTooShort, table,
                  "table is shorter than the 36-byte ACPI header",
                  static_cast<std::uint64_t>(t.size()));
        return false;
    }
    if (!signature_is(t, expected_sig)) {
        char seen[5] = {0, 0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            seen[i] = static_cast<char>(t[static_cast<std::size_t>(i)]);
        }
        ctx.error(FindingCode::SignatureMismatch, table,
                  std::string("expected signature ") + expected_sig +
                      " but found " + seen);
        ok = false;
    }

    std::uint32_t length = 0;
    read_u32(t, 4, length);
    declared_length = length;
    if (length < kAcpiHeaderSize) {
        ctx.error(FindingCode::HeaderLengthTooSmall, table,
                  "declared Length is below the 36-byte minimum", length);
        ok = false;
    }
    if (length != t.size()) {
        ctx.error(FindingCode::HeaderLengthMismatch, table,
                  "declared Length does not equal the snapshot byte length "
                  "(truncation or hidden trailing bytes)",
                  length);
        ok = false;
    }

    if (acpi_checksum(t) != 0U) {
        ctx.error(FindingCode::ChecksumMismatch, table,
                  "8-bit additive checksum of the whole table is non-zero");
        ok = false;
    }
    return ok;
}

bool parse_gas(Context& ctx, const std::string& table, Table t,
               std::size_t offset, GasView& gas) {
    if (offset > t.size() || t.size() - offset < kGasSize) {
        ctx.error(FindingCode::GasInvalidBitField, table,
                  "truncated 12-byte Generic Address Structure",
                  static_cast<std::uint64_t>(offset));
        return false;
    }
    bool ok = true;
    read_u8(t, offset, gas.address_space);
    read_u8(t, offset + 1, gas.bit_width);
    read_u8(t, offset + 2, gas.bit_offset);
    read_u8(t, offset + 3, gas.access_size);
    read_u64(t, offset + 4, gas.address);

    if (ctx.policy.reject_unknown_address_space &&
        gas.address_space > kGasMaxKnownAsid) {
        ctx.error(FindingCode::GasUnknownAddressSpace, table,
                  "GAS uses a reserved/unknown Address Space ID",
                  static_cast<std::uint64_t>(offset));
        ok = false;
    }
    if (gas.access_size < 1U || gas.access_size > 4U) {
        ctx.error(FindingCode::GasInvalidAccessSize, table,
                  "GAS AccessSize encoding is outside the 1..4 range",
                  static_cast<std::uint64_t>(offset + 3));
        ok = false;
    }
    if (gas.bit_width > 64U || (gas.bit_width % 8U) != 0U ||
        (gas.bit_offset % 8U) != 0U ||
        (static_cast<unsigned>(gas.bit_offset) +
             static_cast<unsigned>(gas.bit_width) >
         64U)) {
        ctx.error(FindingCode::GasInvalidBitField, table,
                  "GAS BitWidth/BitOffset describe an invalid bit field",
                  static_cast<std::uint64_t>(offset + 1));
        ok = false;
    }

    if (gas.access_size >= 1U && gas.access_size <= 4U) {
        const std::uint64_t access_bytes =
            1ULL << (gas.access_size - 1U);  // 1, 2, 4, 8
        if (gas.bit_width != 0U &&
            access_bytes * 8ULL > static_cast<std::uint64_t>(gas.bit_width)) {
            ctx.error(FindingCode::GasInvalidBitField, table,
                      "GAS access width exceeds the register BitWidth",
                      static_cast<std::uint64_t>(offset + 1));
            ok = false;
        }
        if ((gas.address % access_bytes) != 0U) {
            ctx.error(FindingCode::GasMisaligned, table,
                      "GAS address is not naturally aligned for its access "
                      "size",
                      static_cast<std::uint64_t>(offset + 4));
            ok = false;
        }
        if (add_overflows(gas.address, access_bytes)) {
            ctx.error(FindingCode::GasAddressOverflow, table,
                      "GAS access range wraps the 64-bit address space",
                      static_cast<std::uint64_t>(offset + 4));
            ok = false;
        } else {
            const std::uint64_t end = gas.address + access_bytes;
            std::uint64_t limit =
                std::numeric_limits<std::uint64_t>::max();
            if (gas.address_space == kGasSystemIo) {
                limit = kIoSpaceLimit;
            } else if (gas.address_space == kGasPciConfig) {
                limit = kPciConfigLimit;
            }
            if (end > limit) {
                ctx.error(FindingCode::GasOutsideAddressSpace, table,
                          "GAS access escapes its address space boundary",
                          static_cast<std::uint64_t>(offset + 4));
                ok = false;
            }
        }
    }
    return ok;
}

bool range_contains(const MemoryRegion& region, std::uint64_t base,
                    std::uint64_t size) noexcept {
    if (!range_fits(region.base, region.size) || !range_fits(base, size)) {
        return false;
    }
    return region.base <= base &&
           base + size <= region.base + region.size;
}

bool ranges_overlap(std::uint64_t a_base, std::uint64_t a_size,
                    std::uint64_t b_base, std::uint64_t b_size) noexcept {
    if (!range_fits(a_base, a_size) || !range_fits(b_base, b_size)) {
        return false;
    }
    return a_base < (b_base + b_size) && b_base < (a_base + a_size);
}

bool in_protected(const PlatformMap& map, std::uint64_t base,
                  std::uint64_t size) {
    for (const ProtectedRegion& region : map.protected_regions) {
        if (ranges_overlap(base, size, region.base, region.size)) {
            return true;
        }
    }
    return false;
}

bool whitelist_matches(const PlatformMap& map, const GasView& gas,
                       std::uint64_t access_bytes) {
    for (const RegisterWhitelist& entry : map.register_whitelist) {
        if (entry.address_space != gas.address_space ||
            !range_fits(entry.base, entry.size)) {
            continue;
        }
        if (entry.base <= gas.address &&
            gas.address + access_bytes <= entry.base + entry.size) {
            return true;
        }
    }
    return false;
}

// Authorize an EINJ register target against the E820 map, protected regions
// and the firmware register whitelist.
void audit_register_target(Context& ctx, const std::string& table,
                           const GasView& gas, std::size_t entry_offset) {
    const std::uint64_t access_bytes =
        (gas.access_size >= 1U && gas.access_size <= 4U)
            ? (1ULL << (gas.access_size - 1U))
            : 1ULL;
    if (whitelist_matches(*ctx.map, gas, access_bytes)) {
        return;
    }

    if (gas.address_space != kGasSystemMemory) {
        ctx.error(FindingCode::EinjUnauthorizedWrite, table,
                  "EINJ write targets a non-whitelisted I/O/PCI/PCC register",
                  static_cast<std::uint64_t>(entry_offset + 12));
        return;
    }
    if (in_protected(*ctx.map, gas.address, access_bytes)) {
        ctx.error(FindingCode::EinjWriteToProtected, table,
                  "EINJ write targets SMRAM/TPM/security-controller protected "
                  "memory",
                  static_cast<std::uint64_t>(entry_offset + 12));
        return;
    }

    const MemoryRegion* containing = nullptr;
    for (const MemoryRegion& region : ctx.map->memory) {
        if (range_contains(region, gas.address, access_bytes)) {
            containing = &region;
            break;
        }
    }
    if (containing == nullptr) {
        ctx.error(FindingCode::EinjWriteToUnmapped, table,
                  "EINJ write targets an unmapped physical address hole",
                  static_cast<std::uint64_t>(entry_offset + 12));
        return;
    }
    if (containing->type == MemoryType::Ram) {
        ctx.error(FindingCode::EinjWriteToRam, table,
                  "EINJ write targets ordinary E820_RAM kernel memory",
                  static_cast<std::uint64_t>(entry_offset + 12));
        return;
    }
    ctx.error(FindingCode::EinjUnauthorizedWrite, table,
              "EINJ write targets physical memory outside the firmware "
              "register whitelist",
              static_cast<std::uint64_t>(entry_offset + 12));
}

// Validate that a physical error-log buffer is fully contained in ACPI_NVS
// or Reserved memory and never overlaps RAM, a protected region or a hole.
void audit_log_buffer(Context& ctx, const std::string& table,
                      const std::string& buffer_name, std::uint64_t base,
                      std::uint64_t size) {
    if (size == 0U) {
        ctx.warn(FindingCode::BertRegionZeroLength, table,
                 buffer_name + " has zero length; no physical buffer to audit");
        return;
    }
    if (!range_fits(base, size)) {
        ctx.error(FindingCode::PhysicalRangeOverflow, table,
                  buffer_name + " physical range wraps the 64-bit address space");
        return;
    }
    if (in_protected(*ctx.map, base, size)) {
        ctx.error(FindingCode::BufferInProtectedRegion, table,
                  buffer_name + " overlaps a protected SMRAM/TPM/controller "
                                "region");
        return;
    }

    const MemoryRegion* containing = nullptr;
    for (const MemoryRegion& region : ctx.map->memory) {
        if (range_contains(region, base, size)) {
            containing = &region;
            break;
        }
    }
    if (containing == nullptr) {
        ctx.error(FindingCode::BufferInUnmappedHole, table,
                  buffer_name +
                      " is not fully backed by any platform memory region");
        return;
    }
    if (containing->type == MemoryType::Ram) {
        ctx.error(FindingCode::BufferInRam, table,
                  buffer_name + " lies in ordinary E820_RAM");
        return;
    }
    if (containing->type != MemoryType::AcpiNvs &&
        containing->type != MemoryType::Reserved) {
        ctx.error(FindingCode::BufferNotInNvsOrReserved, table,
                  buffer_name +
                      " lies in memory that is neither ACPI_NVS nor Reserved");
        return;
    }
    if (ctx.buffers != nullptr) {
        ctx.buffers->push_back(BufferRef{buffer_name, base, size});
    }
}

void validate_whitelist_config(Context& ctx) {
    for (const RegisterWhitelist& entry : ctx.map->register_whitelist) {
        if (!range_fits(entry.base, entry.size)) {
            ctx.error(FindingCode::WhitelistInvalid, "platform",
                      "register whitelist entry '" + entry.name +
                          "' has an invalid/overflowing range");
        }
    }
}

// BERT fixed layout used by this verifier (48 bytes):
//   0..35  ACPI header
//   36..39 BootErrorRegionLength (uint32 LE)
//   40..47 BootErrorRegion       (uint64 LE physical address)
void audit_bert_impl(Context& ctx, Table table) {
    constexpr const char kSig[5] = "BERT";
    std::uint32_t declared_length = 0;
    validate_common_header(ctx, table, kSig, declared_length);

    if (table.size() != kBertTableSize) {
        ctx.error(FindingCode::BertSizeInvalid, kSig,
                  "BERT fixed table must be exactly 48 bytes",
                  static_cast<std::uint64_t>(table.size()));
        return;
    }
    std::uint32_t region_length = 0;
    std::uint64_t region_address = 0;
    read_u32(table, 36, region_length);
    read_u64(table, 40, region_address);
    audit_log_buffer(ctx, kSig, "BERT.BootErrorRegion", region_address,
                     static_cast<std::uint64_t>(region_length));
}

// HEST (40-byte header) followed by ErrorSourceCount variable-length
// descriptors. Every descriptor starts with: uint16 Type, uint16 Length.
// GHES/GHESv2 additionally carry ErrorStatusAddress GAS (offset 20),
// ReadAckRegister GAS (offset 64) and the log length (offset 32).
std::size_t minimum_descriptor_size(std::uint16_t type) {
    switch (type) {
        case kHestIa32Mce:
        case kHestIa32CorrectedMc:
            return 52U;
        case kHestIa32Nmi:
            return 18U;
        case kHestGhes:
            return 84U;
        case kHestGhesV2:
            return 108U;
        default:
            return 0U;
    }
}

void audit_ghes_descriptors(Context& ctx, Table table, std::uint16_t type,
                            std::size_t descriptor_offset) {
    const std::string tname = "HEST";
    std::uint32_t log_length = 0;
    read_u32(table, descriptor_offset + 32, log_length);

    GasView status_gas;
    if (parse_gas(ctx, tname, table, descriptor_offset + 20, status_gas)) {
        if (log_length != 0U) {
            if (status_gas.address_space != kGasSystemMemory) {
                ctx.error(FindingCode::BufferInvalidGas, tname,
                          "GHES ErrorStatusAddress must use SystemMemory",
                          static_cast<std::uint64_t>(descriptor_offset + 20));
            } else {
                audit_log_buffer(
                    ctx, tname,
                    "GHES.ErrorStatusAddress[" +
                        std::to_string(descriptor_offset) + "]",
                    status_gas.address,
                    static_cast<std::uint64_t>(log_length));
            }
        }
    }

    GasView ack_gas;
    if (parse_gas(ctx, tname, table, descriptor_offset + 64, ack_gas)) {
        if (ack_gas.address_space == kGasSystemMemory) {
            const std::uint64_t access_bytes =
                1ULL << (ack_gas.access_size - 1U);
            audit_log_buffer(
                ctx, tname,
                "GHES.ReadAckRegister[" +
                    std::to_string(descriptor_offset) + "]",
                ack_gas.address, access_bytes);
        } else {
            const std::uint64_t access_bytes =
                1ULL << (ack_gas.access_size - 1U);
            if (!whitelist_matches(*ctx.map, ack_gas, access_bytes)) {
                ctx.error(FindingCode::EinjUnauthorizedWrite, tname,
                          "GHES ReadAckRegister is not on the firmware "
                          "register whitelist",
                          static_cast<std::uint64_t>(descriptor_offset + 64));
            }
        }
    }

    if (type == kHestGhesV2) {
        std::uint32_t queue_length = 0;
        read_u32(table, descriptor_offset + 88, queue_length);
        GasView queue_gas;
        if (parse_gas(ctx, tname, table, descriptor_offset + 92, queue_gas) &&
            queue_length != 0U) {
            if (queue_gas.address_space != kGasSystemMemory) {
                ctx.error(FindingCode::BufferInvalidGas, tname,
                          "GHESv2 data queue address must use SystemMemory",
                          static_cast<std::uint64_t>(descriptor_offset + 92));
            } else {
                audit_log_buffer(
                    ctx, tname,
                    "GHESv2.DataEntryQueue[" +
                        std::to_string(descriptor_offset) + "]",
                    queue_gas.address,
                    static_cast<std::uint64_t>(queue_length));
            }
        }
    }
}

void audit_hest_impl(Context& ctx, Table table) {
    constexpr const char kSig[5] = "HEST";
    std::uint32_t declared_length = 0;
    validate_common_header(ctx, table, kSig, declared_length);
    if (table.size() < kHestHeaderSize) {
        ctx.error(FindingCode::TableTooShort, kSig,
                  "HEST is shorter than its 40-byte header",
                  static_cast<std::uint64_t>(table.size()));
        return;
    }

    std::uint32_t source_count = 0;
    read_u32(table, 36, source_count);

    std::size_t offset = kHestHeaderSize;
    std::uint32_t parsed = 0;
    while (parsed < source_count) {
        if (offset + 4U > table.size()) {
            ctx.error(FindingCode::HestDescriptorTruncated, kSig,
                      "HEST error source descriptor header is truncated",
                      static_cast<std::uint64_t>(offset));
            return;
        }
        std::uint16_t type = 0;
        std::uint16_t descriptor_length = 0;
        read_u16(table, offset, type);
        read_u16(table, offset + 2, descriptor_length);

        if (descriptor_length < 4U) {
            ctx.error(FindingCode::HestDescriptorTruncated, kSig,
                      "HEST descriptor Length cannot hold its Type/Length "
                      "header",
                      static_cast<std::uint64_t>(offset + 2));
            return;
        }
        if (offset > table.size() ||
            table.size() - offset < descriptor_length) {
            ctx.error(FindingCode::HestDescriptorTruncated, kSig,
                      "HEST descriptor body runs past the end of the table",
                      static_cast<std::uint64_t>(offset));
            return;
        }

        const std::size_t min_size = minimum_descriptor_size(type);
        if (min_size == 0U) {
            ctx.error(FindingCode::HestUnknownDescriptorType, kSig,
                      "unsupported HEST error source descriptor type",
                      static_cast<std::uint64_t>(offset));
        } else if (descriptor_length < min_size) {
            ctx.error(FindingCode::HestDescriptorTruncated, kSig,
                      "HEST descriptor Length is smaller than the minimum "
                      "size for its type",
                      static_cast<std::uint64_t>(offset + 2));
        } else if (type == kHestGhes || type == kHestGhesV2) {
            audit_ghes_descriptors(ctx, table, type, offset);
        }

        offset += descriptor_length;
        ++parsed;
    }

    if (parsed != source_count) {
        ctx.error(FindingCode::HestSourceCountMismatch, kSig,
                  "fewer descriptors parsed than ErrorSourceCount declares");
    }
    if (offset != table.size()) {
        ctx.error(FindingCode::HestTrailingBytes, kSig,
                  "HEST descriptors do not consume the table exactly; "
                  "trailing or malformed bytes remain",
                  static_cast<std::uint64_t>(offset));
    }
}

// EINJ fixed 48-byte header followed by InjectionEntryCount entries.
// Compact 32-byte entry (this module's audit profile):
//   0..3   InjectionAction (u32)
//   4..7   Instruction     (u32)
//   8      Flags           (u8)
//   9..11  Reserved        (must be zero)
//   12..23 RegisterRegion  (12-byte GAS)
//   24..31 Value           (u64); Mask implicitly all ones
// ACPI 6.x 40-byte entries append an explicit 64-bit Mask at offset 32.
void audit_einj_impl(Context& ctx, Table table) {
    constexpr const char kSig[5] = "EINJ";
    std::uint32_t declared_length = 0;
    validate_common_header(ctx, table, kSig, declared_length);
    if (table.size() < kEinjHeaderSize) {
        ctx.error(FindingCode::TableTooShort, kSig,
                  "EINJ is shorter than its 48-byte header",
                  static_cast<std::uint64_t>(table.size()));
        return;
    }

    std::uint32_t header_size = 0;
    std::uint32_t entry_count = 0;
    read_u32(table, 36, header_size);
    read_u32(table, 40, entry_count);

    if (header_size != kEinjHeaderSize) {
        ctx.error(FindingCode::EinjHeaderSizeInvalid, kSig,
                  "EINJ HeaderSize must be exactly 48", header_size);
    }
    if (!bytes_zero(table, 44, 3)) {
        ctx.error(FindingCode::InvalidReservedField, kSig,
                  "EINJ header Reserved[3] must be zero", 44);
    }

    const std::uint8_t entry_size = ctx.policy.einj_entry_size;
    if (entry_size != 32U && entry_size != 40U) {
        ctx.error(FindingCode::EinjHeaderSizeInvalid, kSig,
                  "EINJ policy entry size must be 32 or 40 bytes",
                  entry_size);
        return;
    }

    const std::uint64_t entries_bytes =
        static_cast<std::uint64_t>(entry_count) * entry_size;
    if (add_overflows(entries_bytes,
                      static_cast<std::uint64_t>(kEinjHeaderSize)) ||
        entries_bytes >
            std::numeric_limits<std::uint32_t>::max() - kEinjHeaderSize) {
        ctx.error(FindingCode::LengthArithmeticOverflow, kSig,
                  "EINJ entry count arithmetic overflows 32-bit Length");
        return;
    }
    const std::uint32_t expected_length = static_cast<std::uint32_t>(
        kEinjHeaderSize + entries_bytes);
    if (expected_length != table.size()) {
        ctx.error(FindingCode::EinjLengthMismatch, kSig,
                  "48 + InjectionEntryCount * entry_size does not equal the "
                  "table Length",
                  expected_length);
    }

    for (std::uint32_t index = 0; index < entry_count; ++index) {
        const std::size_t entry_offset =
            kEinjHeaderSize +
            static_cast<std::size_t>(index) * entry_size;
        if (entry_offset > table.size() ||
            table.size() - entry_offset < entry_size) {
            ctx.error(FindingCode::EinjEntryTruncated, kSig,
                      "EINJ instruction entry is truncated",
                      static_cast<std::uint64_t>(entry_offset));
            return;
        }

        std::uint32_t action = 0;
        std::uint32_t instruction = 0;
        read_u32(table, entry_offset, action);
        read_u32(table, entry_offset + 4, instruction);

        if (!bytes_zero(table, entry_offset + 9, 3)) {
            ctx.error(FindingCode::InvalidReservedField, kSig,
                      "EINJ entry Reserved bytes must be zero",
                      static_cast<std::uint64_t>(entry_offset + 9));
        }

        GasView gas;
        const bool gas_ok =
            parse_gas(ctx, kSig, table, entry_offset + 12, gas);

        if (instruction > kEinjNop) {
            ctx.error(FindingCode::EinjUnknownInstruction, kSig,
                      "EINJ entry uses an unknown Instruction encoding",
                      static_cast<std::uint64_t>(entry_offset + 4));
        }

        // Privileged injection actions are blocked unless explicitly allowed.
        if ((!ctx.policy.allow_error_injection ||
             !ctx.policy.allow_privileged_actions) &&
            (action == kEinjActionSetErrorTypeWithAddress ||
             action == kEinjActionExecuteOperation)) {
            ctx.error(FindingCode::EinjPrivilegedAction, kSig,
                      "unauthorized privileged EINJ action (error type with "
                      "address / execute operation)",
                      static_cast<std::uint64_t>(entry_offset));
        }

        // A SET_ERROR_TYPE entry's Value carries the requested error types.
        if (action == kEinjActionSetErrorType ||
            action == kEinjActionSetErrorTypeWithAddress) {
            std::uint64_t value = 0;
            read_u64(table, entry_offset + 24, value);
            if ((static_cast<std::uint32_t>(value) &
                 ctx.policy.blocked_error_type_mask) != 0U) {
                ctx.error(FindingCode::EinjBlockedErrorType, kSig,
                          "EINJ requests a high-risk memory/PCIe error type "
                          "blocked by policy",
                          static_cast<std::uint64_t>(entry_offset + 24));
            }
        }

        if (gas_ok &&
            (instruction == kEinjWriteRegister ||
             instruction == kEinjWriteRegisterValue)) {
            audit_register_target(ctx, kSig, gas, entry_offset);
        }
    }
}

void audit_gesb_impl(Context& ctx, Table block,
                     std::uint64_t region_length) {
    const std::string table = "GESB";
    if (block.size() < kGesbHeaderSize) {
        ctx.error(FindingCode::GesbTooShort, table,
                  "Generic Error Status Block header is shorter than 20 "
                  "bytes",
                  static_cast<std::uint64_t>(block.size()));
        return;
    }

    std::uint32_t raw_data_offset = 0;
    std::uint32_t raw_data_length = 0;
    std::uint32_t data_length = 0;
    std::uint32_t severity = 0;
    read_u32(block, 4, raw_data_offset);
    read_u32(block, 8, raw_data_length);
    read_u32(block, 12, data_length);
    read_u32(block, 16, severity);

    if (severity > 3U) {
        ctx.error(FindingCode::GesbInvalidSeverity, table,
                  "Generic Error Status Block ErrorSeverity must be <= 3",
                  severity);
    }

    const std::uint64_t data_end =
        20ULL + static_cast<std::uint64_t>(data_length);
    if (data_length > region_length || data_end > region_length) {
        ctx.error(FindingCode::GesbDataLengthOverflow, table,
                  "20 + DataLength exceeds the containing error region "
                  "length",
                  data_end);
    }

    if (raw_data_offset == 0U) {
        if (raw_data_length != 0U) {
            ctx.error(FindingCode::GesbRawDataInconsistent, table,
                      "RawDataOffset is zero but RawDataLength is non-zero");
        }
        return;
    }

    if (raw_data_offset < data_end) {
        ctx.error(FindingCode::GesbRawDataOverlap, table,
                  "RawDataOffset overlaps the 20-byte header or the regular "
                  "error data area",
                  raw_data_offset);
    }
    const std::uint64_t raw_end =
        static_cast<std::uint64_t>(raw_data_offset) +
        static_cast<std::uint64_t>(raw_data_length);
    if (add_overflows(static_cast<std::uint64_t>(raw_data_offset),
                      static_cast<std::uint64_t>(raw_data_length))) {
        ctx.error(FindingCode::GesbRawDataOverflow, table,
                  "RawDataOffset + RawDataLength wraps the 64-bit address "
                  "space");
    } else if (raw_end > region_length) {
        ctx.error(FindingCode::GesbRawDataOverflow, table,
                  "RawDataOffset + RawDataLength exceeds the containing error "
                  "region length",
                  raw_end);
    }
}

void audit_buffer_isolation(Context& ctx) {
    const std::vector<BufferRef>& buffers = *ctx.buffers;
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        for (std::size_t j = i + 1; j < buffers.size(); ++j) {
            if (ranges_overlap(buffers[i].base, buffers[i].size,
                               buffers[j].base, buffers[j].size)) {
                ctx.error(FindingCode::BuffersOverlap, "APEI",
                          "error buffers overlap: " + buffers[i].name +
                              " and " + buffers[j].name);
            }
        }
        for (const ProtectedRegion& protected_region :
             ctx.map->protected_regions) {
            if (ranges_overlap(buffers[i].base, buffers[i].size,
                               protected_region.base,
                               protected_region.size)) {
                ctx.error(FindingCode::BufferInProtectedRegion, "APEI",
                          "error buffer " + buffers[i].name +
                              " overlaps protected region " +
                              protected_region.name);
            }
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

std::uint8_t acpi_checksum(Span<const std::uint8_t> table) noexcept {
    std::uint32_t accumulator = 0;
    for (std::uint8_t byte : table) {
        accumulator =
            static_cast<std::uint32_t>(accumulator + byte) & 0xFFU;
    }
    return static_cast<std::uint8_t>(accumulator);
}

bool AuditResult::ok() const noexcept {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            return false;
        }
    }
    return true;
}

std::size_t AuditResult::error_count() const noexcept {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            ++count;
        }
    }
    return count;
}

std::size_t AuditResult::count(FindingCode code) const noexcept {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

AuditResult audit_bert(Span<const std::uint8_t> table,
                       const PlatformMap& map, const AuditPolicy& policy) {
    AuditResult result;
    std::vector<BufferRef> buffers;
    Context ctx{&map, policy, &result.findings, &buffers};
    validate_whitelist_config(ctx);
    audit_bert_impl(ctx, table);
    audit_buffer_isolation(ctx);
    return result;
}

AuditResult audit_hest(Span<const std::uint8_t> table,
                       const PlatformMap& map, const AuditPolicy& policy) {
    AuditResult result;
    std::vector<BufferRef> buffers;
    Context ctx{&map, policy, &result.findings, &buffers};
    validate_whitelist_config(ctx);
    audit_hest_impl(ctx, table);
    audit_buffer_isolation(ctx);
    return result;
}

AuditResult audit_einj(Span<const std::uint8_t> table,
                       const PlatformMap& map, const AuditPolicy& policy) {
    AuditResult result;
    std::vector<BufferRef> buffers;
    Context ctx{&map, policy, &result.findings, &buffers};
    validate_whitelist_config(ctx);
    audit_einj_impl(ctx, table);
    return result;
}

AuditResult audit_apei(const TableSet& tables, const PlatformMap& map,
                       const AuditPolicy& policy) {
    AuditResult result;
    std::vector<BufferRef> buffers;
    Context ctx{&map, policy, &result.findings, &buffers};
    validate_whitelist_config(ctx);
    if (tables.has_bert) {
        audit_bert_impl(ctx, tables.bert);
    }
    if (tables.has_hest) {
        audit_hest_impl(ctx, tables.hest);
    }
    if (tables.has_einj) {
        audit_einj_impl(ctx, tables.einj);
    }
    audit_buffer_isolation(ctx);
    return result;
}

AuditResult audit_generic_error_status_block(
    Span<const std::uint8_t> block, std::uint64_t region_length) {
    AuditResult result;
    Context ctx{nullptr, AuditPolicy{}, &result.findings, nullptr};
    audit_gesb_impl(ctx, block, region_length);
    return result;
}

}  // namespace apei
