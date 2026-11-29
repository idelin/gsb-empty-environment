#pragma once

#include "cmaf_audit/cmaf_audit.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace cmaf_audit::detail {

struct AuditException : std::runtime_error {
    AuditException(AuditErrorCode err_code, std::string msg, uint64_t off, bool off_present)
        : std::runtime_error(msg),
          code(err_code),
          offset(off),
          has_offset(off_present) {}

    AuditErrorCode code;
    uint64_t offset;
    bool has_offset;
};

[[noreturn]] void fail(AuditErrorCode code, const std::string& message);
[[noreturn]] void failAt(AuditErrorCode code, const std::string& message, uint64_t offset);

class ByteReader {
public:
    ByteReader(const uint8_t* begin, const uint8_t* end, uint64_t base_offset)
        : begin_(begin), cur_(begin), end_(end), base_(base_offset) {}

    uint64_t position() const noexcept {
        return base_ + static_cast<uint64_t>(cur_ - begin_);
    }

    bool empty() const noexcept { return cur_ == end_; }
    std::size_t remaining() const noexcept { return static_cast<std::size_t>(end_ - cur_); }

    uint8_t u8() {
        require(1);
        return *cur_++;
    }

    uint16_t u16() {
        require(2);
        uint16_t v = static_cast<uint16_t>(
            static_cast<uint16_t>(cur_[0]) << 8 | static_cast<uint16_t>(cur_[1]));
        cur_ += 2;
        return v;
    }

    uint32_t u24() {
        require(3);
        uint32_t v = static_cast<uint32_t>(cur_[0]) << 16 |
                     static_cast<uint32_t>(cur_[1]) << 8 |
                     static_cast<uint32_t>(cur_[2]);
        cur_ += 3;
        return v;
    }

    uint32_t u32() {
        require(4);
        uint32_t v = static_cast<uint32_t>(cur_[0]) << 24 |
                     static_cast<uint32_t>(cur_[1]) << 16 |
                     static_cast<uint32_t>(cur_[2]) << 8 |
                     static_cast<uint32_t>(cur_[3]);
        cur_ += 4;
        return v;
    }

    uint64_t u64() {
        require(8);
        uint64_t hi = u32();
        uint64_t lo = u32();
        return (hi << 32) | lo;
    }

    const uint8_t* bytes(std::size_t n) {
        require(n);
        const uint8_t* p = cur_;
        cur_ += n;
        return p;
    }

    void skip(std::size_t n) {
        require(n);
        cur_ += n;
    }

    void require(std::size_t n) const {
        if (remaining() < n) {
            failAt(AuditErrorCode::kBoxTruncated,
                   "unexpected end of data while reading box content",
                   base_ + static_cast<uint64_t>(cur_ - begin_));
        }
    }

private:
    const uint8_t* begin_;
    const uint8_t* cur_;
    const uint8_t* end_;
    uint64_t base_;
};

struct Box {
    uint32_t type = 0;
    uint8_t version = 0;
    uint32_t flags = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t content_begin = 0;
    uint64_t content_end = 0;
    std::vector<Box> children;

    uint64_t payload_begin() const noexcept { return content_begin; }
    const Box* find(uint32_t box_type) const noexcept {
        for (const Box& child : children) {
            if (child.type == box_type) {
                return &child;
            }
        }
        return nullptr;
    }
    std::vector<const Box*> findAll(uint32_t box_type) const {
        std::vector<const Box*> matches;
        for (const Box& child : children) {
            if (child.type == box_type) {
                matches.push_back(&child);
            }
        }
        return matches;
    }
};

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<unsigned char>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(c)) << 8) |
           static_cast<uint32_t>(static_cast<unsigned char>(d));
}

std::vector<Box> parseTopLevel(const uint8_t* data, std::size_t size, uint64_t base_offset);

uint64_t checkedAdd64(uint64_t a, uint64_t b, AuditErrorCode code, const std::string& what);

uint64_t signedAdd(uint64_t base, int32_t offset, AuditErrorCode code, const std::string& what);

}  // namespace cmaf_audit::detail
