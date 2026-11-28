// Read-only image abstraction. Embedders can back it by memory, a file
// descriptor, or any random-access source; the verifier only needs
// bounded random reads.
#ifndef ZFSV_IMAGE_H
#define ZFSV_IMAGE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace zfsv {

class IImage {
  public:
    virtual ~IImage() = default;
    virtual uint64_t size() const = 0;
    // Reads exactly `len` bytes at absolute byte `offset` into `out`.
    // Returns false when the range is not fully inside the image or the
    // underlying medium failed.
    virtual bool read_at(uint64_t offset, uint8_t* out, size_t len) const = 0;
};

// Image backed by an in-memory buffer (keeps its own copy).
class MemoryImage final : public IImage {
  public:
    explicit MemoryImage(std::vector<uint8_t> data) : data_(std::move(data)) {}

    uint64_t size() const override { return data_.size(); }

    bool read_at(uint64_t offset, uint8_t* out, size_t len) const override {
        if (offset > data_.size() || len > data_.size() - offset) {
            return false;
        }
        std::copy_n(data_.data() + offset, len, out);
        return true;
    }

  private:
    std::vector<uint8_t> data_;
};

} // namespace zfsv

#endif // ZFSV_IMAGE_H
