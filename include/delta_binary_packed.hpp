#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace delta_packed {

// Default Parquet DELTA_BINARY_PACKED geometry:
// 128 deltas per block, 4 miniblocks, so every miniblock holds 32 deltas.
inline constexpr std::uint32_t kDefaultBlockSize = 128;
inline constexpr std::uint32_t kDefaultMiniblocksPerBlock = 4;

// Largest block size accepted by the encoder/decoder.  The limit bounds
// memory allocation and rejects adversarial block_size varints.
inline constexpr std::uint32_t kMaxBlockSize = 1u << 24;

enum class DeltaError {
    kOk = 0,
    kInvalidArgument,     // null pointer or malformed block geometry
    kTruncatedStream,     // input ends while more bytes were required
    kMalformedUleb128,    // varint exceeds 10 bytes / 64 bits
    kValueOutOfRange,     // decoded value does not fit the target type
    kBitWidthOutOfRange,  // miniblock bit_width is greater than 64
    kBlockSizeOutOfRange, // block_size violates spec or the hard cap
    kUnexpectedTrailingData,
    kOutOfMemory
};

const char* ErrorName(DeltaError error) noexcept;

// Encodes `values` using Parquet DELTA_BINARY_PACKED into `out` (appended).
// Only int32_t and int64_t are well-formed Parquet input types.
//
// block_size:           positive multiple of 128.
// miniblocks_per_block: divisor of block_size; block_size / miniblocks_per_block
//                       must be a multiple of 8.
template <typename T>
DeltaError Encode(const std::vector<T>& values,
                  std::vector<std::uint8_t>& out,
                  std::uint32_t block_size = kDefaultBlockSize,
                  std::uint32_t miniblocks_per_block = kDefaultMiniblocksPerBlock);

// Decodes a Parquet DELTA_BINARY_PACKED stream produced by Encode (or any
// spec-compliant producer).  On success `out` contains exactly
// total_value_count values and every input byte has been consumed.
template <typename T>
DeltaError Decode(const std::uint8_t* data,
                  std::size_t size,
                  std::vector<T>& out);

template <typename T>
DeltaError Decode(const std::vector<std::uint8_t>& data, std::vector<T>& out) {
    return Decode<T>(data.data(), data.size(), out);
}

extern template DeltaError Encode<std::int32_t>(const std::vector<std::int32_t>&,
                                                std::vector<std::uint8_t>&,
                                                std::uint32_t, std::uint32_t);
extern template DeltaError Encode<std::int64_t>(const std::vector<std::int64_t>&,
                                                std::vector<std::uint8_t>&,
                                                std::uint32_t, std::uint32_t);
extern template DeltaError Decode<std::int32_t>(const std::uint8_t*, std::size_t,
                                                std::vector<std::int32_t>&);
extern template DeltaError Decode<std::int64_t>(const std::uint8_t*, std::size_t,
                                                std::vector<std::int64_t>&);

}  // namespace delta_packed
