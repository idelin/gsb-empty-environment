// Test-only builders for little-endian BERT/HEST/EINJ/GAS/GESB blobs.
#ifndef APEI_AUDIT_TESTS_BUILDERS_HPP
#define APEI_AUDIT_TESTS_BUILDERS_HPP

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "apei_audit/apei_audit.h"

namespace testbuild {

using Bytes = std::vector<std::uint8_t>;

inline void put_u8(Bytes& b, std::size_t offset, std::uint8_t value) {
    b[offset] = value;
}

inline void put_u16(Bytes& b, std::size_t offset, std::uint16_t value) {
    b[offset] = static_cast<std::uint8_t>(value);
    b[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

inline void put_u32(Bytes& b, std::size_t offset, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        b[offset + static_cast<std::size_t>(shift / 8)] =
            static_cast<std::uint8_t>(value >> shift);
    }
}

inline void put_u64(Bytes& b, std::size_t offset, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        b[offset + static_cast<std::size_t>(shift / 8)] =
            static_cast<std::uint8_t>(value >> shift);
    }
}

inline void put_signature(Bytes& b, const char (&sig)[5]) {
    for (int i = 0; i < 4; ++i) {
        b[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(sig[i]);
    }
}

// Recalculate the ACPI 8-bit additive checksum into header byte 9.
inline void fix_checksum(Bytes& b) {
    std::uint32_t sum = 0;
    for (std::uint8_t byte : b) {
        sum = static_cast<std::uint32_t>(sum + byte) & 0xFFU;
    }
    b[9] = static_cast<std::uint8_t>(
        (static_cast<std::uint32_t>(256) - sum) & 0xFFU);
}

inline Bytes make_header(const char (&sig)[5], std::uint32_t length) {
    Bytes b(length, 0);
    put_signature(b, sig);
    put_u32(b, 4, length);
    b[8] = 1;  // Revision
    return b;
}

// 12-byte Generic Address Structure.
inline void put_gas(Bytes& b, std::size_t offset, std::uint8_t asid,
                    std::uint8_t bit_width, std::uint8_t bit_offset,
                    std::uint8_t access_size, std::uint64_t address) {
    put_u8(b, offset, asid);
    put_u8(b, offset + 1, bit_width);
    put_u8(b, offset + 2, bit_offset);
    put_u8(b, offset + 3, access_size);
    put_u64(b, offset + 4, address);
}

inline Bytes make_bert(std::uint32_t region_length,
                       std::uint64_t region_address) {
    Bytes b = make_header("BERT", apei::kBertTableSize);
    put_u32(b, 36, region_length);
    put_u64(b, 40, region_address);
    fix_checksum(b);
    return b;
}

// GHES (type 9, 84 bytes) descriptor.
inline void put_ghes(Bytes& b, std::size_t offset, std::uint16_t type,
                     std::uint16_t length, std::uint64_t status_address,
                     std::uint32_t log_length, std::uint64_t ack_address,
                     std::uint8_t ack_asid) {
    put_u16(b, offset, type);
    put_u16(b, offset + 2, length);
    put_u16(b, offset + 4, 1);  // SourceId
    // ErrorStatusAddress GAS at +20
    put_gas(b, offset + 20, apei::kGasSystemMemory, 64, 0, 4,
            status_address);
    put_u32(b, offset + 32, log_length);  // Error Block Length
    // ReadAckRegister GAS at +64
    put_gas(b, offset + 64, ack_asid, 32, 0, 3, ack_address);
}

inline Bytes make_hest_with_ghes(std::uint64_t ghes_status,
                                 std::uint32_t ghes_length,
                                 std::uint64_t ghes_v2_status,
                                 std::uint32_t ghes_v2_length) {
    constexpr std::uint16_t kGhesSize = 84;
    constexpr std::uint16_t kGhesV2Size = 108;
    const std::uint32_t length = apei::kHestHeaderSize + kGhesSize +
                                 kGhesV2Size;
    Bytes b = make_header("HEST", length);
    put_u32(b, 36, 2);  // ErrorSourceCount

    std::size_t offset = apei::kHestHeaderSize;
    put_ghes(b, offset, apei::kHestGhes, kGhesSize, ghes_status, ghes_length,
             ghes_status + 0x1000, apei::kGasSystemMemory);
    offset += kGhesSize;

    put_ghes(b, offset, apei::kHestGhesV2, kGhesV2Size, ghes_v2_status,
             ghes_v2_length, ghes_v2_status + 0x1000,
             apei::kGasSystemMemory);
    // GHESv2 queue: length at +88, GAS at +92
    put_u32(b, offset + 88, 0x200);
    put_gas(b, offset + 92, apei::kGasSystemMemory, 64, 0, 4,
            ghes_v2_status + 0x2000);

    fix_checksum(b);
    return b;
}

// Compact 32-byte EINJ entry.
inline void put_einj_entry(Bytes& b, std::size_t offset,
                           std::uint32_t action, std::uint32_t instruction,
                           std::uint8_t asid, std::uint64_t address,
                           std::uint64_t value) {
    put_u32(b, offset, action);
    put_u32(b, offset + 4, instruction);
    put_u8(b, offset + 8, 0);  // Flags
    // reserved 9..11 stay zero from initialization
    put_gas(b, offset + 12, asid, 32, 0, 3, address);
    put_u64(b, offset + 24, value);
}

struct EinjSpec {
    std::uint32_t action;
    std::uint32_t instruction;
    std::uint8_t asid;
    std::uint64_t address;
    std::uint64_t value;
};

inline Bytes make_einj(const std::vector<EinjSpec>& entries) {
    const std::uint32_t length = static_cast<std::uint32_t>(
        apei::kEinjHeaderSize +
        entries.size() * static_cast<std::size_t>(32));
    Bytes b = make_header("EINJ", length);
    put_u32(b, 36, apei::kEinjHeaderSize);  // HeaderSize
    put_u32(b, 40, static_cast<std::uint32_t>(entries.size()));
    // InjectionFlags at 43, Reserved[3] 44..46 stay zero
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const EinjSpec& spec = entries[i];
        put_einj_entry(b, apei::kEinjHeaderSize + i * 32, spec.action,
                       spec.instruction, spec.asid, spec.address,
                       spec.value);
    }
    fix_checksum(b);
    return b;
}

// ACPI 6.x style EINJ with explicit 64-bit Mask and 40-byte entries.
inline Bytes make_einj40(const std::vector<EinjSpec>& entries) {
    const std::uint32_t length = static_cast<std::uint32_t>(
        apei::kEinjHeaderSize +
        entries.size() * static_cast<std::size_t>(40));
    Bytes b = make_header("EINJ", length);
    put_u32(b, 36, apei::kEinjHeaderSize);
    put_u32(b, 40, static_cast<std::uint32_t>(entries.size()));
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::size_t offset =
            apei::kEinjHeaderSize + i * static_cast<std::size_t>(40);
        const EinjSpec& spec = entries[i];
        put_u32(b, offset, spec.action);
        put_u32(b, offset + 4, spec.instruction);
        put_u8(b, offset + 8, 0);
        put_gas(b, offset + 12, spec.asid, 32, 0, 3, spec.address);
        put_u64(b, offset + 24, spec.value);
        put_u64(b, offset + 32, 0xFFFFFFFFFFFFFFFFULL);  // Mask
    }
    fix_checksum(b);
    return b;
}

// 20-byte Generic Error Status Block header.
inline Bytes make_gesb(std::uint32_t raw_offset, std::uint32_t raw_length,
                       std::uint32_t data_length,
                       std::uint32_t severity) {
    Bytes b(20, 0);
    put_u32(b, 0, 0);       // BlockStatus
    put_u32(b, 4, raw_offset);
    put_u32(b, 8, raw_length);
    put_u32(b, 12, data_length);
    put_u32(b, 16, severity);
    return b;
}

}  // namespace testbuild

#endif  // APEI_AUDIT_TESTS_BUILDERS_HPP
