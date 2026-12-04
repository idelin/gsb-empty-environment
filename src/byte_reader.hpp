#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gsb::jser::detail {

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool ok() const { return !error_; }
    bool failed() const { return error_; }
    std::size_t position() const { return position_; }
    std::size_t remaining() const { return size_ - position_; }
    std::size_t error_offset() const { return error_offset_; }

    bool need(std::size_t count) {
        if (error_) return false;
        if (count > remaining()) {
            error_ = true;
            error_offset_ = position_;
            return false;
        }
        return true;
    }

    std::uint8_t u8() {
        if (!need(1)) return 0;
        return data_[position_++];
    }

    std::uint16_t u16_be() {
        if (!need(2)) return 0;
        std::uint16_t value = static_cast<std::uint16_t>(data_[position_]) << 8;
        value |= data_[position_ + 1];
        position_ += 2;
        return value;
    }

    std::uint32_t u32_be() {
        if (!need(4)) return 0;
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value = (value << 8) | data_[position_++];
        }
        return value;
    }

    std::uint64_t u64_be() {
        if (!need(8)) return 0;
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | data_[position_++];
        }
        return value;
    }

    std::int32_t i32_be() {
        return static_cast<std::int32_t>(u32_be());
    }

    void skip(std::uint64_t count) {
        if (count > static_cast<std::uint64_t>(remaining())) {
            error_ = true;
            error_offset_ = position_;
            return;
        }
        position_ += static_cast<std::size_t>(count);
    }

    std::string read_java_utf() {
        const std::uint16_t length = u16_be();
        if (failed()) return {};
        return read_modified_utf(length);
    }

    std::string read_modified_utf(std::size_t length) {
        if (!need(length)) return {};
        const std::size_t start = position_;
        std::string decoded = decode_modified_utf8(data_ + start, length);
        position_ += length;
        return decoded;
    }

    static std::string decode_modified_utf8(const std::uint8_t* bytes, std::size_t length) {
        std::string result;
        result.reserve(length);
        std::size_t i = 0;
        auto append_codepoint = [&](std::uint32_t codepoint) {
            if (codepoint <= 0x7F) {
                result.push_back(static_cast<char>(codepoint));
            } else if (codepoint <= 0x7FF) {
                result.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
                result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            } else if (codepoint <= 0xFFFF) {
                result.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
                result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
                result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            } else {
                result.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
                result.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
                result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
                result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            }
        };

        while (i < length) {
            const std::uint8_t first = bytes[i++];
            if (first < 0x80) {
                result.push_back(static_cast<char>(first));
            } else if ((first & 0xE0) == 0xC0 && i < length) {
                const std::uint8_t second = bytes[i++];
                if ((second & 0xC0) == 0x80) {
                    append_codepoint(((first & 0x1F) << 6) | (second & 0x3F));
                } else {
                    result.push_back('?');
                }
            } else if ((first & 0xF0) == 0xE0 && i + 1 < length) {
                const std::uint8_t second = bytes[i++];
                const std::uint8_t third = bytes[i++];
                if ((second & 0xC0) == 0x80 && (third & 0xC0) == 0x80) {
                    append_codepoint(((first & 0x0F) << 12) |
                                     ((second & 0x3F) << 6) | (third & 0x3F));
                } else {
                    result.push_back('?');
                }
            } else if ((first & 0xF8) == 0xF0 && i + 2 < length) {
                const std::uint8_t second = bytes[i++];
                const std::uint8_t third = bytes[i++];
                const std::uint8_t fourth = bytes[i++];
                if ((second & 0xC0) == 0x80 && (third & 0xC0) == 0x80 &&
                    (fourth & 0xC0) == 0x80) {
                    append_codepoint(((first & 0x07) << 18) |
                                     ((second & 0x3F) << 12) |
                                     ((third & 0x3F) << 6) | (fourth & 0x3F));
                } else {
                    result.push_back('?');
                }
            } else {
                result.push_back('?');
            }
        }
        return result;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
    bool error_ = false;
    std::size_t error_offset_ = 0;
};

} // namespace gsb::jser::detail
