#include "lzma2_detail.hpp"

namespace xz_audit::detail {

namespace {

std::uint16_t be16(const std::uint8_t *p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8)
                                      | p[1]);
}

} // namespace

bool lzma2_stream_length(const std::uint8_t *data, std::size_t avail,
                         std::size_t &consumed, ErrorCode &error) {
    std::size_t pos = 0;

    while (true) {
        if (pos >= avail) {
            error = ErrorCode::Truncated;
            return false;
        }

        const std::uint8_t control = data[pos++];

        if (control == 0x00) {
            // End of LZMA2 stream; the terminator is part of Compressed Data.
            consumed = pos;
            return true;
        }

        if (control == 0x01 || control == 0x02) {
            // Uncompressed chunk: 2-byte big-endian (length - 1), then raw data.
            if (avail - pos < 2) {
                error = ErrorCode::Truncated;
                return false;
            }
            const std::size_t length = static_cast<std::size_t>(be16(data + pos)) + 1;
            pos += 2;
            if (length > avail - pos) {
                error = ErrorCode::Truncated;
                return false;
            }
            pos += length;
            continue;
        }

        if (control < 0x80u) {
            // Controls 0x03..0x7F are reserved/invalid.
            error = ErrorCode::MalformedLzma2Stream;
            return false;
        }

        // Compressed chunk header:
        //   control: bit7=1, bit5=Dictionary-Reset (LZMA props byte follows),
        //            bits 4..0 = high 5 bits of (Uncompressed Size - 1)
        //   u16 BE: low 16 bits of (Uncompressed Size - 1)
        //   u16 BE: (Compressed Size - 1)
        //   u8:     LZMA properties, present when the reset flag is set
        //   bytes:  Compressed Size bytes of LZMA payload
        if (avail - pos < 4) {
            error = ErrorCode::Truncated;
            return false;
        }

        const std::uint64_t uncompressed_size =
            (static_cast<std::uint64_t>(control & 0x1Fu) << 16)
            | static_cast<std::uint64_t>(be16(data + pos));
        pos += 2;
        (void)uncompressed_size; // framing only; decompression is out of scope

        const std::size_t compressed_length =
            static_cast<std::size_t>(be16(data + pos)) + 1;
        pos += 2;

        if ((control & 0x20u) != 0) {
            // Dictionary reset carries one LZMA properties byte.
            if (pos >= avail) {
                error = ErrorCode::Truncated;
                return false;
            }
            ++pos;
        }

        if (compressed_length > avail - pos) {
            error = ErrorCode::Truncated;
            return false;
        }
        pos += compressed_length;
    }
}

} // namespace xz_audit::detail
