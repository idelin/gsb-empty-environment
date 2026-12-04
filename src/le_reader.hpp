#ifndef CRAMFS_GUARD_SRC_LE_READER_HPP
#define CRAMFS_GUARD_SRC_LE_READER_HPP

#include "cramfs_guard/cramfs_guard.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace cramfs_guard::detail {

/// Bounds-checked little-endian view over the image bytes. Every multi-byte
/// read is manual (no unaligned access, host-endian independent) and every
/// access goes through an explicit range check.
class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    std::size_t size() const { return size_; }
    const std::uint8_t* data() const { return data_; }

    bool inBounds(std::uint64_t offset, std::uint64_t length) const {
        if (offset > size_) return false;
        return length <= static_cast<std::uint64_t>(size_) - offset;
    }

    std::uint8_t u8(std::size_t offset) const { return data_[offset]; }

    std::uint16_t u16(std::size_t offset) const {
        return static_cast<std::uint16_t>(
            static_cast<unsigned>(data_[offset]) |
            (static_cast<unsigned>(data_[offset + 1]) << 8));
    }

    std::uint32_t u32(std::size_t offset) const {
        return static_cast<std::uint32_t>(data_[offset]) |
               (static_cast<std::uint32_t>(data_[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(data_[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(data_[offset + 3]) << 24);
    }

    const std::uint8_t* ptr(std::size_t offset) const { return data_ + offset; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

/// Decoded fields of a 12-byte packed `struct cramfs_inode`.
struct InodeBits {
    std::uint16_t mode = 0;
    std::uint16_t uid = 0;
    std::uint8_t gid = 0;
    std::uint32_t size = 0;            // 24-bit uncompressed size
    std::uint32_t namelenWords = 0;    // 6-bit padded name length in 4-byte words
    std::uint32_t offsetUnits = 0;      // 26-bit shift-encoded offset (units of 4)
    std::uint64_t dataOffset = 0;       // offsetUnits << 2, byte address
    std::uint64_t nameRecordBytes = 0;  // namelenWords << 2
};

/// Decode an inode at `offset`. Returns false if the 12-byte record is cut.
inline bool decodeInode(const ByteReader& reader, std::uint64_t offset,
                        InodeBits& out) {
    if (!reader.inBounds(offset, kInodeRecordSize)) return false;
    const std::size_t base = static_cast<std::size_t>(offset);
    const std::uint32_t word0 = reader.u32(base + 0);
    const std::uint32_t word1 = reader.u32(base + 4);
    const std::uint32_t word2 = reader.u32(base + 8);

    out.mode = static_cast<std::uint16_t>(word0 & 0xFFFFu);
    out.uid = static_cast<std::uint16_t>((word0 >> 16) & 0xFFFFu);
    out.size = word1 & kInodeSizeMask;
    out.gid = static_cast<std::uint8_t>((word1 >> kInodeGidShift) & 0xFFu);
    out.namelenWords = word2 & kInodeNamelenMask;
    out.offsetUnits = (word2 >> kInodeOffsetFieldShift) & kInodeOffsetFieldMask;
    out.dataOffset = expandShiftedOffset(out.offsetUnits);
    out.nameRecordBytes = static_cast<std::uint64_t>(out.namelenWords)
                          << kNameWordShift;
    return true;
}

/// Extract the logical name from a padded name record: drop trailing NUL
/// padding and stop at the first embedded NUL.
inline std::string readPaddedName(const ByteReader& reader,
                                  std::uint64_t nameOffset,
                                  std::uint64_t recordBytes) {
    if (recordBytes == 0 ||
        !reader.inBounds(nameOffset, recordBytes)) {
        return {};
    }
    const char* bytes =
        reinterpret_cast<const char*>(reader.ptr(static_cast<std::size_t>(nameOffset)));
    std::size_t length = static_cast<std::size_t>(recordBytes);
    while (length > 0 && bytes[length - 1] == '\0') {
        --length;
    }
    std::size_t realLength = 0;
    while (realLength < length && bytes[realLength] != '\0') {
        ++realLength;
    }
    return std::string(bytes, realLength);
}

}  // namespace cramfs_guard::detail

#endif
