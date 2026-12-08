// SPDX-License-Identifier: MIT
//
// gsb::byte_view - zero-copy byte views, lexicographic key comparison and
// the self-delimiting varlen record frame codec used by the reference
// stream implementations, benchmarks and CLI.
//
// Pure C++20 standard library only.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gsb {

// Non-owning view over a contiguous byte range.
struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* ptr, std::size_t len) noexcept
        : data(ptr), size(len) {}
    ByteView(const char* ptr, std::size_t len) noexcept
        : data(reinterpret_cast<const std::uint8_t*>(ptr)), size(len) {}

    [[nodiscard]] bool empty() const noexcept { return size == 0; }
    [[nodiscard]] const std::uint8_t* begin() const noexcept { return data; }
    [[nodiscard]] const std::uint8_t* end() const noexcept { return data + size; }
};

// A sort key extracted from a record.
//
// `prefix` is the big-endian packing of the first at-most-8 key bytes with
// trailing zero padding. It is a cached comparison digest: keys whose first
// <= 8 bytes differ are ordered by a single integer compare without touching
// the source buffer. Full varlen correctness is preserved by falling back to
// `std::memcmp` for keys longer than 8 bytes.
struct KeyRef {
    const std::uint8_t* data = nullptr;
    std::uint32_t size = 0;
    std::uint64_t prefix = 0;

    [[nodiscard]] ByteView view() const noexcept { return ByteView{data, size}; }
};

[[nodiscard]] inline std::uint64_t pack_key_prefix(const std::uint8_t* p,
                                                  std::uint32_t n) noexcept {
    // Common case: at least 8 bytes -> one unaligned load and a byte swap so
    // the first key byte is the most significant byte of the integer digest.
    if (n >= 8) {
        std::uint64_t word = 0;
        std::memcpy(&word, p, sizeof(word));
#if defined(__GNUC__) || defined(__clang__)
        return __builtin_bswap64(word);
#elif defined(_MSC_VER)
        return _byteswap_uint64(word);
#else
        word = ((word & 0x00000000000000FFULL) << 56) |
               ((word & 0x000000000000FF00ULL) << 40) |
               ((word & 0x0000000000FF0000ULL) << 24) |
               ((word & 0x00000000FF000000ULL) << 8) |
               ((word & 0x000000FF00000000ULL) >> 8) |
               ((word & 0x0000FF0000000000ULL) >> 24) |
               ((word & 0x00FF000000000000ULL) >> 40) |
               ((word & 0xFF00000000000000ULL) >> 56);
        return word;
#endif
    }
    std::uint64_t packed = 0;
    const std::uint32_t m = n < 8 ? n : 8;
    for (std::uint32_t i = 0; i < m; i++) {
        packed = (packed << 8) | static_cast<std::uint64_t>(p[i]);
    }
    packed <<= (8u - m) * 8u;
    return packed;
}

[[nodiscard]] inline KeyRef make_key_ref(const std::uint8_t* p,
                                         std::uint32_t n) noexcept {
    KeyRef key;
    key.data = p;
    key.size = n;
    key.prefix = pack_key_prefix(p, n);
    return key;
}

[[nodiscard]] inline KeyRef make_key_ref(ByteView v) noexcept {
    return make_key_ref(v.data, static_cast<std::uint32_t>(v.size));
}

// Unsigned lexicographic byte order. Returns negative / zero / positive.
// Shorter keys sort first when they are a prefix of a longer key.
[[nodiscard]] inline int compare_key_ref(const KeyRef& a,
                                         const KeyRef& b) noexcept {
    if (a.prefix != b.prefix) {
        return a.prefix < b.prefix ? -1 : 1;
    }
    const std::uint32_t na = a.size;
    const std::uint32_t nb = b.size;
    const std::uint32_t common = na < nb ? na : nb;
    if (common <= 8) {
        return na < nb ? -1 : (na > nb ? 1 : 0);
    }
    const std::size_t tail = static_cast<std::size_t>(common - 8);
    const int c = std::memcmp(a.data + 8, b.data + 8, tail);
    if (c != 0) return c < 0 ? -1 : 1;
    return na < nb ? -1 : (na > nb ? 1 : 0);
}

// 3-way key comparator with the default unsigned byte lexicographic order.
struct LexicographicKeyCompare {
    [[nodiscard]] int operator()(const KeyRef& a, const KeyRef& b) const noexcept {
        return compare_key_ref(a, b);
    }
};

// A single ordered record presented to the merge core. Both views borrow
// storage owned by the source stream and remain valid until that stream's
// next `pull()` call.
struct RecordView {
    KeyRef key;
    ByteView value;
};

[[nodiscard]] inline bool equal_key(const KeyRef& a, const KeyRef& b) noexcept {
    return compare_key_ref(a, b) == 0;
}

// ---------------------------------------------------------------------------
// Varlen record frame codec.
//
// Frame layout (all integers little-endian):
//   [u32 payload_len]                 // bytes following this field
//   [u32 key_len]                     // length of the key
//   [key_len bytes key]
//   [payload_len - 4 - key_len bytes value]
//
// A frame is self-delimiting: total frame size is 4 + payload_len.
// ---------------------------------------------------------------------------

[[nodiscard]] inline std::uint32_t load_u32le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void store_u32le(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16);
    p[3] = static_cast<std::uint8_t>(v >> 24);
}

[[nodiscard]] inline std::uint64_t load_u64le(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return v;
}

inline void store_u64le(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

// Append one encoded frame for (key, value) to `out`.
inline void encode_frame(std::vector<std::uint8_t>& out, ByteView key,
                         ByteView value) {
    const std::uint32_t key_len = static_cast<std::uint32_t>(key.size);
    const std::uint32_t val_len = static_cast<std::uint32_t>(value.size);
    const std::uint32_t payload_len = 4u + key_len + val_len;
    const std::size_t old = out.size();
    out.resize(old + 4u + payload_len);
    std::uint8_t* p = out.data() + old;
    store_u32le(p, payload_len);
    store_u32le(p + 4, key_len);
    if (key_len != 0) std::memcpy(p + 8, key.data, key_len);
    if (val_len != 0) std::memcpy(p + 8 + key_len, value.data, val_len);
}

inline void encode_frame(std::vector<std::uint8_t>& out, const KeyRef& key,
                         ByteView value) {
    encode_frame(out, key.view(), value);
}

// Result of attempting to parse one frame from [base, base + avail).
enum class FrameParseStatus { Ok, NeedMore, Malformed };

[[nodiscard]] inline FrameParseStatus parse_frame(const std::uint8_t* base,
                                                 std::size_t avail,
                                                 RecordView& out,
                                                 std::size_t& consumed) noexcept {
    if (avail < 8) return FrameParseStatus::NeedMore;
    const std::uint32_t payload_len = load_u32le(base);
    const std::uint32_t key_len = load_u32le(base + 4);
    const std::uint64_t frame_size = 4ULL + static_cast<std::uint64_t>(payload_len);
    if (payload_len < 4u + key_len) return FrameParseStatus::Malformed;
    if (frame_size > avail) return FrameParseStatus::NeedMore;
    const std::uint32_t val_len = payload_len - 4u - key_len;
    const std::uint8_t* key_ptr = base + 8;
    out.key = make_key_ref(key_ptr, key_len);
    out.value = ByteView{key_ptr + key_len, val_len};
    consumed = static_cast<std::size_t>(frame_size);
    return FrameParseStatus::Ok;
}

// Copy the bytes of a KeyRef / ByteView into a plain vector.
[[nodiscard]] inline std::vector<std::uint8_t> to_vector(ByteView v) {
    return std::vector<std::uint8_t>(v.data, v.data + v.size);
}

}  // namespace gsb
