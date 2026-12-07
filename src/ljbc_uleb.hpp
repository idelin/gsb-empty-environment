// Bounds- and shift-safe ULEB128 / ULEB128_33 decoding.
//
// The stock LuaJIT readers (lj_buf_ruleb128 / bcread_uleb128_33) accumulate
// with shifts that can reach >= 32 bits on overlong encodings, which is
// undefined behaviour in C++. This decoder never shifts a width-qualified
// value past the safe range and rejects truncated, overlong, overflowing and
// non-canonical encodings instead of wrapping.

#pragma once

#include <cstdint>

namespace ljbcscan::detail {

enum class UlebStatus : uint8_t {
  Ok = 0,
  Truncated,     // end of buffer before the terminating byte
  TooLong,       // more than maxBytes bytes with continuation set
  Overflow,      // decoded value exceeds maxValue
  NonCanonical   // redundant / overlong minimal-form violation
};

struct UlebResult {
  UlebStatus status = UlebStatus::Truncated;
  uint64_t value = 0;
  size_t bytes = 0; // number of stream bytes consumed
};

// Decode one ULEB128 sequence at [p, end).
// maxBytes: maximum accepted encoded length (5 for a 32-bit quantity,
//           5 for the 33-bit knum low word).
// maxValue: maximum accepted decoded payload.
// strictCanonical: reject encodings whose final 7-bit group is zero in a
//           multi-byte sequence (e.g. 0x80 0x00 for zero).
inline UlebResult decode_uleb(const uint8_t* p, const uint8_t* end,
                              int max_bytes, uint64_t max_value,
                              bool strict_canonical) {
  UlebResult result;
  uint64_t value = 0;
  int shift = 0;
  int index = 0;
  const uint8_t* cur = p;
  uint8_t last_payload = 0;

  while (cur < end) {
    uint8_t byte = *cur++;
    ++result.bytes;
    uint8_t payload = static_cast<uint8_t>(byte & 0x7Fu);
    last_payload = payload;

    if (index >= max_bytes) {
      // The caller asked for a bounded width; a continuation past the limit
      // is the classic shift-overflow/long-encoding attack.
      result.status = UlebStatus::TooLong;
      return result;
    }

    // shift is at most 7*index <= 28 for index <= 4, so uint64 accumulation
    // cannot overflow here. The width check below catches value overflow.
    value |= static_cast<uint64_t>(payload) << shift;
    shift += 7;
    ++index;

    if ((byte & 0x80u) == 0) {
      if (value > max_value) {
        result.status = UlebStatus::Overflow;
        result.value = value;
        return result;
      }
      if (strict_canonical && index > 1 && last_payload == 0) {
        result.status = UlebStatus::NonCanonical;
        result.value = value;
        return result;
      }
      result.status = UlebStatus::Ok;
      result.value = value;
      return result;
    }
  }

  result.status = UlebStatus::Truncated;
  return result;
}

// Standard ULEB128 used for every 32-bit count/tag/length.
inline UlebResult decode_uleb32(const uint8_t* p, const uint8_t* end,
                                bool strict_canonical) {
  return decode_uleb(p, end, 5, 0xFFFFFFFFull, strict_canonical);
}

// ULEB128_33 for a numeric constant low word.
//
// The wire quantity is a 33-bit value x = tag | (lo32 << 1): bit 0 is the
// "is double" tag peeked by bcread_knum (ls->p[0] & 1) and bits 1..32 are the
// low 32 bits of the 64-bit number. The stock bcread_uleb128_33 reconstructs
// lo with the quirky shift schedule; decoding the same byte sequence as a
// plain ULEB and taking (uint32_t)(x >> 1) is exactly equivalent and safe.
struct Uleb33Result {
  UlebStatus status = UlebStatus::Truncated;
  uint32_t lo = 0;
  bool is_number = false; // tag bit: true => a high ULEB32 word follows
  size_t bytes = 0;
};

inline Uleb33Result decode_uleb33(const uint8_t* p, const uint8_t* end,
                                  bool strict_canonical) {
  Uleb33Result out;
  UlebResult raw =
      decode_uleb(p, end, 5, 0x1FFFFFFFFull, strict_canonical);
  out.status = raw.status;
  out.bytes = raw.bytes;
  if (raw.status == UlebStatus::Ok) {
    out.is_number = (raw.value & 1ull) != 0;
    out.lo = static_cast<uint32_t>(raw.value >> 1);
  }
  return out;
}

} // namespace ljbcscan::detail
