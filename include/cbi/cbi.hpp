// SPDX-License-Identifier: MIT
//
// cbi.hpp - Compact Bijective Index (C++20, no third-party dependencies).
//
// A static, minimal-perfect-hash style bijection over a fixed set of
// arbitrary binary keys (empty keys and keys containing NUL bytes are
// supported).  Every legal key is mapped to exactly one slot in
// [0, n).  An optional packed fingerprint per slot rejects unknown
// foreign keys.
//
// The on-disk / resident representation is a single flat, endian-neutral
// blob.  The query path (IndexView::lookup / map) is fully inline, performs
// no heap allocation, no locks and no system calls.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace cbi {

// A non-owning view of one binary key.  `data` may be null when `size == 0`
// (the empty key is a legal key).  The caller keeps the referenced bytes
// alive only for the duration of the build / query call.
struct KeyView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

// Build-time configuration.  The default seed is a fixed constant so that
// builds are reproducible; pass an explicit seed for other independent
// instances.
struct BuildConfig {
    std::uint64_t seed = 0xCB1A5EED12345678ULL;

    // Width of the optional per-slot fingerprint in bits.
    // Allowed values: 0 (disabled), 4, 8, 12, 16, 24, 32.
    std::uint32_t fingerprint_bits = 0;

    // Layer bitmap sizing factor gamma = gamma_num / gamma_den.
    // gamma == 1 is the space-optimal point of the layered unique-bin
    // construction (~2.72 bitmap bits/key before the compact rank directory);
    // with 512-bit rank blocks the whole structure is ~2.89 bits/key at 20M
    // keys.  Larger gamma (e.g. 6/5) trades a little space for fewer layer
    // probes on the query path.
    std::uint32_t gamma_num = 1;
    std::uint32_t gamma_den = 1;
};

enum class BuildStatus : int {
    Ok = 0,
    EmptyInput,       // n == 0 (the empty *collection* is rejected)
    DuplicateKey,     // two input keys are byte-identical
    InvalidConfig,    // unsupported fingerprint width / gamma
    BadArgument,      // malformed key source / offset table
    ConstructionFailed,
    CorruptBlob       // serialized blob failed validation
};

const char* status_name(BuildStatus status) noexcept;

struct BuildReport {
    std::uint64_t keys = 0;
    std::uint64_t layers = 0;
    std::uint64_t serialized_bytes = 0;
    std::uint64_t fingerprint_bytes = 0;

    // Size of the mapping structure (header + layer tables + bitmaps +
    // rank directories), in bits per key.  This is the metric covered by
    // the <= 3 bits/key target.
    double mapping_bits_per_key = 0.0;

    // Whole blob including the optional fingerprint section, bits per key.
    double total_bits_per_key = 0.0;
};

namespace detail {

constexpr std::uint32_t kMagic0 = 'C';
constexpr std::uint32_t kMagic1 = 'B';
constexpr std::uint32_t kMagic2 = 'I';
constexpr std::uint32_t kMagic3 = 'J';
constexpr std::uint32_t kMagic4 = 'I';
constexpr std::uint32_t kMagic5 = 'D';
constexpr std::uint32_t kMagic6 = 'X';
constexpr std::uint32_t kMagic7 = '1';

constexpr std::size_t kHeaderBytes = 64;
constexpr std::size_t kRecordBytes = 56;  // 7 x u64

// Layer record field offsets (all little-endian u64).
constexpr std::size_t kRecSeed = 0;
constexpr std::size_t kRecM = 8;
constexpr std::size_t kRecIdOffset = 16;
constexpr std::size_t kRecBitsOffset = 24;
constexpr std::size_t kRecRankOffset = 32;
constexpr std::size_t kRecBitsWords = 40;
constexpr std::size_t kRecRankEntries = 48;

constexpr unsigned kRankBlockWords = 8;   // 512 bitmap bits per prefix

inline std::uint64_t load64le(const std::uint8_t* p) noexcept {
    std::uint64_t value;
    std::memcpy(&value, p, sizeof(value));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap64(value);
#else
    return value;
#endif
}

inline std::uint32_t load32le(const std::uint8_t* p) noexcept {
    std::uint32_t value;
    std::memcpy(&value, p, sizeof(value));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(value);
#else
    return value;
#endif
}

inline void store64le(std::uint8_t* p, std::uint64_t value) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    std::memcpy(p, &value, sizeof(value));
}

inline void store32le(std::uint8_t* p, std::uint32_t value) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap32(value);
#endif
    std::memcpy(p, &value, sizeof(value));
}

// SplitMix64 finalizer: fast, deterministic, excellent avalanche.
inline std::uint64_t mix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

inline std::uint64_t rotl64(std::uint64_t x, unsigned r) noexcept {
    return (x << r) | (x >> (64 - r));
}

// One-multiply avalanche used on the hot routing path.  Good enough to make
// bins uniform after the per-layer seed is mixed in; construction remains
// correct for any routing function.
inline std::uint64_t cheap_avalanche(std::uint64_t x) noexcept {
    x ^= x >> 33;
    x *= 0xFF51AFD7ED558CCDULL;
    x ^= x >> 33;
    return x;
}

// Lemire's fast range reduction: maps a uniform 64-bit value into
// [0, mod) with negligible bias and a single 64x64->128 multiply.
inline std::uint64_t range_map(std::uint64_t x, std::uint64_t mod) noexcept {
    return static_cast<std::uint64_t>(
        (static_cast<__uint128_t>(x) * static_cast<__uint128_t>(mod)) >> 64);
}

struct Digest {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
};

// One cheap diffusion step per 8-byte word: XOR into the accumulator,
// multiply by an odd constant, rotate and fold high bits down.  The final
// per-lane SplitMix avalanche in hash128() makes the digest well distributed
// for routing and fingerprint derivation.
inline std::uint64_t hash_step(std::uint64_t accumulator,
                               std::uint64_t word) noexcept {
    accumulator ^= word;
    accumulator *= 0x9E3779B97F4A7C15ULL;
    accumulator = rotl64(accumulator, 29);
    accumulator ^= accumulator >> 32;
    return accumulator;
}

// Deterministic 128-bit bytes hash.  Two independent lanes consume the input
// words; every byte influences the digest.  Endian-neutral and never
// dereferences `p` when `n == 0`.
inline Digest hash128(const std::uint8_t* p, std::size_t n,
                      std::uint64_t seed) noexcept {
    std::uint64_t a = seed ^ 0xCB1A5EED12345678ULL;
    std::uint64_t b = seed ^ 0x7E57A11E9D3C4B21ULL;
    std::size_t i = 0;

    while (n - i >= 16) {
        const std::uint64_t x = load64le(p + i);
        const std::uint64_t y = load64le(p + i + 8);
        a = hash_step(a, x);
        b = hash_step(b, y);
        i += 16;
    }
    if (n - i >= 8) {
        const std::uint64_t x = load64le(p + i);
        a = hash_step(a, x);
        b = hash_step(b, rotl64(x, 13) ^ seed);
        i += 8;
    }

    std::uint64_t tail = 0;
    unsigned shift = 0;
    while (i < n) {
        tail |= static_cast<std::uint64_t>(p[i]) << shift;
        shift += 8;
        ++i;
    }
    // The per-layer routing avalanche (route_value) and the fingerprint
    // finalizer provide the strong diffusion downstream; here we only fold
    // the tail/length/seed into the two lanes, keeping the query hash lean.
    a ^= tail ^ static_cast<std::uint64_t>(n) ^ seed;
    b ^= tail + static_cast<std::uint64_t>(n) * 0x9E3779B97F4A7C15ULL ^ seed;
    return {a, b};
}

// Per-layer routing value; both digest lanes and the layer seed participate.
// The extra avalanche over the combined value is important for structured key
// sets (short integers / byte-alphabet keys): it decorrelates the per-layer
// positions so the recursion always shrinks.  Evaluated once per probed layer.
inline std::uint64_t route_value(const Digest& d,
                                 std::uint64_t layer_seed) noexcept {
    return cheap_avalanche(d.lo ^ rotl64(d.hi, 23) ^ layer_seed);
}

inline std::uint64_t fingerprint_value(const Digest& d,
                                      std::uint32_t bits) noexcept {
    constexpr std::uint64_t kFpDomain = 0xF17E9A55D160DULL;
    const std::uint64_t v = mix64(d.hi ^ kFpDomain);
    if (bits >= 64) return v;
    return v & ((1ULL << bits) - 1ULL);
}

inline bool fingerprint_width_supported(std::uint32_t bits) noexcept {
    return bits == 0 || bits == 4 || bits == 8 || bits == 12 ||
           bits == 16 || bits == 24 || bits == 32;
}

// Number of set bits at bitmap positions strictly below `pos`.
// `bits` points at the layer bitmap words (little-endian u64 stream),
// `rank` at the per-16-word prefix array of u32 cumulative counts.
inline std::uint32_t rank_before_bytes(const std::uint8_t* bits,
                                      const std::uint8_t* rank,
                                      std::uint64_t pos) noexcept {
    const std::uint64_t word_index = pos >> 6;
    const std::uint64_t block_words = kRankBlockWords;
    const std::uint64_t block = word_index / block_words;
    std::uint32_t count = load32le(rank + block * sizeof(std::uint32_t));
    const std::uint64_t block_word = block * block_words;
    for (std::uint64_t w = block_word; w < word_index; ++w) {
        count += static_cast<std::uint32_t>(
            __builtin_popcountll(load64le(bits + w * 8)));
    }
    const unsigned bit = static_cast<unsigned>(pos & 63U);
    if (bit != 0) {
        const std::uint64_t masked =
            load64le(bits + word_index * 8) & ((1ULL << bit) - 1ULL);
        count += static_cast<std::uint32_t>(__builtin_popcountll(masked));
    }
    return count;
}

// Read a packed `width`-bit field at bit offset `id * width`.
// The caller guarantees at least 8 readable bytes from `base + byte_offset`
// (the serialized format appends 8 padding bytes to the fingerprint section).
inline std::uint64_t read_packed_bits(const std::uint8_t* base,
                                      std::uint64_t id,
                                      std::uint32_t width) noexcept {
    const std::uint64_t bit_offset = id * static_cast<std::uint64_t>(width);
    const std::uint64_t byte_offset = bit_offset >> 3;
    const unsigned shift = static_cast<unsigned>(bit_offset & 7U);
    std::uint64_t value = load64le(base + byte_offset) >> shift;
    if (width < 64) value &= (1ULL << width) - 1ULL;
    return value;
}

inline void write_packed_bits(std::uint8_t* base, std::uint64_t id,
                              std::uint32_t width,
                              std::uint64_t value) noexcept {
    const std::uint64_t bit_offset = id * static_cast<std::uint64_t>(width);
    const std::uint64_t byte_offset = bit_offset >> 3;
    const unsigned shift = static_cast<unsigned>(bit_offset & 7U);
    std::uint64_t word = load64le(base + byte_offset);
    const std::uint64_t field_mask = (width == 64)
        ? ~0ULL
        : ((1ULL << width) - 1ULL) << shift;
    word &= ~field_mask;
    word |= (value & ((width == 64) ? ~0ULL : ((1ULL << width) - 1ULL)))
            << shift;
    store64le(base + byte_offset, word);
}

}  // namespace detail

// Non-owning view of a validated serialized index blob.  All lookup methods
// are const, thread-safe and allocation-free.  Construct with
// IndexView::from_blob(); an invalid view makes lookup() return false.
class IndexView {
public:
    IndexView() noexcept = default;

    // Validates the blob (magic, version, section bounds and internal
    // consistency) and returns a view rooted at `blob`.  The blob must
    // outlive the view.  Never throws.
    static IndexView from_blob(const std::uint8_t* blob,
                               std::size_t bytes) noexcept;

    bool valid() const noexcept { return valid_; }

    // Number of legal keys / size of the contiguous slot space [0, size()).
    std::uint64_t size() const noexcept { return n_; }

    std::uint32_t fingerprint_bits() const noexcept { return fp_bits_; }

    std::size_t blob_size() const noexcept { return bytes_; }

    // Minimal-perfect mapping of ANY key to a slot in [0, n).  For a legal
    // key the returned id is its canonical, unique slot.  Unknown keys also
    // receive some slot (MPH semantics); use lookup() with a fingerprint
    // enabled index for membership verification.
    // Returns UINT32_MAX if the view is invalid or no layer matched.
    std::uint32_t map(KeyView key) const noexcept {
        std::uint32_t id = 0;
        if (resolve(key, &id, false)) return id;
        return UINT32_MAX;
    }

    // Verified point lookup.
    //  * If the index was built with fingerprint_bits == 0, this is the pure
    //    bijective mapping and returns true with the canonical id for every
    //    legal key.
    //  * If fingerprints are enabled, returns true and fills `id` only when
    //    the key's compact fingerprint matches the stored one.  Unknown
    //    foreign keys are rejected (probabilistic, width-dependent).
    // Returns false for invalid views or rejected / unmatched keys.
    bool lookup(KeyView key, std::uint32_t* id_out) const noexcept {
        return resolve(key, id_out, fp_bits_ != 0);
    }

    bool contains(KeyView key) const noexcept {
        std::uint32_t id = 0;
        return lookup(key, &id);
    }

private:
    bool resolve(KeyView key, std::uint32_t* id_out,
                 bool verify_fingerprint) const noexcept {
        if (!valid_ || (key.data == nullptr && key.size != 0)) return false;

        const detail::Digest digest =
            detail::hash128(key.data, key.size, seed_);
        const std::uint8_t* table = base_ + detail::kHeaderBytes;

        for (std::uint32_t layer = 0; layer < layers_; ++layer) {
            const std::uint8_t* rec =
                table + static_cast<std::size_t>(layer) * detail::kRecordBytes;
            const std::uint64_t layer_seed =
                detail::load64le(rec + detail::kRecSeed);
            const std::uint64_t bins =
                detail::load64le(rec + detail::kRecM);
            const std::uint64_t id_offset =
                detail::load64le(rec + detail::kRecIdOffset);
            const std::uint64_t bits_offset =
                detail::load64le(rec + detail::kRecBitsOffset);
            const std::uint64_t rank_offset =
                detail::load64le(rec + detail::kRecRankOffset);

            const std::uint64_t position =
                detail::range_map(detail::route_value(digest, layer_seed), bins);
            const std::uint64_t word_index = position >> 6;
            const unsigned bit = static_cast<unsigned>(position & 63U);
            const std::uint64_t word =
                detail::load64le(base_ + bits_offset + word_index * 8);

            // Issue the next layer's random bitmap load early so its L2
            // latency overlaps the current rank/branch work.  Prefetch is
            // non-faulting and the address is within the validated blob.
            if (layer + 1 < layers_) {
                const std::uint8_t* next_rec =
                    table + static_cast<std::size_t>(layer + 1) *
                                detail::kRecordBytes;
                const std::uint64_t next_seed =
                    detail::load64le(next_rec + detail::kRecSeed);
                const std::uint64_t next_bins =
                    detail::load64le(next_rec + detail::kRecM);
                const std::uint64_t next_bits_offset =
                    detail::load64le(next_rec + detail::kRecBitsOffset);
                const std::uint64_t next_position = detail::range_map(
                    detail::route_value(digest, next_seed), next_bins);
                __builtin_prefetch(
                    base_ + next_bits_offset + (next_position >> 6) * 8, 0, 3);
            }

            if (((word >> bit) & 1ULL) == 0) continue;

            const std::uint32_t rank = detail::rank_before_bytes(
                base_ + bits_offset, base_ + rank_offset, position);
            const std::uint32_t id =
                static_cast<std::uint32_t>(id_offset + rank);

            if (!verify_fingerprint) {
                if (id_out != nullptr) *id_out = id;
                return true;
            }

            const std::uint64_t stored = detail::read_packed_bits(
                base_ + fp_offset_, static_cast<std::uint64_t>(id), fp_bits_);
            const std::uint64_t wanted =
                detail::fingerprint_value(digest, fp_bits_);
            if (stored != wanted) return false;

            if (id_out != nullptr) *id_out = id;
            return true;
        }
        return false;
    }

    const std::uint8_t* base_ = nullptr;
    std::size_t bytes_ = 0;
    std::uint64_t n_ = 0;
    std::uint64_t seed_ = 0;
    std::uint64_t fp_offset_ = 0;
    std::uint32_t fp_bits_ = 0;
    std::uint32_t layers_ = 0;
    bool valid_ = false;

    friend class Index;
};

// Owning index: holds the flat serialized blob and a validated view into it.
// Move-only (the view references the blob allocation).
class Index {
public:
    Index() = default;
    Index(Index&&) noexcept = default;
    Index& operator=(Index&&) noexcept = default;
    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;

    // Build from an array of key views.  Key bytes must remain valid only
    // during this call.  On failure `out` is left without a valid index.
    static BuildStatus build(std::span<const KeyView> keys,
                             const BuildConfig& config, Index& out,
                             BuildReport* report = nullptr);

    // Build from one contiguous key buffer plus an offsets array of length
    // n+1: key i is bytes [offsets[i], offsets[i+1]).  This matches the
    // typical host representation (packed dictionary blob + offset table).
    static BuildStatus build_blob(std::span<const std::uint8_t> key_data,
                                  std::span<const std::uint64_t> offsets,
                                  const BuildConfig& config, Index& out,
                                  BuildReport* report = nullptr);

    // Validate and adopt a serialized blob (copies/moves ownership in).
    static BuildStatus load(std::vector<std::uint8_t> blob, Index& out);

    const IndexView& view() const noexcept { return view_; }
    const std::vector<std::uint8_t>& blob() const noexcept { return blob_; }

    // Convenience forwarding to the hot view.
    bool lookup(KeyView key, std::uint32_t* id = nullptr) const noexcept {
        return view_.lookup(key, id);
    }
    std::uint32_t map(KeyView key) const noexcept { return view_.map(key); }
    bool contains(KeyView key) const noexcept { return view_.contains(key); }
    std::uint64_t size() const noexcept { return view_.size(); }
    bool valid() const noexcept { return view_.valid(); }

    // Release the underlying blob; the view is invalidated.
    std::vector<std::uint8_t> take_blob() {
        view_ = IndexView{};
        return std::move(blob_);
    }

private:
    std::vector<std::uint8_t> blob_;
    IndexView view_;
};

}  // namespace cbi
