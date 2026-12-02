#include "jfsverify/xad.hpp"

#include <cstring>
#include <sstream>

#include "jfsverify/byte_image.hpp"

namespace jfsverify {

bool Xad::logical_end(std::uint64_t& end) const {
    return checked_add(logical_offset, length, end);
}

bool Xad::phys_end(std::uint64_t& end) const {
    return checked_add(phys_addr, length, end);
}

Xad decode_xad(const std::uint8_t* bytes) {
    Xad xad;
    xad.flag = bytes[0];

    const std::uint8_t off1 = bytes[3];
    std::uint32_t off2 = 0;
    // Explicit little-endian decode (the on-disk format is LE).
    off2 = static_cast<std::uint32_t>(bytes[4]) |
           (static_cast<std::uint32_t>(bytes[5]) << 8) |
           (static_cast<std::uint32_t>(bytes[6]) << 16) |
           (static_cast<std::uint32_t>(bytes[7]) << 24);

    std::uint32_t len_addr = 0;
    len_addr = static_cast<std::uint32_t>(bytes[8]) |
               (static_cast<std::uint32_t>(bytes[9]) << 8) |
               (static_cast<std::uint32_t>(bytes[10]) << 16) |
               (static_cast<std::uint32_t>(bytes[11]) << 24);

    std::uint32_t addr2 = 0;
    addr2 = static_cast<std::uint32_t>(bytes[12]) |
            (static_cast<std::uint32_t>(bytes[13]) << 8) |
            (static_cast<std::uint32_t>(bytes[14]) << 16) |
            (static_cast<std::uint32_t>(bytes[15]) << 24);

    // Kernel PXDlength/PXDaddress encoding: length occupies the low 24
    // bits of len_addr; the high 8 bits are addr1 (MSBs of the 40-bit
    // physical address).
    xad.length = static_cast<std::uint64_t>(len_addr & kXad24BitMask);
    const std::uint64_t addr1 =
        static_cast<std::uint64_t>((len_addr >> 24) & 0xFFU);
    xad.logical_offset =
        (static_cast<std::uint64_t>(off1) << 32) | off2;
    xad.phys_addr = (addr1 << 32) | addr2;
    return xad;
}

void encode_xad(std::uint8_t* bytes, const Xad& xad) {
    std::memset(bytes, 0, kXadSize);
    bytes[0] = xad.flag;

    const std::uint64_t logical = xad.logical_offset & kXad40BitMask;
    bytes[3] = static_cast<std::uint8_t>((logical >> 32) & 0xFFU);
    const std::uint32_t off2 = static_cast<std::uint32_t>(logical & 0xFFFFFFFFU);
    bytes[4] = static_cast<std::uint8_t>(off2 & 0xFFU);
    bytes[5] = static_cast<std::uint8_t>((off2 >> 8) & 0xFFU);
    bytes[6] = static_cast<std::uint8_t>((off2 >> 16) & 0xFFU);
    bytes[7] = static_cast<std::uint8_t>((off2 >> 24) & 0xFFU);

    const std::uint64_t phys = xad.phys_addr & kXad40BitMask;
    const std::uint32_t length24 =
        static_cast<std::uint32_t>(xad.length & kXad24BitMask);
    const std::uint32_t addr1 =
        static_cast<std::uint32_t>((phys >> 32) & 0xFFU);
    const std::uint32_t len_addr = length24 | (addr1 << 24);
    bytes[8] = static_cast<std::uint8_t>(len_addr & 0xFFU);
    bytes[9] = static_cast<std::uint8_t>((len_addr >> 8) & 0xFFU);
    bytes[10] = static_cast<std::uint8_t>((len_addr >> 16) & 0xFFU);
    bytes[11] = static_cast<std::uint8_t>((len_addr >> 24) & 0xFFU);

    const std::uint32_t addr2 = static_cast<std::uint32_t>(phys & 0xFFFFFFFFU);
    bytes[12] = static_cast<std::uint8_t>(addr2 & 0xFFU);
    bytes[13] = static_cast<std::uint8_t>((addr2 >> 8) & 0xFFU);
    bytes[14] = static_cast<std::uint8_t>((addr2 >> 16) & 0xFFU);
    bytes[15] = static_cast<std::uint8_t>((addr2 >> 24) & 0xFFU);
}

Pxd decode_pxd(const std::uint8_t* bytes) {
    Pxd pxd;
    std::uint32_t len_addr = 0;
    len_addr = static_cast<std::uint32_t>(bytes[0]) |
               (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) |
               (static_cast<std::uint32_t>(bytes[3]) << 24);
    std::uint32_t addr2 = 0;
    addr2 = static_cast<std::uint32_t>(bytes[4]) |
            (static_cast<std::uint32_t>(bytes[5]) << 8) |
            (static_cast<std::uint32_t>(bytes[6]) << 16) |
            (static_cast<std::uint32_t>(bytes[7]) << 24);
    pxd.length = len_addr & kXad24BitMask;
    const std::uint64_t addr1 =
        static_cast<std::uint64_t>((len_addr >> 24) & 0xFFU);
    pxd.address = (addr1 << 32) | addr2;
    return pxd;
}

void encode_pxd(std::uint8_t* bytes, std::uint64_t address,
                std::uint32_t length) {
    const std::uint64_t phys = address & kXad40BitMask;
    const std::uint32_t len24 = length & static_cast<std::uint32_t>(kXad24BitMask);
    const std::uint32_t addr1 =
        static_cast<std::uint32_t>((phys >> 32) & 0xFFU);
    const std::uint32_t len_addr = len24 | (addr1 << 24);
    bytes[0] = static_cast<std::uint8_t>(len_addr & 0xFFU);
    bytes[1] = static_cast<std::uint8_t>((len_addr >> 8) & 0xFFU);
    bytes[2] = static_cast<std::uint8_t>((len_addr >> 16) & 0xFFU);
    bytes[3] = static_cast<std::uint8_t>((len_addr >> 24) & 0xFFU);
    const std::uint32_t addr2 = static_cast<std::uint32_t>(phys & 0xFFFFFFFFU);
    bytes[4] = static_cast<std::uint8_t>(addr2 & 0xFFU);
    bytes[5] = static_cast<std::uint8_t>((addr2 >> 8) & 0xFFU);
    bytes[6] = static_cast<std::uint8_t>((addr2 >> 16) & 0xFFU);
    bytes[7] = static_cast<std::uint8_t>((addr2 >> 24) & 0xFFU);
}

std::string describe_xad(const Xad& xad) {
    std::ostringstream out;
    out << "off=" << xad.logical_offset << " len=" << xad.length
        << " addr=0x" << std::hex << xad.phys_addr << std::dec
        << " flag=0x" << std::hex << static_cast<unsigned>(xad.flag)
        << std::dec;
    return out.str();
}

}  // namespace jfsverify
