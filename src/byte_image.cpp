#include "jfsverify/byte_image.hpp"

#include <cstring>
#include <fstream>
#include <limits>

namespace jfsverify {

bool ImageView::read_bytes(std::size_t offset, void* destination,
                           std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (data_ == nullptr || offset > size_ || length > size_ - offset) {
        return false;
    }
    std::memcpy(destination, data_ + offset, length);
    return true;
}

bool ImageView::get_u8(std::size_t offset, std::uint8_t& value) const {
    return read_bytes(offset, &value, sizeof(value));
}

bool ImageView::get_le16(std::size_t offset, std::uint16_t& value) const {
    std::uint8_t bytes[2] = {0, 0};
    if (!read_bytes(offset, bytes, sizeof(bytes))) {
        return false;
    }
    value = static_cast<std::uint16_t>(
        static_cast<unsigned>(bytes[0]) |
        (static_cast<unsigned>(bytes[1]) << 8));
    return true;
}

bool ImageView::get_le32(std::size_t offset, std::uint32_t& value) const {
    std::uint8_t bytes[4] = {0, 0, 0, 0};
    if (!read_bytes(offset, bytes, sizeof(bytes))) {
        return false;
    }
    value = static_cast<std::uint32_t>(bytes[0]) |
            (static_cast<std::uint32_t>(bytes[1]) << 8) |
            (static_cast<std::uint32_t>(bytes[2]) << 16) |
            (static_cast<std::uint32_t>(bytes[3]) << 24);
    return true;
}

bool ImageView::get_le64(std::size_t offset, std::uint64_t& value) const {
    std::uint8_t bytes[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    if (!read_bytes(offset, bytes, sizeof(bytes))) {
        return false;
    }
    value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    }
    return true;
}

bool ImageView::slice(std::size_t offset, std::size_t length,
                      ImageView& out) const {
    if (length == 0) {
        out = ImageView();
        return true;
    }
    if (data_ == nullptr || offset > size_ || length > size_ - offset) {
        return false;
    }
    out = ImageView(data_ + offset, length);
    return true;
}

bool ImageView::magic_at(std::size_t offset, const char magic[4]) const {
    std::uint8_t actual[4] = {0, 0, 0, 0};
    if (!read_bytes(offset, actual, 4)) {
        return false;
    }
    return std::memcmp(actual, magic, 4) == 0;
}

bool load_image_file(const std::string& path,
                     std::vector<std::uint8_t>& out, std::string& error) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream.is_open()) {
        error = "cannot open image file: " + path;
        return false;
    }
    const std::streamoff length = stream.tellg();
    if (length < 0) {
        error = "cannot determine image size: " + path;
        return false;
    }
    stream.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(length));
    if (length > 0 &&
        !stream.read(reinterpret_cast<char*>(out.data()), length)) {
        error = "failed reading image file: " + path;
        return false;
    }
    return true;
}

bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

int floor_log2(std::uint32_t value) {
    if (value == 0) {
        return -1;
    }
    int result = 0;
    while (value > 1) {
        value >>= 1;
        ++result;
    }
    return result;
}

}  // namespace jfsverify
