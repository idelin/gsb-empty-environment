// acpivfy/sdt.hpp - generic 36-byte ACPI System Description Table header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "endian.hpp"
#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::size_t kSdtHeaderSize = 36;

inline TableKind IdentifyTable(const ByteView& table) {
    if (!table.InBounds(0, 4)) {
        return TableKind::kUnknown;
    }
    const char* sig = reinterpret_cast<const char*>(table.Data());
    if (std::memcmp(sig, "DMAR", 4) == 0) {
        return TableKind::kDmar;
    }
    if (std::memcmp(sig, "IVRS", 4) == 0) {
        return TableKind::kIvrs;
    }
    if (std::memcmp(sig, "TPM2", 4) == 0) {
        return TableKind::kTpm2;
    }
    if (std::memcmp(sig, "SDEV", 4) == 0) {
        return TableKind::kSdev;
    }
    return TableKind::kUnknown;
}

// ACPI checksum: the sum of every byte in the table must be 0 mod 256.
inline bool VerifyChecksum(const ByteView& table, Report& report) {
    std::uint16_t sum = 0;
    for (std::size_t index = 0; index < table.Size(); ++index) {
        sum = static_cast<std::uint16_t>(sum + table.U8(index));
    }
    if ((sum & 0xFFU) != 0U) {
        report.Error(Code::kSdtBadChecksum,
                     "ACPI table byte checksum is non-zero modulo 256");
        return false;
    }
    return true;
}

// Parses and validates the common SDT header. The returned length is the
// firmware-declared table Length field, already checked against the image.
inline bool ParseSdtHeader(ByteView table, SdtHeader& header,
                           std::uint32_t& declared_length, Report& report) {
    if (!table.CheckRange(0, kSdtHeaderSize, report, Code::kSdtTruncated,
                          "SDT header")) {
        return false;
    }

    declared_length = table.U32(4);
    if (declared_length < kSdtHeaderSize) {
        report.Error(Code::kSdtBadLength,
                     "SDT Length is smaller than the 36-byte header", 4);
        return false;
    }
    if (static_cast<std::size_t>(declared_length) != table.Size()) {
        report.Error(Code::kSdtBadLength,
                     "SDT Length does not match the supplied table image", 4);
        return false;
    }

    std::memcpy(header.signature, table.Data(), 4);
    header.signature[4] = '\0';
    header.length = declared_length;
    header.revision = table.U8(8);
    header.checksum = table.U8(9);
    std::memcpy(header.oem_id, table.Data() + 10, 6);
    header.oem_id[6] = '\0';
    std::memcpy(header.oem_table_id, table.Data() + 16, 8);
    header.oem_table_id[8] = '\0';
    header.oem_revision = table.U32(24);
    header.asl_compiler_id = table.U32(28);
    header.asl_compiler_revision = table.U32(32);
    return true;
}

}  // namespace acpivfy
