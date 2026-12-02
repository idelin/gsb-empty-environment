#ifndef JFSVERIFY_BYTE_IMAGE_HPP
#define JFSVERIFY_BYTE_IMAGE_HPP

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace jfsverify {

// Bounds-checked, read-only view over a disk image byte buffer.
// All multi-byte JFS fields are little-endian on the Linux JFS on-disk
// format targeted by this library.
class ImageView {
public:
    ImageView() = default;
    ImageView(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    explicit ImageView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    bool read_bytes(std::size_t offset, void* destination, std::size_t length) const;

    bool get_u8(std::size_t offset, std::uint8_t& value) const;
    bool get_le16(std::size_t offset, std::uint16_t& value) const;
    bool get_le32(std::size_t offset, std::uint32_t& value) const;
    bool get_le64(std::size_t offset, std::uint64_t& value) const;

    // Returns a view covering [offset, offset + length).
    bool slice(std::size_t offset, std::size_t length, ImageView& out) const;

    bool magic_at(std::size_t offset, const char magic[4]) const;

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Reads an entire file into memory.  Uses only the C++17 standard library.
bool load_image_file(const std::string& path, std::vector<std::uint8_t>& out,
                     std::string& error);

// Checked unsigned addition.  Returns false on overflow.
bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& result);

// Returns floor(log2(value)) for value > 0, or -1 for zero.
int floor_log2(std::uint32_t value);

}  // namespace jfsverify

#endif  // JFSVERIFY_BYTE_IMAGE_HPP
