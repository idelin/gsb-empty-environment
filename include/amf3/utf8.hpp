#pragma once

#include <cstddef>
#include <cstdint>
#include <bit>
#include <span>

namespace amf3 {

/// Sign-extend a 29-bit two's-complement U29 payload to int32.
/// Legal signed range: [-2^28, 2^28 - 1] = [-268435456, 268435455].
[[nodiscard]] inline std::int32_t sign_extend_i29(std::uint32_t u29) noexcept {
  const std::uint32_t widened = (u29 & 0x1FFFFFFFu) |
                                ((u29 & 0x10000000u) ? 0xE0000000u : 0u);
  return std::bit_cast<std::int32_t>(widened);
}

/// Strict UTF-8 validation. On failure returns false and sets *first_bad to the
/// byte offset of the first invalid/continuation/truncated byte (relative to s).
inline bool validate_utf8(std::span<const std::uint8_t> s,
                          std::size_t* first_bad = nullptr) noexcept {
  std::size_t i = 0;
  const std::size_t n = s.size();
  while (i < n) {
    const std::uint8_t lead = s[i];
    if (lead < 0x80u) {
      ++i;
      continue;
    }

    std::size_t sequence_len = 0;
    std::uint32_t codepoint = 0;
    if ((lead & 0xE0u) == 0xC0u) {
      if (lead < 0xC2u) {  // C0/C1 would encode ASCII as overlong
        if (first_bad) *first_bad = i;
        return false;
      }
      sequence_len = 2;
      codepoint = lead & 0x1Fu;
    } else if ((lead & 0xF0u) == 0xE0u) {
      sequence_len = 3;
      codepoint = lead & 0x0Fu;
    } else if ((lead & 0xF8u) == 0xF0u) {
      sequence_len = 4;
      codepoint = lead & 0x07u;
    } else {
      if (first_bad) *first_bad = i;  // stray continuation / 0xF8..0xFF
      return false;
    }

    if (i + sequence_len > n) {
      if (first_bad) *first_bad = i;  // truncated multi-byte sequence
      return false;
    }

    for (std::size_t j = 1; j < sequence_len; ++j) {
      const std::uint8_t cont = s[i + j];
      if ((cont & 0xC0u) != 0x80u) {
        if (first_bad) *first_bad = i + j;
        return false;
      }
      codepoint = (codepoint << 6) | static_cast<std::uint32_t>(cont & 0x3Fu);
    }

    if ((sequence_len == 3 && codepoint < 0x800u) ||
        (sequence_len == 4 && codepoint < 0x10000u) ||
        codepoint > 0x10FFFFu ||
        (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {  // surrogates
      if (first_bad) *first_bad = i;
      return false;
    }
    i += sequence_len;
  }
  return true;
}

/// Incremental strict UTF-8 validator for payloads that span arbitrary chunks.
class Utf8StreamValidator {
public:
  /// Feed one chunk. On failure sets bad_offset (relative to this chunk) and
  /// returns false; the validator state is left undefined after a failure.
  bool feed(std::span<const std::uint8_t> chunk, std::size_t* bad_offset = nullptr) {
    for (std::size_t i = 0; i < chunk.size(); ++i) {
      const std::uint8_t byte = chunk[i];
      if (remaining_ == 0) {
        if (byte < 0x80u) continue;
        if ((byte & 0xE0u) == 0xC0u) {
          if (byte < 0xC2u) return fail(i, bad_offset);
          remaining_ = 1; expected_ = 2; codepoint_ = byte & 0x1Fu;
        } else if ((byte & 0xF0u) == 0xE0u) {
          remaining_ = 2; expected_ = 3; codepoint_ = byte & 0x0Fu;
        } else if ((byte & 0xF8u) == 0xF0u) {
          remaining_ = 3; expected_ = 4; codepoint_ = byte & 0x07u;
        } else {
          return fail(i, bad_offset);
        }
      } else {
        if ((byte & 0xC0u) != 0x80u) return fail(i, bad_offset);
        codepoint_ = (codepoint_ << 6) | static_cast<std::uint32_t>(byte & 0x3Fu);
        --remaining_;
        if (remaining_ == 0) {
          if ((expected_ == 3 && codepoint_ < 0x800u) ||
              (expected_ == 4 && codepoint_ < 0x10000u) ||
              codepoint_ > 0x10FFFFu ||
              (codepoint_ >= 0xD800u && codepoint_ <= 0xDFFFu)) {
            return fail(i - static_cast<std::size_t>(expected_ - 1), bad_offset);
          }
        }
      }
    }
    return true;
  }

  /// Call at end of payload; false if a sequence was truncated mid-character.
  bool finish(std::size_t* bad_offset = nullptr) const {
    if (remaining_ != 0) {
      if (bad_offset) *bad_offset = 0;
      return false;
    }
    return true;
  }

  void reset() noexcept { remaining_ = 0; expected_ = 0; codepoint_ = 0; }

private:
  bool fail(std::size_t offset, std::size_t* bad_offset) {
    if (bad_offset) *bad_offset = offset;
    return false;
  }
  std::uint8_t remaining_ = 0;
  std::uint8_t expected_ = 0;
  std::uint32_t codepoint_ = 0;
};

}  // namespace amf3
