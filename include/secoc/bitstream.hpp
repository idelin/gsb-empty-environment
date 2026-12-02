#pragma once

// Zero-dependency bit-level packing/unpacking primitives for SecOC CAN-FD frames.
//
// A linear bit stream is addressed by a bit index measured from the first bit of
// the field/frame. Two endianness conventions are supported:
//
//   BitOrder::BigEndian   (MSB-first / "big-endian bit order"):
//       stream bit 0 maps to byte 0 bit 7 (mask 0x80 >> (pos % 8));
//       an n-bit integer is emitted with its most significant bit first.
//       This is the textbook bit-concatenation packing and yields standard
//       big-endian byte order for byte-aligned fields.
//
//   BitOrder::LittleEndian (LSB-first / "little-endian bit order"):
//       stream bit 0 maps to byte 0 bit 0 (mask 0x01 << (pos % 8));
//       an n-bit integer is emitted with its least significant bit first
//       (Intel-style linear bit packing).
//
// All accessors are bounds-checked: a read that crosses the supplied buffer
// returns false instead of touching out-of-range memory.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace secoc {

enum class BitOrder : uint8_t {
    BigEndian = 0,
    LittleEndian = 1,
};

inline const char* bitOrderName(BitOrder order) {
    return order == BitOrder::BigEndian ? "BigEndian" : "LittleEndian";
}

// A raw bit sequence whose bits are stored in canonical transmission order,
// packed MSB-first into `bytes` (sequence bit k lives at bytes[k/8] bit
// 7 - (k % 8)). The last byte may contain unused trailing bits.
struct BitSequence {
    std::vector<uint8_t> bytes;
    uint16_t bitLen = 0;

    BitSequence() = default;
    BitSequence(std::vector<uint8_t> packed, uint16_t bits)
        : bytes(std::move(packed)), bitLen(bits) {}

    size_t byteSize() const { return static_cast<size_t>((bitLen + 7u) / 8u); }
    bool empty() const { return bitLen == 0; }

    uint8_t bitAt(size_t k) const {
        return static_cast<uint8_t>((bytes[k >> 3] >> (7 - (k & 7))) & 1u);
    }
};

// Map a linear stream position to its byte index and bit mask inside memory.
inline void streamLocation(BitOrder order, size_t pos, size_t& byteIndex, uint8_t& mask) {
    byteIndex = pos >> 3;
    if (order == BitOrder::BigEndian) {
        mask = static_cast<uint8_t>(0x80u >> (pos & 7u));
    } else {
        mask = static_cast<uint8_t>(0x01u << (pos & 7u));
    }
}

class BitReader {
public:
    BitReader(const uint8_t* data, size_t byteCount, BitOrder order)
        : data_(data), byteCount_(byteCount), order_(order) {}

    BitOrder order() const { return order_; }
    size_t byteCount() const { return byteCount_; }

    bool readBit(size_t pos, uint8_t& value) const {
        size_t byteIndex;
        uint8_t mask;
        streamLocation(order_, pos, byteIndex, mask);
        if (data_ == nullptr || byteIndex >= byteCount_) {
            return false;
        }
        value = (data_[byteIndex] & mask) ? 1u : 0u;
        return true;
    }

    // Read `len` bits (1..64) starting at stream offset `offset` as an integer.
    bool readU64(size_t offset, unsigned len, uint64_t& value) const {
        if (len == 0 || len > 64) {
            return false;
        }
        value = 0;
        if (order_ == BitOrder::BigEndian) {
            for (unsigned k = 0; k < len; ++k) {
                uint8_t bit = 0;
                if (!readBit(offset + k, bit)) {
                    return false;
                }
                value = (value << 1) | bit;
            }
        } else {
            for (unsigned k = 0; k < len; ++k) {
                uint8_t bit = 0;
                if (!readBit(offset + k, bit)) {
                    return false;
                }
                value |= static_cast<uint64_t>(bit) << k;
            }
        }
        return true;
    }

    // Read `len` stream bits into a canonical MSB-first packed BitSequence.
    bool readSequence(size_t offset, unsigned len, BitSequence& out) const {
        out.bitLen = static_cast<uint16_t>(len);
        out.bytes.assign((static_cast<size_t>(len) + 7u) / 8u, 0u);
        for (unsigned k = 0; k < len; ++k) {
            uint8_t bit = 0;
            if (!readBit(offset + k, bit)) {
                return false;
            }
            if (bit) {
                out.bytes[k >> 3] |= static_cast<uint8_t>(0x80u >> (k & 7u));
            }
        }
        return true;
    }

private:
    const uint8_t* data_;
    size_t byteCount_;
    BitOrder order_;
};

class BitWriter {
public:
    BitWriter(uint8_t* data, size_t byteCount, BitOrder order)
        : data_(data), byteCount_(byteCount), order_(order) {}

    bool writeBit(size_t pos, uint8_t value) {
        size_t byteIndex;
        uint8_t mask;
        streamLocation(order_, pos, byteIndex, mask);
        if (data_ == nullptr || byteIndex >= byteCount_) {
            return false;
        }
        if (value != 0) {
            data_[byteIndex] |= mask;
        } else {
            data_[byteIndex] &= static_cast<uint8_t>(~mask);
        }
        return true;
    }

    // Write `len` bits (1..64) of `value` at stream offset `offset`.
    bool writeU64(size_t offset, unsigned len, uint64_t value) {
        if (len == 0 || len > 64) {
            return false;
        }
        if (order_ == BitOrder::BigEndian) {
            for (unsigned k = 0; k < len; ++k) {
                uint8_t bit = static_cast<uint8_t>((value >> (len - 1u - k)) & 1u);
                if (!writeBit(offset + k, bit)) {
                    return false;
                }
            }
        } else {
            for (unsigned k = 0; k < len; ++k) {
                uint8_t bit = static_cast<uint8_t>((value >> k) & 1u);
                if (!writeBit(offset + k, bit)) {
                    return false;
                }
            }
        }
        return true;
    }

    // Write a canonical MSB-first packed sequence at stream offset.
    bool writeSequence(size_t offset, const BitSequence& sequence) {
        if (sequence.bitLen == 0) {
            return true;
        }
        if (sequence.bytes.size() < sequence.byteSize()) {
            return false;
        }
        for (unsigned k = 0; k < sequence.bitLen; ++k) {
            if (!writeBit(offset + k, sequence.bitAt(k))) {
                return false;
            }
        }
        return true;
    }

private:
    uint8_t* data_;
    size_t byteCount_;
    BitOrder order_;
};

// Constant-time byte comparison for tag verification.
inline bool constantTimeEqualBytes(const uint8_t* a, const uint8_t* b, size_t length) {
    uint8_t mismatch = 0;
    for (size_t i = 0; i < length; ++i) {
        mismatch |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return mismatch == 0;
}

// Constant-time comparison of two fixed-width integers.
inline bool constantTimeEqualU64(uint64_t a, uint64_t b) {
    uint64_t diff = a ^ b;
    volatile uint64_t accumulator = diff;
    return accumulator == 0;
}

} // namespace secoc
