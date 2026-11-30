#include "der.hpp"

#include <limits>

namespace nc {
namespace der {

namespace {

Error MakeDer(std::string message) {
    return Error{kErrDer, std::move(message)};
}

}  // namespace

Error Cursor::ReadTag(uint8_t& tag) {
    if (empty()) {
        return MakeDer("unexpected end of data while reading tag");
    }
    tag = *pos_;
    ++pos_;

    // Multi-byte tag numbers are not used by any type this library parses.
    if ((tag & 0x1FU) == 0x1FU) {
        return MakeDer("multi-byte (high-tag-number) DER tags are not supported");
    }
    return Error{};
}

Error Cursor::ReadLength(std::size_t& length) {
    if (empty()) {
        return MakeDer("unexpected end of data while reading length");
    }
    uint8_t first = *pos_;
    ++pos_;

    if (first == 0x80U) {
        return MakeDer("BER indefinite length encoding is not allowed in DER");
    }
    if (first < 0x80U) {
        length = first;
        return Error{};
    }

    uint8_t num_bytes = static_cast<uint8_t>(first & 0x7FU);
    if (num_bytes == 0U || num_bytes > 8U) {
        return MakeDer("invalid DER length octet count");
    }
    if (remaining() < num_bytes) {
        return MakeDer("truncated DER long-form length");
    }

    std::size_t value = 0;
    for (uint8_t i = 0; i < num_bytes; ++i) {
        if (value > (std::numeric_limits<std::size_t>::max() >> 8U)) {
            return MakeDer("DER length exceeds addressable size");
        }
        value = (value << 8U) | static_cast<std::size_t>(*pos_);
        ++pos_;
    }

    // DER requires the minimal length encoding.
    if (value < 0x80U) {
        return MakeDer("non-minimal DER long-form length encoding");
    }
    if (num_bytes > 1U) {
        std::size_t leading = 0;
        const uint8_t* len_start = pos_ - num_bytes;
        for (uint8_t i = 0; i < num_bytes; ++i) {
            if (len_start[i] != 0U) {
                break;
            }
            ++leading;
        }
        if (leading >= num_bytes ||
            (leading == (num_bytes - 1U) && len_start[leading] < 0x80U)) {
            return MakeDer("non-minimal DER long-form length encoding");
        }
    }
    length = value;
    return Error{};
}

Error Cursor::ReadTlv(int expected_tag, Cursor& content) {
    uint8_t tag = 0;
    Error err = ReadTag(tag);
    if (err) {
        return err;
    }
    if (expected_tag >= 0 && tag != static_cast<uint8_t>(expected_tag)) {
        return MakeDer("unexpected DER tag");
    }

    std::size_t length = 0;
    err = ReadLength(length);
    if (err) {
        return err;
    }
    if (remaining() < length) {
        return MakeDer("TLV content exceeds available data");
    }
    content = Cursor(pos_, length);
    pos_ += length;

    // Primitive encodings must not be constructed and vice versa.
    if (expected_tag >= 0) {
        bool want_constructed =
            (static_cast<uint8_t>(expected_tag) == kTagSequence ||
             static_cast<uint8_t>(expected_tag) == kTagSet);
        bool got_constructed = (tag & 0x20U) != 0U;
        if (want_constructed != got_constructed) {
            return MakeDer("primitive/constructed bit mismatch for DER tag");
        }
    }
    return Error{};
}

Error Cursor::ReadContextTlv(uint8_t tag_number, bool constructed,
                             Cursor& content) {
    uint8_t expected = static_cast<uint8_t>(
        0x80U | (constructed ? 0x20U : 0x00U) | (tag_number & 0x1FU));
    uint8_t tag = 0;
    Error err = ReadTag(tag);
    if (err) {
        return err;
    }
    if (tag != expected) {
        return MakeDer("unexpected context-specific GeneralName tag");
    }
    std::size_t length = 0;
    err = ReadLength(length);
    if (err) {
        return err;
    }
    if (remaining() < length) {
        return MakeDer("context TLV content exceeds available data");
    }
    content = Cursor(pos_, length);
    pos_ += length;
    return Error{};
}

Error Cursor::PeekTag(uint8_t& tag) {
    if (empty()) {
        return MakeDer("no tag available to peek");
    }
    tag = *pos_;
    return Error{};
}

Error Cursor::SkipTlv() {
    uint8_t tag = 0;
    Error err = ReadTag(tag);
    if (err) {
        return err;
    }
    std::size_t length = 0;
    err = ReadLength(length);
    if (err) {
        return err;
    }
    if (remaining() < length) {
        return MakeDer("skipped TLV exceeds available data");
    }
    pos_ += length;
    return Error{};
}

Error ReadUnsignedInteger(Cursor& c, int& value) {
    Cursor inner;
    Error err = c.ReadTlv(kTagInteger, inner);
    if (err) {
        return err;
    }
    if (inner.empty()) {
        return MakeDer("empty INTEGER content");
    }
    long long accum = 0;
    bool first = true;
    while (!inner.empty()) {
        uint8_t b = *inner.data();
        inner.advance(1);
        if (first && b == 0x00U && inner.remaining() > 0U &&
            (*inner.data() & 0x80U) == 0U) {
            return MakeDer("non-minimal INTEGER encoding (leading zero)");
        }
        first = false;
        if (accum > (std::numeric_limits<long long>::max() >> 8U)) {
            return MakeDer("INTEGER value too large");
        }
        accum = (accum << 8) | b;
        if (accum > std::numeric_limits<int>::max()) {
            return MakeDer("INTEGER value exceeds supported range");
        }
    }
    value = static_cast<int>(accum);
    return Error{};
}

Error ReadOid(Cursor& c, std::vector<uint8_t>& oid) {
    Cursor inner;
    Error err = c.ReadTlv(kTagOid, inner);
    if (err) {
        return err;
    }
    if (inner.empty()) {
        return MakeDer("empty OBJECT IDENTIFIER");
    }
    oid.assign(inner.data(), inner.tail());
    inner.advance(inner.remaining());
    return Error{};
}

Error ReadStringBytes(Cursor& c, int expected_tag,
                      std::vector<uint8_t>& out) {
    Cursor inner;
    Error err = c.ReadTlv(expected_tag, inner);
    if (err) {
        return err;
    }
    out.assign(inner.data(), inner.tail());
    inner.advance(inner.remaining());
    return Error{};
}

}  // namespace der
}  // namespace nc
