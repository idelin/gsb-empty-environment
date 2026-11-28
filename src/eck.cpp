#include "zfsv/eck.h"

#include <vector>

#include "zfsv/fletcher.h"

namespace zfsv {

Checksum label_verifier(uint64_t phys_offset) {
    Checksum v{{phys_offset, phys_offset, phys_offset, phys_offset}};
    return v;
}

static Checksum label_checksum(const uint8_t* block, size_t block_size,
                               uint64_t phys_offset) {
    std::vector<uint8_t> tmp(block, block + block_size);
    const Checksum verifier = label_verifier(phys_offset);
    uint8_t* cksum_field = tmp.data() + (block_size - kEckSize + 8);
    for (size_t i = 0; i < 4; ++i) {
        write_le64(cksum_field + i * 8, verifier.word[i]);
    }
    return fletcher4_le(tmp.data(), tmp.size());
}

bool verify_eck_tail(const uint8_t* block, size_t block_size,
                     uint64_t phys_offset) {
    if (block_size < kEckSize || (block_size % sizeof(uint64_t)) != 0) {
        return false;
    }
    const uint8_t* eck = block + (block_size - kEckSize);
    if (read_le64(eck) != kEckMagic) {
        return false;
    }
    const Checksum expected = label_checksum(block, block_size, phys_offset);
    Checksum stored{};
    for (size_t i = 0; i < 4; ++i) {
        stored.word[i] = read_le64(eck + 8 + i * 8);
    }
    return stored == expected;
}

void seal_eck_tail(uint8_t* block, size_t block_size, uint64_t phys_offset) {
    uint8_t* eck = block + (block_size - kEckSize);
    write_le64(eck, kEckMagic);
    const Checksum sum = label_checksum(block, block_size, phys_offset);
    for (size_t i = 0; i < 4; ++i) {
        write_le64(eck + 8 + i * 8, sum.word[i]);
    }
}

} // namespace zfsv
