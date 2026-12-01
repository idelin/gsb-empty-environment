#ifndef TLS13_GUARD_SRC_CODEC_HPP
#define TLS13_GUARD_SRC_CODEC_HPP

#include "tls13_guard/tls13_guard.hpp"

namespace tls13_guard::detail {

class Cursor {
public:
    explicit Cursor(ByteSpan span) : data_(span.data), size_(span.size) {}

    bool read_u8(Byte& value) {
        if (position_ >= size_) {
            return false;
        }
        value = data_[position_++];
        return true;
    }

    bool read_u16(std::uint16_t& value) {
        if (remaining() < 2) {
            return false;
        }
        value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data_[position_]) << 8) |
            static_cast<std::uint16_t>(data_[position_ + 1]));
        position_ += 2;
        return true;
    }

    bool read_u24(std::uint32_t& value) {
        if (remaining() < 3) {
            return false;
        }
        value = (static_cast<std::uint32_t>(data_[position_]) << 16) |
                (static_cast<std::uint32_t>(data_[position_ + 1]) << 8) |
                static_cast<std::uint32_t>(data_[position_ + 2]);
        position_ += 3;
        return true;
    }

    bool read_u32(std::uint32_t& value) {
        if (remaining() < 4) {
            return false;
        }
        value = (static_cast<std::uint32_t>(data_[position_]) << 24) |
                (static_cast<std::uint32_t>(data_[position_ + 1]) << 16) |
                (static_cast<std::uint32_t>(data_[position_ + 2]) << 8) |
                static_cast<std::uint32_t>(data_[position_ + 3]);
        position_ += 4;
        return true;
    }

    bool read_bytes(std::size_t length, ByteSpan& value) {
        if (length > remaining()) {
            return false;
        }
        value = ByteSpan(data_ + position_, length);
        position_ += length;
        return true;
    }

    bool read_vector(std::size_t length, Bytes& value) {
        ByteSpan span;
        if (!read_bytes(length, span)) {
            return false;
        }
        value.assign(span.data, span.data + span.size);
        return true;
    }

    bool skip(std::size_t length) {
        if (length > remaining()) {
            return false;
        }
        position_ += length;
        return true;
    }

    std::size_t remaining() const { return size_ - position_; }
    bool exhausted() const { return position_ == size_; }

private:
    const Byte* data_;
    std::size_t size_;
    std::size_t position_ = 0;
};

class Writer {
public:
    explicit Writer(Bytes& output) : output_(output) {}

    void write_u8(Byte value) { output_.push_back(value); }

    void write_u16(std::uint16_t value) {
        output_.push_back(static_cast<Byte>((value >> 8) & 0x00FFU));
        output_.push_back(static_cast<Byte>(value & 0x00FFU));
    }

    void write_u24(std::uint32_t value) {
        output_.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
        output_.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
        output_.push_back(static_cast<Byte>(value & 0xFFU));
    }

    void write_u32(std::uint32_t value) {
        output_.push_back(static_cast<Byte>((value >> 24) & 0xFFU));
        output_.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
        output_.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
        output_.push_back(static_cast<Byte>(value & 0xFFU));
    }

    void write_bytes(ByteSpan bytes) {
        output_.insert(output_.end(), bytes.data, bytes.data + bytes.size);
    }

    void write_bytes(const Bytes& bytes) {
        output_.insert(output_.end(), bytes.begin(), bytes.end());
    }

private:
    Bytes& output_;
};

}  // namespace tls13_guard::detail

#endif
