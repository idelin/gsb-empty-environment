#include "radix_audit/tables.hpp"

#include "radix_audit/endian.hpp"

namespace radix_audit {

using namespace ppc_radix;

RootDescriptor decodePowerIsaRootDescriptor(uint64_t dw0, bool patb_dw0) {
    RootDescriptor root;
    root.raw = dw0;
    root.format = PatbFormat::PowerIsa30Packed;
    root.hr = static_cast<uint8_t>((dw0 & PATE0_HR) != 0);

    const uint64_t high_rts = (dw0 >> 58) & UINT64_C(0x18);
    const uint64_t low_rts = (dw0 >> 5) & UINT64_C(0x07);
    root.rts_code = static_cast<uint8_t>(high_rts | low_rts);
    root.address_bits = static_cast<uint32_t>(RTS_ADDRESS_BASE + root.rts_code);
    root.rpds = static_cast<uint8_t>(dw0 & ROOT_RPDS_MASK);
    root.root_address = dw0 & ROOT_RPDB_MASK;

    if (!patb_dw0) {
        root.hr = 0;
    }
    return root;
}

RootDescriptor decodeCompact44RootDescriptor(uint64_t dw0) {
    RootDescriptor root;
    root.raw = dw0;
    root.format = PatbFormat::Compact44;
    root.hr = static_cast<uint8_t>((dw0 & COMPACT_HR_MASK) != 0);
    root.rts_code = static_cast<uint8_t>((dw0 & COMPACT_RTS_MASK) >> COMPACT_RTS_SHIFT);
    root.address_bits = static_cast<uint32_t>(RTS_ADDRESS_BASE + root.rts_code);
    root.rpds = static_cast<uint8_t>(dw0 & COMPACT_RPDS_MASK);
    root.root_address = dw0 & COMPACT_ROOT_MASK;
    return root;
}

PatbEntry parsePatbEntry(const uint8_t bytes[16], PatbFormat format) {
    PatbEntry entry;
    for (std::size_t i = 0; i < entry.bytes.size(); ++i) {
        entry.bytes[i] = bytes[i];
    }
    entry.dw0 = endian::load_be64(entry.bytes.data());
    entry.dw1 = endian::load_be64(entry.bytes.data() + 8);

    if (format == PatbFormat::PowerIsa30Packed) {
        entry.root = decodePowerIsaRootDescriptor(entry.dw0, true);
    } else {
        entry.root = decodeCompact44RootDescriptor(entry.dw0);
    }

    entry.prtb_base = entry.dw1 & PATE1_PRTB_MASK;
    entry.prts = static_cast<uint8_t>(entry.dw1 & PATE1_PRTS_MASK);
    entry.prtb_size = prtbTableSize(entry.prts);
    entry.guest_radix = (entry.dw1 & PATE1_GR) != 0;
    return entry;
}

PatbEntry parsePatbEntry(const std::array<uint8_t, 16>& bytes, PatbFormat format) {
    return parsePatbEntry(bytes.data(), format);
}

PrtbEntry parsePrtbEntry(const uint8_t bytes[16], uint32_t pid, PatbFormat format) {
    PrtbEntry entry;
    entry.pid = pid;
    for (std::size_t i = 0; i < entry.bytes.size(); ++i) {
        entry.bytes[i] = bytes[i];
    }
    entry.dw0 = endian::load_be64(entry.bytes.data());
    entry.dw1 = endian::load_be64(entry.bytes.data() + 8);

    if (format == PatbFormat::PowerIsa30Packed) {
        entry.root = decodePowerIsaRootDescriptor(entry.dw0, false);
    } else {
        entry.root = decodeCompact44RootDescriptor(entry.dw0);
    }
    return entry;
}

PrtbEntry parsePrtbEntry(const std::array<uint8_t, 16>& bytes, uint32_t pid,
                         PatbFormat format) {
    return parsePrtbEntry(bytes.data(), pid, format);
}

uint64_t encodePowerIsaRootDw0(uint64_t root_address, uint8_t rpds,
                               uint32_t address_bits, bool hr) {
    uint64_t dw0 = 0;
    if (hr) {
        dw0 |= PATE0_HR;
    }
    if (address_bits >= RTS_ADDRESS_BASE && address_bits <= 62) {
        const uint8_t rts_code = static_cast<uint8_t>(address_bits - RTS_ADDRESS_BASE);
        dw0 |= static_cast<uint64_t>(rts_code & UINT8_C(0x07)) << 5;
        dw0 |= static_cast<uint64_t>((rts_code >> 3) & UINT8_C(0x03)) << 61;
    }
    dw0 |= root_address & ROOT_RPDB_MASK;
    dw0 |= static_cast<uint64_t>(rpds) & ROOT_RPDS_MASK;
    return dw0;
}

uint64_t encodeCompact44RootDw0(uint64_t root_address, uint8_t rts_code,
                                 uint8_t rpds, bool hr) {
    uint64_t dw0 = 0;
    if (hr) {
        dw0 |= COMPACT_HR_MASK;
    }
    dw0 |= static_cast<uint64_t>(rts_code & UINT8_C(0x1F)) << COMPACT_RTS_SHIFT;
    dw0 |= root_address & COMPACT_ROOT_MASK;
    dw0 |= static_cast<uint64_t>(rpds) & COMPACT_RPDS_MASK;
    return dw0;
}

uint64_t encodePatbDw1(uint64_t prtb_base, uint8_t prts, bool guest_radix) {
    uint64_t dw1 = prtb_base & PATE1_PRTB_MASK;
    dw1 |= static_cast<uint64_t>(prts) & PATE1_PRTS_MASK;
    if (guest_radix) {
        dw1 |= PATE1_GR;
    }
    return dw1;
}

uint64_t prtbTableSize(uint8_t prts) {
    if (prts > PRTS_MAX_ENCODING) {
        return 0;
    }
    return UINT64_C(1) << (12 + prts);
}

uint64_t prtbEntryCount(uint8_t prts) {
    const uint64_t size = prtbTableSize(prts);
    return size == 0 ? 0 : size / 16;
}

}  // namespace radix_audit
