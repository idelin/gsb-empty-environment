// acpivfy/verifier.hpp - single entry point for firmware table verification.
#pragma once

#include <cstddef>
#include <cstdint>
#include <variant>

#include "dmar.hpp"
#include "endian.hpp"
#include "ivrs.hpp"
#include "report.hpp"
#include "sdt.hpp"
#include "sdev.hpp"
#include "tpm2.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::uint32_t kDefaultMaxTableLength = 16U * 1024U * 1024U;
inline constexpr std::uint64_t kDefaultMaxPhysicalAddress =
    1ULL << 52;  // Typical host physical address ceiling.

struct VerifyOptions {
    // Maximum firmware table image the verifier is willing to accept.
    std::uint32_t max_table_length = kDefaultMaxTableLength;
    // Exclusive upper bound of valid host physical addresses.
    std::uint64_t max_physical_address = kDefaultMaxPhysicalAddress;
    // Optional E820/UEFI map; null disables map-based overlap checks.
    const MemoryMap* memory_map = nullptr;
};

struct VerifyResult {
    TableKind kind = TableKind::kUnknown;
    SdtHeader header;
    Report report;
    std::variant<std::monostate, DmarTable, IvrsTable, Tpm2Table, SdevTable>
        table;

    bool Ok() const { return report.Ok(); }
    bool HasError() const { return report.HasError(); }
};

inline VerifyResult VerifyAcpiTable(const std::uint8_t* data,
                                    std::size_t size,
                                    const VerifyOptions& options = {}) {
    VerifyResult result;
    ByteView view(data, size);

    if (view.Empty() || size < kSdtHeaderSize) {
        result.report.Error(Code::kSdtTruncated,
                            "Table image is smaller than the 36-byte SDT header");
        return result;
    }
    if (size > static_cast<std::size_t>(options.max_table_length)) {
        result.report.Error(Code::kSdtOversized,
                            "Table image exceeds the configured length cap");
        return result;
    }

    result.kind = IdentifyTable(view);
    if (result.kind == TableKind::kUnknown) {
        result.report.Error(Code::kUnknownTable,
                            "Table signature is not DMAR, IVRS, TPM2 or SDEV");
        return result;
    }

    std::uint32_t declared_length = 0;
    if (!ParseSdtHeader(view, result.header, declared_length,
                        result.report)) {
        return result;
    }
    if (!VerifyChecksum(view, result.report)) {
        return result;
    }

    const MemoryMap* map = options.memory_map;
    const std::uint64_t address_cap = options.max_physical_address;

    switch (result.kind) {
        case TableKind::kDmar: {
            DmarTable decoded;
            ParseDmar(view, decoded, result.report);
            CheckDmar(decoded, map, address_cap, result.report);
            result.table = std::move(decoded);
            break;
        }
        case TableKind::kIvrs: {
            IvrsTable decoded;
            ParseIvrs(view, decoded, result.report);
            CheckIvrs(decoded, map, address_cap, result.report);
            result.table = std::move(decoded);
            break;
        }
        case TableKind::kTpm2: {
            Tpm2Table decoded;
            ParseTpm2(view, decoded, result.report);
            CheckTpm2(decoded, map, address_cap, result.report);
            result.table = std::move(decoded);
            break;
        }
        case TableKind::kSdev: {
            SdevTable decoded;
            ParseSdev(view, decoded, result.report);
            result.table = std::move(decoded);
            break;
        }
        case TableKind::kUnknown:
            break;
    }
    return result;
}

}  // namespace acpivfy
