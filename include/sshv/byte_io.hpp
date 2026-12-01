#ifndef SSHV_BYTE_IO_HPP
#define SSHV_BYTE_IO_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sshv {

// Non-owning view over a contiguous byte buffer. std::span is C++20 only.
struct ByteView {
    const std::uint8_t* ptr = nullptr;
    std::size_t len = 0;

    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t length) : ptr(data), len(length) {}
    ByteView(const std::vector<std::uint8_t>& bytes) : ptr(bytes.data()), len(bytes.size()) {}
    ByteView(std::string_view text)
        : ptr(reinterpret_cast<const std::uint8_t*>(text.data())), len(text.size()) {}

    const std::uint8_t& operator[](std::size_t index) const { return ptr[index]; }
    std::size_t size() const { return len; }
    bool empty() const { return len == 0; }

    ByteView sub(std::size_t offset) const {
        if (offset >= len) {
            return ByteView{};
        }
        return ByteView(ptr + offset, len - offset);
    }

    ByteView sub(std::size_t offset, std::size_t length) const {
        return ByteView(ptr + offset, length);
    }
};

inline std::uint32_t readBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void writeBe32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

// Sequential big-endian reader with bounds checking.
class ByteReader {
public:
    explicit ByteReader(ByteView buffer) : buffer_(buffer) {}

    std::size_t position() const { return position_; }
    std::size_t remaining() const { return buffer_.len - position_; }
    bool eof() const { return position_ == buffer_.len; }

    bool readU8(std::uint8_t& out) {
        if (remaining() < 1) {
            return false;
        }
        out = buffer_[position_];
        ++position_;
        return true;
    }

    bool readU32(std::uint32_t& out) {
        if (remaining() < 4) {
            return false;
        }
        out = readBe32(buffer_.ptr + position_);
        position_ += 4;
        return true;
    }

    bool readBytes(std::size_t length, ByteView& out) {
        if (length > remaining()) {
            return false;
        }
        out = buffer_.sub(position_, length);
        position_ += length;
        return true;
    }

    bool readBytesVector(std::size_t length, std::vector<std::uint8_t>& out) {
        ByteView view;
        if (!readBytes(length, view)) {
            return false;
        }
        out.assign(view.ptr, view.ptr + view.len);
        return true;
    }

private:
    ByteView buffer_;
    std::size_t position_ = 0;
};

// Sequential big-endian writer.
class ByteWriter {
public:
    ByteWriter& writeU8(std::uint8_t value) {
        buffer_.push_back(value);
        return *this;
    }

    ByteWriter& writeU32(std::uint32_t value) {
        std::uint8_t scratch[4] = {0, 0, 0, 0};
        writeBe32(scratch, value);
        buffer_.insert(buffer_.end(), scratch, scratch + 4);
        return *this;
    }

    ByteWriter& writeBytes(const std::uint8_t* data, std::size_t length) {
        buffer_.insert(buffer_.end(), data, data + length);
        return *this;
    }

    ByteWriter& writeBytes(ByteView view) {
        return writeBytes(view.ptr, view.len);
    }

    ByteWriter& writeText(std::string_view text) {
        return writeBytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    }

    const std::vector<std::uint8_t>& buffer() const { return buffer_; }
    std::vector<std::uint8_t> takeBuffer() { return std::move(buffer_); }
    std::size_t size() const { return buffer_.size(); }

private:
    std::vector<std::uint8_t> buffer_;
};

inline std::vector<std::uint8_t> bytesFromString(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(text.data());
    return std::vector<std::uint8_t>(begin, begin + text.size());
}

}  // namespace sshv

#endif  // SSHV_BYTE_IO_HPP
