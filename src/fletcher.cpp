#include "zfsv/fletcher.h"

namespace zfsv {

Checksum fletcher4(const void* data, size_t size, Endian endian) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    const size_t words = size / sizeof(uint64_t);
    uint64_t a = 0;
    uint64_t b = 0;
    uint64_t c = 0;
    uint64_t d = 0;
    for (size_t i = 0; i < words; ++i) {
        const uint64_t w = (endian == Endian::kLittle)
                               ? read_le64(p + i * sizeof(uint64_t))
                               : read_be64(p + i * sizeof(uint64_t));
        a += w;
        b += a;
        c += b;
        d += c;
    }
    Checksum out{{a, b, c, d}};
    return out;
}

} // namespace zfsv
