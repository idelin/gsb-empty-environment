#pragma once

#include "jpake/error.hpp"
#include "jpake/sha256.hpp"

#include <cstdint>
#include <limits>
#include <type_traits>

namespace jpake {

class ByteWriter {
public:
    void write_u32_be(std::uint32_t value) {
        output_.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffU));
        output_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffU));
        output_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
        output_.push_back(static_cast<std::uint8_t>(value & 0xffU));
    }

    void write_bytes(const std::uint8_t* data, std::size_t size) {
        if (size != 0 && data == nullptr) {
            throw JpakeError(ErrorCode::InvalidArgument, "null byte sequence");
        }
        output_.insert(output_.end(), data, data + size);
    }

    void write_bytes(const Bytes& data) {
        write_bytes(data.data(), data.size());
    }

    template <std::size_t Size>
    void write_bytes(const FixedBytes<Size>& data) {
        write_bytes(data.data(), data.size());
    }

    void write_length_prefixed(const std::uint8_t* data, std::size_t size) {
        if (size > std::numeric_limits<std::uint32_t>::max()) {
            throw JpakeError(ErrorCode::InvalidArgument, "length-prefixed value too large");
        }
        write_u32_be(static_cast<std::uint32_t>(size));
        write_bytes(data, size);
    }

    void write_length_prefixed(const Bytes& data) {
        write_length_prefixed(data.data(), data.size());
    }

    template <std::size_t Size>
    void write_length_prefixed(const FixedBytes<Size>& data) {
        write_length_prefixed(data.data(), data.size());
    }

    const Bytes& data() const noexcept { return output_; }
    Bytes release() noexcept { return std::move(output_); }
    std::size_t size() const noexcept { return output_.size(); }

private:
    Bytes output_;
};

class ByteReader {
public:
    explicit ByteReader(const Bytes& input) : input_(input) {}

    std::uint32_t read_u32_be() {
        ensure_remaining(4U);
        const std::uint32_t value =
            (static_cast<std::uint32_t>(input_[position_]) << 24) |
            (static_cast<std::uint32_t>(input_[position_ + 1U]) << 16) |
            (static_cast<std::uint32_t>(input_[position_ + 2U]) << 8) |
            static_cast<std::uint32_t>(input_[position_ + 3U]);
        position_ += 4U;
        return value;
    }

    Bytes read_bytes(std::size_t size) {
        ensure_remaining(size);
        Bytes result(input_.begin() + static_cast<std::ptrdiff_t>(position_),
                     input_.begin() + static_cast<std::ptrdiff_t>(position_ + size));
        position_ += size;
        return result;
    }

    Bytes read_length_prefixed() {
        const std::uint32_t length = read_u32_be();
        return read_bytes(static_cast<std::size_t>(length));
    }

    bool eof() const noexcept { return position_ == input_.size(); }
    std::size_t remaining() const noexcept { return input_.size() - position_; }

private:
    void ensure_remaining(std::size_t size) const {
        if (size > remaining()) {
            throw JpakeError(ErrorCode::InvalidEncoding, "truncated canonical message");
        }
    }

    const Bytes& input_;
    std::size_t position_ = 0;
};

}  // namespace jpake
