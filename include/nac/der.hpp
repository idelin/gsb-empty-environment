#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace nac::der {

class DerError : public std::runtime_error {
public:
    explicit DerError(const std::string& message) : std::runtime_error(message) {}
};

class ByteSpan {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    ByteSpan() = default;

    ByteSpan(const std::vector<std::uint8_t>& bytes)
        : data_(bytes.data()), size_(bytes.size()) {}

    ByteSpan(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    const std::uint8_t& operator[](std::size_t index) const {
        return data_[index];
    }

    ByteSpan subspan(std::size_t offset, std::size_t count = npos) const;
    std::vector<std::uint8_t> to_vector() const;
    bool equals(const ByteSpan& other) const;

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

enum class TagClass : std::uint8_t {
    Universal = 0,
    Application = 1,
    ContextSpecific = 2,
    Private = 3,
};

struct Tag {
    std::uint8_t first_byte = 0;
    std::uint32_t number = 0;
    TagClass tag_class = TagClass::Universal;
    bool constructed = false;

    bool is_universal(std::uint32_t expected_number) const {
        return tag_class == TagClass::Universal && number == expected_number;
    }

    bool is_context(std::uint32_t expected_number) const {
        return tag_class == TagClass::ContextSpecific && number == expected_number;
    }
};

struct Tlv {
    Tag tag;
    ByteSpan value;
    ByteSpan encoded;
    std::size_t header_size = 0;
    std::size_t total_size = 0;
};

class Reader {
public:
    explicit Reader(ByteSpan input) : input_(input) {}

    bool eof() const noexcept { return position_ >= input_.size(); }
    std::size_t position() const noexcept { return position_; }
    std::size_t remaining() const noexcept { return input_.size() - position_; }
    ByteSpan remaining_bytes() const { return input_.subspan(position_); }

    Tlv next();
    void expect_end() const;

private:
    ByteSpan input_;
    std::size_t position_ = 0;
};

Tag parse_tag(ByteSpan input, std::size_t& position);
std::size_t parse_length(ByteSpan input, std::size_t& position);

std::vector<std::uint64_t> decode_oid_arcs(ByteSpan content);
std::string oid_to_dotted(const std::vector<std::uint64_t>& arcs);
std::string encode_oid(const std::string& dotted_oid);
bool oid_equals(ByteSpan content, const char* dotted_oid);

} // namespace nac::der
