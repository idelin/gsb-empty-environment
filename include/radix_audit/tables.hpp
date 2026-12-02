#pragma once

#include <array>
#include <cstdint>

#include "radix_audit/types.hpp"

namespace radix_audit {

namespace ppc_radix {

constexpr uint64_t PATE0_HR = UINT64_C(0x8000000000000000);
constexpr uint64_t PATE1_GR = UINT64_C(0x8000000000000000);
constexpr uint64_t PATE1_PRTB_MASK = UINT64_C(0x0FFFFFFFFFFFF000);
constexpr uint64_t PATE1_PRTS_MASK = UINT64_C(0x000000000000001F);
constexpr uint32_t PRTS_MAX_ENCODING = 24;

constexpr uint64_t ROOT_RPDB_MASK = UINT64_C(0x0FFFFFFFFFFFFF00);
constexpr uint64_t ROOT_RPDS_MASK = UINT64_C(0x000000000000001F);
constexpr uint32_t RTS_ADDRESS_BASE = 31;

constexpr uint64_t PTE_VALID = UINT64_C(0x8000000000000000);
constexpr uint64_t PTE_LEAF = UINT64_C(0x4000000000000000);
constexpr uint64_t PTE_SW0 = UINT64_C(0x2000000000000000);
constexpr uint64_t PTE_RPN_MASK = UINT64_C(0x01FFFFFFFFFFF000);
constexpr uint64_t PTE_SW1 = UINT64_C(0x0000000000000E00);
constexpr uint64_t PTE_EAA_PRIV = UINT64_C(0x0000000000000008);
constexpr uint64_t PTE_EAA_READ = UINT64_C(0x0000000000000004);
constexpr uint64_t PTE_EAA_RW = UINT64_C(0x0000000000000002);
constexpr uint64_t PTE_EAA_EXECUTE = UINT64_C(0x0000000000000001);

constexpr uint64_t PDE_NLS_MASK = ROOT_RPDS_MASK;
constexpr uint64_t PDE_NLB_MASK = ROOT_RPDB_MASK;

constexpr uint64_t COMPACT_HR_MASK = PTE_VALID;
constexpr uint32_t COMPACT_RTS_SHIFT = 58;
constexpr uint64_t COMPACT_RTS_MASK = UINT64_C(0x000000000000001F) << COMPACT_RTS_SHIFT;
constexpr uint32_t COMPACT_ROOT_BITS = 44;
constexpr uint32_t COMPACT_ROOT_SHIFT = 8;
constexpr uint64_t COMPACT_ROOT_MASK =
    ((UINT64_C(1) << COMPACT_ROOT_BITS) - 1) << COMPACT_ROOT_SHIFT;
constexpr uint64_t COMPACT_RPDS_MASK = ROOT_RPDS_MASK;

}  // namespace ppc_radix

struct RootDescriptor {
    uint64_t raw = 0;
    PatbFormat format = PatbFormat::PowerIsa30Packed;
    uint8_t hr = 0;
    uint8_t rts_code = 0;
    uint32_t address_bits = 0;
    uint8_t rpds = 0;
    uint64_t root_address = 0;
};

struct PatbEntry {
    std::array<uint8_t, 16> bytes{};
    uint64_t dw0 = 0;
    uint64_t dw1 = 0;
    RootDescriptor root;
    uint64_t prtb_base = 0;
    uint8_t prts = 0;
    uint64_t prtb_size = 0;
    bool guest_radix = false;
};

struct PrtbEntry {
    std::array<uint8_t, 16> bytes{};
    uint64_t dw0 = 0;
    uint64_t dw1 = 0;
    RootDescriptor root;
    uint32_t pid = 0;
};

RootDescriptor decodePowerIsaRootDescriptor(uint64_t dw0, bool patb_dw0);
RootDescriptor decodeCompact44RootDescriptor(uint64_t dw0);

PatbEntry parsePatbEntry(const uint8_t bytes[16],
                          PatbFormat format = PatbFormat::PowerIsa30Packed);
PatbEntry parsePatbEntry(const std::array<uint8_t, 16>& bytes,
                          PatbFormat format = PatbFormat::PowerIsa30Packed);

PrtbEntry parsePrtbEntry(const uint8_t bytes[16], uint32_t pid,
                        PatbFormat format = PatbFormat::PowerIsa30Packed);
PrtbEntry parsePrtbEntry(const std::array<uint8_t, 16>& bytes, uint32_t pid,
                         PatbFormat format = PatbFormat::PowerIsa30Packed);

uint64_t encodePowerIsaRootDw0(uint64_t root_address, uint8_t rpds,
                               uint32_t address_bits, bool hr);
uint64_t encodeCompact44RootDw0(uint64_t root_address, uint8_t rts_code,
                                  uint8_t rpds, bool hr);
uint64_t encodePatbDw1(uint64_t prtb_base, uint8_t prts, bool guest_radix);

uint64_t prtbTableSize(uint8_t prts);
uint64_t prtbEntryCount(uint8_t prts);

}  // namespace radix_audit
