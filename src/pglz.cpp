#include "toast/pglz.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace toast {
namespace pglz {

namespace {

constexpr std::uint32_t kHashBuckets = 1u << 16;
constexpr std::size_t kHashMask = kHashBuckets - 1u;
constexpr std::uint8_t kMatchBit = 0x01u;

std::uint32_t hash3(const std::uint8_t* p) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(p[0]) |
                      (static_cast<std::uint32_t>(p[1]) << 8) |
                      (static_cast<std::uint32_t>(p[2]) << 16);
    h ^= h >> 16;
    h *= 0x7feb352dU;
    h ^= h >> 15;
    h *= 0x846ca68bU;
    h ^= h >> 16;
    return h & kHashMask;
}

void appendU8(Bytes& out, std::uint8_t value) { out.push_back(value); }

}  // namespace

Bytes compress(const std::uint8_t* src, std::size_t n) {
    Bytes out;
    out.reserve(n + (n / 8u) + 32u);

    // Direct-mapped hash table: latest position carrying a given 3-byte hash.
    std::vector<std::size_t> head(kHashBuckets, static_cast<std::size_t>(-1));

    std::size_t i = 0;
    while (i < n) {
        const std::size_t controlPos = out.size();
        appendU8(out, 0);  // control byte placeholder
        std::uint8_t control = 0;
        int bitIndex = 0;

        while (bitIndex < 8 && i < n) {
            std::size_t matchLength = 0;
            std::size_t matchOffset = 0;

            if (i + kMinMatchLength <= n) {
                const std::uint32_t bucket = hash3(src + i);
                const std::size_t candidate = head[bucket];
                head[bucket] = i;

                if (candidate != static_cast<std::size_t>(-1)) {
                    const std::size_t distance = i - candidate;
                    if (distance >= 1u && distance <= kWindowSize) {
                        const std::size_t limit =
                            std::min(n - i, kMaxMatchLength);
                        std::size_t length = 0;
                        while (length < limit &&
                               src[i + length] == src[candidate + length]) {
                            ++length;
                        }
                        if (length >= kMinMatchLength) {
                            matchLength = length;
                            matchOffset = distance;
                        }
                    }
                }
            }

            if (matchLength >= kMinMatchLength) {
                control |= static_cast<std::uint8_t>(kMatchBit << bitIndex);

                // Encode distance-1 in 12 bits so the full window [1,4096]
                // is representable (distance 4096 -> encoded 4095 = 0x0FFF).
                const std::uint32_t encodedOffset =
                    static_cast<std::uint32_t>(matchOffset) - 1u;
                const std::uint32_t length = static_cast<std::uint32_t>(matchLength);

                std::uint8_t lengthCode;
                if (length <= 17u) {
                    lengthCode = static_cast<std::uint8_t>(length - kMinMatchLength);
                } else {
                    lengthCode = 15u;
                }

                const std::uint8_t b0 = static_cast<std::uint8_t>(
                    (((encodedOffset >> 8) & 0x0Fu) << 4) |
                    (lengthCode & 0x0Fu));
                const std::uint8_t b1 =
                    static_cast<std::uint8_t>(encodedOffset & 0xFFu);
                appendU8(out, b0);
                appendU8(out, b1);

                if (lengthCode == 15u) {
                    // length == 18 + extension (extension in [0,255]).
                    const std::uint32_t extension = length - 18u;
                    appendU8(out, static_cast<std::uint8_t>(extension & 0xFFu));
                }

                // Index every position covered by the match so later matches
                // can reference the repeated region.
                for (std::size_t k = 1; k < matchLength && i + k + kMinMatchLength <= n;
                     ++k) {
                    head[hash3(src + i + k)] = i + k;
                }

                i += matchLength;
            } else {
                appendU8(out, src[i]);
                ++i;
            }

            ++bitIndex;
        }

        out[controlPos] = control;
    }

    return out;
}

Bytes compress(const Bytes& data) {
    if (data.empty()) {
        return Bytes{};
    }
    return compress(data.data(), data.size());
}

Bytes decompress(const std::uint8_t* src, std::size_t n, std::size_t expectedSize) {
    Bytes dst(expectedSize);
    std::size_t sp = 0;
    std::size_t dp = 0;

    while (sp < n && dp < expectedSize) {
        const std::uint8_t control = src[sp++];

        for (int bitIndex = 0; bitIndex < 8; ++bitIndex) {
            if (dp >= expectedSize) {
                return dst;
            }
            if (sp >= n) {
                throw ToastError(ErrorCode::CorruptData,
                                 "pglz: truncated stream (control item missing)");
            }

            const bool isMatch =
                (control & static_cast<std::uint8_t>(kMatchBit << bitIndex)) != 0;

            if (!isMatch) {
                if (dp >= expectedSize || sp >= n) {
                    throw ToastError(ErrorCode::CorruptData,
                                     "pglz: literal out of bounds");
                }
                dst[dp++] = src[sp++];
                continue;
            }

            if (sp + 2u > n) {
                throw ToastError(ErrorCode::CorruptData,
                                 "pglz: truncated match token");
            }
            const std::uint8_t b0 = src[sp++];
            const std::uint8_t b1 = src[sp++];

            const std::uint32_t encodedOffset =
                (static_cast<std::uint32_t>((b0 >> 4) & 0x0Fu) << 8) |
                static_cast<std::uint32_t>(b1);
            const std::uint32_t offset = encodedOffset + 1u;
            std::uint32_t length =
                static_cast<std::uint32_t>(kMinMatchLength) +
                static_cast<std::uint32_t>(b0 & 0x0Fu);

            if ((b0 & 0x0Fu) == 0x0Fu) {
                if (sp >= n) {
                    throw ToastError(ErrorCode::CorruptData,
                                     "pglz: truncated long-match extension");
                }
                length += static_cast<std::uint32_t>(src[sp++]);
            }

            if (offset == 0u || offset > dp) {
                throw ToastError(ErrorCode::CorruptData,
                                 "pglz: match offset points before output");
            }
            if (dp + static_cast<std::size_t>(length) > expectedSize) {
                throw ToastError(ErrorCode::CorruptData,
                                 "pglz: match exceeds expected output size");
            }

            // Byte-by-byte copy also handles overlapping (RLE) matches.
            for (std::uint32_t k = 0; k < length; ++k) {
                dst[dp] = dst[dp - static_cast<std::size_t>(offset)];
                ++dp;
            }
        }
    }

    if (dp != expectedSize) {
        throw ToastError(ErrorCode::CorruptData,
                         "pglz: decompressed size does not match raw size");
    }
    return dst;
}

Bytes decompress(const Bytes& stream, std::size_t expectedSize) {
    if (stream.empty()) {
        if (expectedSize != 0u) {
            throw ToastError(ErrorCode::CorruptData,
                             "pglz: empty stream with non-zero expected size");
        }
        return Bytes{};
    }
    return decompress(stream.data(), stream.size(), expectedSize);
}

bool meetsMinGain(std::size_t rawSize, std::size_t compressedSize,
                  double minGain) {
    if (rawSize == 0u || compressedSize >= rawSize) {
        return false;
    }
    const double saved =
        static_cast<double>(rawSize - compressedSize) /
        static_cast<double>(rawSize);
    return saved >= minGain;
}

}  // namespace pglz
}  // namespace toast
