#ifndef CV2X_OER_HPP
#define CV2X_OER_HPP

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cv2x/common.hpp"

namespace cv2x {

// Exception thrown by OerReader.  Public parse entry points catch it and turn
// it into a Diagnostic; direct use of OerReader may catch it locally.
class OerError : public std::runtime_error {
public:
    OerError(ErrorCode code, std::size_t offset, const std::string& what)
        : std::runtime_error(what), code_(code), offset_(offset) {}

    ErrorCode code() const noexcept { return code_; }
    std::size_t offset() const noexcept { return offset_; }

private:
    ErrorCode code_;
    std::size_t offset_;
};

struct Preamble {
    bool extensible = false;
    std::uint8_t mask = 0;
    bool extensionPresent = false;

    // Optional field `index` is zero-based in declaration order.
    bool has(std::size_t index) const noexcept {
        if (index >= 8) {
            return false;
        }
        const std::uint8_t bit = static_cast<std::uint8_t>(
            extensible ? (0x40u >> index) : (0x80u >> index));
        return (mask & bit) != 0;
    }

    // For extension preambles, bit 7 means another extension block follows.
    bool moreExtensions() const noexcept { return (mask & 0x80u) != 0; }

    // Extension additions are numbered from zero and occupy 0x40, 0x20, ...
    bool hasExtension(std::size_t index) const noexcept {
        if (index >= 7) {
            return false;
        }
        return (mask & (0x40u >> index)) != 0;
    }
};

struct Choice {
    std::uint8_t index = 0;
    bool extension = false;
};

// Strict OER reader for ISO/IEC 8825-7.  The reader rejects:
//   * 0x80 length prefixes with no length octets,
//   * length prefixes with leading zero octets,
//   * non-shortest long-form lengths (< 128),
//   * lengths that exceed the available input (truncation),
//   * non-minimal variable-length unsigned integers,
//   * booleans other than 0x00 / 0xFF,
//   * trailing octets in bounded sub-readers when finish() is used.
class OerReader {
public:
    OerReader(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}
    explicit OerReader(const Bytes& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    std::size_t position() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return size_ - pos_; }
    bool atEnd() const noexcept { return pos_ == size_; }
    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }

    void finish() const {
        if (!atEnd()) {
            throw OerError(ErrorCode::TrailingData, pos_,
                           "unexpected trailing octets in bounded OER region");
        }
    }

    std::uint8_t readU8() { return readByte(); }
    std::uint8_t readEnum8() { return readByte(); }

    std::uint16_t readU16() {
        need(2);
        std::uint16_t v = static_cast<std::uint16_t>(data_[pos_]) << 8;
        v |= data_[pos_ + 1];
        pos_ += 2;
        return v;
    }

    std::uint32_t readU32() {
        need(4);
        std::uint32_t v = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            v = (v << 8) | data_[pos_ + i];
        }
        pos_ += 4;
        return v;
    }

    std::uint64_t readU64() {
        need(8);
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            v = (v << 8) | data_[pos_ + i];
        }
        pos_ += 8;
        return v;
    }

    std::int16_t readS16() {
        return static_cast<std::int16_t>(readU16());
    }

    std::int32_t readS32() {
        return static_cast<std::int32_t>(readU32());
    }

    // Variable-length unsigned integer, OER clause 10.3.  The first octet is
    // a length in octets.  0 denotes the value zero.  Non-shortest forms such
    // as 0x01 0x00 or a leading zero in a multi-octet value are rejected.
    std::uint64_t readVarUint64() {
        const std::size_t start = pos_;
        const std::uint8_t len = readByte();
        if (len == 0) {
            return 0;
        }
        if (len > 8) {
            throw OerError(ErrorCode::IntegerOutOfRange, start,
                           "variable-length unsigned integer exceeds 64 bits");
        }
        need(len);
        if (data_[pos_] == 0) {
            throw OerError(ErrorCode::NonMinimalInteger, start,
                           "variable-length unsigned integer has leading zero");
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < len; ++i) {
            value = (value << 8) | data_[pos_ + i];
        }
        pos_ += len;
        return value;
    }

    std::uint32_t readVarUint32() {
        const std::size_t start = pos_;
        const std::uint64_t value = readVarUint64();
        if (value > 0xFFFFFFFFULL) {
            throw OerError(ErrorCode::IntegerOutOfRange, start,
                           "variable-length unsigned integer exceeds 32 bits");
        }
        return static_cast<std::uint32_t>(value);
    }

    // Strict OER length determinant.  A short form is any value 0..127.
    // Long form is 0x80 | n followed by n big-endian octets, n in 1..8.
    std::uint64_t readLength() {
        const std::size_t start = pos_;
        const std::uint8_t first = readByte();
        if (first < 0x80) {
            return first;
        }
        const std::uint8_t n = static_cast<std::uint8_t>(first & 0x7F);
        if (n == 0) {
            throw OerError(ErrorCode::NonMinimalLength, start,
                           "OER 0x80 length prefix is not permitted");
        }
        if (n > 8) {
            throw OerError(ErrorCode::LengthOutOfRange, start,
                           "OER length prefix exceeds 64 bits");
        }
        need(n);
        if (data_[pos_] == 0) {
            throw OerError(ErrorCode::NonMinimalLength, start,
                           "OER long-form length has a leading zero octet");
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < n; ++i) {
            value = (value << 8) | data_[pos_ + i];
        }
        pos_ += n;
        if (value < 128) {
            throw OerError(ErrorCode::NonMinimalLength, start,
                           "OER long-form length used for a value below 128");
        }
        return value;
    }

    std::size_t readSizeT() {
        const std::uint64_t value = readLength();
        if (value > static_cast<std::uint64_t>(SIZE_MAX)) {
            throw OerError(ErrorCode::LengthOutOfRange, pos_,
                           "OER length does not fit size_t");
        }
        return static_cast<std::size_t>(value);
    }

    Bytes readOctets(std::size_t count) {
        need(count);
        Bytes out(data_ + pos_, data_ + pos_ + count);
        pos_ += count;
        return out;
    }

    // OCTET STRING with an OER length determinant.
    Bytes readOctetsVar() {
        const std::size_t start = pos_;
        const std::size_t count = readSizeT();
        try {
            return readOctets(count);
        } catch (const OerError&) {
            throw OerError(ErrorCode::Truncated, start,
                           "length-prefixed octet string exceeds input");
        }
    }

    bool readBoolean() {
        const std::size_t start = pos_;
        const std::uint8_t b = readByte();
        if (b == 0x00) {
            return false;
        }
        if (b == 0xFF) {
            return true;
        }
        throw OerError(ErrorCode::InvalidBoolean, start,
                       "OER boolean must be 0x00 or 0xFF");
    }

    // CHOICE index encoding.  For an extensible CHOICE, bit 7 indicates a
    // root alternative; extension alternatives are encoded with bit 7 clear
    // and a zero-based extension ordinal in the low seven bits.
    Choice readChoice(bool extensible) {
        const std::size_t start = pos_;
        const std::uint8_t b = readByte();
        Choice c;
        if (!extensible) {
            c.index = b;
            c.extension = false;
        } else if ((b & 0x80u) != 0) {
            c.index = static_cast<std::uint8_t>(b & 0x7Fu);
            c.extension = false;
        } else {
            c.index = b;
            c.extension = true;
        }
        (void)start;
        return c;
    }

    Preamble readPreamble(bool extensible, std::size_t optionCount) {
        if (optionCount > (extensible ? 7u : 8u)) {
            throw OerError(ErrorCode::InvalidValue, pos_,
                           "too many root optionals for one OER preamble octet");
        }
        Preamble p;
        p.extensible = extensible;
        p.mask = readByte();
        p.extensionPresent = extensible && ((p.mask & 0x80u) != 0);
        return p;
    }

    Preamble readExtensionPreamble(std::size_t optionCount) {
        if (optionCount > 7) {
            throw OerError(ErrorCode::InvalidValue, pos_,
                           "too many extension additions for one preamble octet");
        }
        Preamble p;
        p.extensible = true;
        p.mask = readByte();
        p.extensionPresent = (p.mask & 0x80u) != 0;
        return p;
    }

    OerReader subReader(std::size_t count) {
        need(count);
        OerReader sub(data_ + pos_, count);
        pos_ += count;
        return sub;
    }

    // An OER open type is a length determinant followed by exactly that many
    // octets.  The resulting reader is bounded; callers should finish() it.
    OerReader readOpenType() {
        const std::size_t count = readSizeT();
        return subReader(count);
    }

    Bytes sliceFrom(std::size_t start) const {
        if (start > pos_) {
            throw OerError(ErrorCode::InvalidValue, start,
                           "invalid OER slice start");
        }
        return Bytes(data_ + start, data_ + pos_);
    }

private:
    void need(std::size_t n) const {
        if (n > size_ - pos_) {
            throw OerError(ErrorCode::Truncated, pos_,
                           "requested octets exceed OER input");
        }
    }

    std::uint8_t readByte() {
        need(1);
        return data_[pos_++];
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

// Small canonical OER writer used by tests, certificate tooling and implicit
// certificate reconstruction glue.  It writes only canonical encodings.
class OerWriter {
public:
    void u8(std::uint8_t v) { buffer_.push_back(v); }

    void u16(std::uint16_t v) {
        buffer_.push_back(static_cast<std::uint8_t>(v >> 8));
        buffer_.push_back(static_cast<std::uint8_t>(v));
    }

    void u32(std::uint32_t v) {
        for (std::int32_t shift = 24; shift >= 0; shift -= 8) {
            buffer_.push_back(static_cast<std::uint8_t>(v >> shift));
        }
    }

    void u64(std::uint64_t v) {
        for (std::int32_t shift = 56; shift >= 0; shift -= 8) {
            buffer_.push_back(static_cast<std::uint8_t>(v >> shift));
        }
    }

    void s16(std::int16_t v) { u16(static_cast<std::uint16_t>(v)); }
    void s32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }

    void length(std::size_t v) {
        if (v < 0x80) {
            u8(static_cast<std::uint8_t>(v));
            return;
        }
        std::uint64_t value = static_cast<std::uint64_t>(v);
        std::uint8_t octets[8];
        std::size_t n = 0;
        while (value != 0) {
            octets[7 - n] = static_cast<std::uint8_t>(value);
            value >>= 8;
            ++n;
        }
        u8(static_cast<std::uint8_t>(0x80u | n));
        for (std::size_t i = 8 - n; i < 8; ++i) {
            u8(octets[i]);
        }
    }

    void varUint(std::uint64_t v) {
        if (v == 0) {
            u8(0);
            return;
        }
        std::uint8_t octets[8];
        std::size_t n = 0;
        while (v != 0) {
            octets[7 - n] = static_cast<std::uint8_t>(v);
            v >>= 8;
            ++n;
        }
        u8(static_cast<std::uint8_t>(n));
        for (std::size_t i = 8 - n; i < 8; ++i) {
            u8(octets[i]);
        }
    }

    void octetsVar(const Bytes& v) {
        length(v.size());
        bytes(v);
    }

    void bytes(const Bytes& v) {
        buffer_.insert(buffer_.end(), v.begin(), v.end());
    }

    void preamble(bool extensible, bool extensionPresent,
                  const std::vector<bool>& optionals) {
        std::uint8_t mask = 0;
        if (extensible && extensionPresent) {
            mask |= 0x80;
        }
        const std::size_t maxBits = extensible ? 7 : 8;
        for (std::size_t i = 0; i < optionals.size() && i < maxBits; ++i) {
            if (optionals[i]) {
                mask |= static_cast<std::uint8_t>(
                    extensible ? (0x40u >> i) : (0x80u >> i));
            }
        }
        u8(mask);
    }

    void extensionPreamble(const std::vector<bool>& additions,
                           bool more = false) {
        std::uint8_t mask = more ? 0x80 : 0x00;
        for (std::size_t i = 0; i < additions.size() && i < 7; ++i) {
            if (additions[i]) {
                mask |= static_cast<std::uint8_t>(0x40u >> i);
            }
        }
        u8(mask);
    }

    void openType(const Bytes& v) {
        length(v.size());
        bytes(v);
    }

    const Bytes& data() const noexcept { return buffer_; }
    Bytes take() { return std::move(buffer_); }
    std::size_t size() const noexcept { return buffer_.size(); }

private:
    Bytes buffer_;
};

} // namespace cv2x

#endif // CV2X_OER_HPP
