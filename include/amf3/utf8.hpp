#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace amf3 {

// Strict UTF-8 validation for AMF3 UTF-8-vr payloads.  Rejects truncated
// sequences, overlong encodings, UTF-16 surrogate code points and code points
// above U+10FFFF.  NUL (U+0000) is valid UTF-8 at this layer; key-name NUL
// smuggling is handled separately by the parser policy.
inline bool isValidUtf8(std::string_view text) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());
    std::size_t index = 0;
    const std::size_t size = text.size();

    while (index < size) {
        const std::uint8_t first = bytes[index];
        std::uint32_t codePoint = 0;
        std::size_t extra = 0;
        std::uint32_t minimum = 0;

        if (first < 0x80u) {
            ++index;
            continue;
        } else if ((first & 0xE0u) == 0xC0u) {
            extra = 1;
            codePoint = first & 0x1Fu;
            minimum = 0x80;
        } else if ((first & 0xF0u) == 0xE0u) {
            extra = 2;
            codePoint = first & 0x0Fu;
            minimum = 0x800;
        } else if ((first & 0xF8u) == 0xF0u) {
            extra = 3;
            codePoint = first & 0x07u;
            minimum = 0x10000;
        } else {
            return false;  // Stray continuation byte or invalid leading byte.
        }

        if (index + extra >= size) {
            return false;  // Truncated multibyte sequence.
        }

        for (std::size_t k = 1; k <= extra; ++k) {
            const std::uint8_t continuation = bytes[index + k];
            if ((continuation & 0xC0u) != 0x80u) {
                return false;
            }
            codePoint = (codePoint << 6) | (continuation & 0x3Fu);
        }

        if (codePoint < minimum) {
            return false;  // Overlong encoding.
        }
        if (codePoint >= 0xD800u && codePoint <= 0xDFFFu) {
            return false;  // UTF-16 surrogate halves must not appear in UTF-8.
        }
        if (codePoint > 0x10FFFFu) {
            return false;
        }

        index += extra + 1;
    }
    return true;
}

}  // namespace amf3
