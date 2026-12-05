#ifndef LMDB_AUDIT_SRC_IMAGE_H
#define LMDB_AUDIT_SRC_IMAGE_H

#include "lmdb_audit/lmdb_format.h"

#include <cstddef>
#include <cstdint>

namespace lmdb_audit {
namespace internal {

// Bounds-checked view over the raw image bytes.  Every read is validated;
// the engine never indexes the buffer with an attacker-controlled offset.
class Image {
public:
    Image(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t size() const { return size_; }
    const uint8_t* data() const { return data_; }

    bool read_u8(size_t off, uint8_t& value) const {
        if (off >= size_) return false;
        value = data_[off];
        return true;
    }

    bool read_u16(size_t off, uint16_t& value) const {
        if (off > size_ || size_ - off < sizeof(uint16_t)) return false;
        value = fmt::load_le_u16(data_ + off);
        return true;
    }

    bool read_u32(size_t off, uint32_t& value) const {
        if (off > size_ || size_ - off < sizeof(uint32_t)) return false;
        value = fmt::load_le_u32(data_ + off);
        return true;
    }

    bool read_u64(size_t off, uint64_t& value) const {
        if (off > size_ || size_ - off < sizeof(uint64_t)) return false;
        value = fmt::load_le_u64(data_ + off);
        return true;
    }

    // Returns a pointer to `len` bytes at `off` when fully in bounds.
    const uint8_t* span(size_t off, size_t len) const {
        if (len == 0) return data_ + (off <= size_ ? off : size_);
        if (off > size_ || size_ - off < len) return nullptr;
        return data_ + off;
    }

    // Computes the absolute byte base of page `pgno` under page size `psize`.
    // Returns false on uint64 multiplication wrap (base_out holds the wrapped
    // product) or when the full page range is not inside the image.
    enum class PageAddress { Ok, MulWrap, OutOfBounds };
    PageAddress page_address(uint64_t pgno, uint64_t psize, uint64_t& base_out) const {
        uint64_t product = 0;
        if (!fmt::checked_mul_u64(pgno, psize, product)) {
            base_out = product;
            return PageAddress::MulWrap;
        }
        base_out = product;
        uint64_t end = 0;
        if (!fmt::checked_add_u64(product, psize, end)) {
            return PageAddress::MulWrap;
        }
        if (end > static_cast<uint64_t>(size_)) {
            return PageAddress::OutOfBounds;
        }
        return PageAddress::Ok;
    }

private:
    const uint8_t* data_;
    size_t size_;
};

}  // namespace internal
}  // namespace lmdb_audit

#endif  // LMDB_AUDIT_SRC_IMAGE_H
