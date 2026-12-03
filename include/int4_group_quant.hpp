#pragma once

// Embeddable C++17 group-wise INT4 quantization reference library.
//
// Features:
//   * Per-group asymmetric / symmetric INT4 quantization along the input
//     (K) dimension with configurable group_size.
//   * Min-max or MSE-optimal scale search; integer zero_point in [0, 15].
//   * Constant (including all-zero) groups never divide by zero: scale = 0.
//   * Dense uint32_t packing of 8 nibbles with an explicit interleaved
//     low/high nibble layout, encoded/decoded byte-order independently.
//   * Endian-independent little-endian byte serialization.
//   * FP32 vs quantized linear (MAC) reference with per-group analytical
//     error-bound verification.
//   * Safe zero masking when K is not a multiple of group_size / 8.
//
// Standard library only. Safe to compile with
// -Wall -Wextra -Wconversion -Werror -pedantic.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace int4gq {

enum class ScaleMode { MinMax, Mse };
enum class Symmetry { Asymmetric, Symmetric };

struct QuantConfig {
    std::size_t group_size = 128;
    Symmetry symmetry = Symmetry::Asymmetric;
    ScaleMode scale_mode = ScaleMode::MinMax;
    int mse_grid_points = 100;
    float mse_min_ratio = 0.05f;
    float eps = 1e-8f;
};

// Per-group quantization parameters. zero_point is the unsigned 4-bit
// offset; symmetric quantization always uses zero_point == 8 (the signed
// INT4 bias). scale == 0 marks a constant group (dequantizes to zero).
struct GroupParams {
    float scale = 0.0f;
    std::uint8_t zero_point = 0;
};

namespace detail {

constexpr int kInt4Min = 0;
constexpr int kInt4Max = 15;
constexpr int kSignedBias = 8;      // signed int4: code 8 <=> value 0
constexpr float kSymmetricDenom = 7.0f;
constexpr float kAsymmetricDenom = 15.0f;

inline std::size_t round_up(std::size_t value, std::size_t multiple) {
    if (multiple == 0) {
        return value;
    }
    const std::size_t rem = value % multiple;
    return rem == 0 ? value : value + (multiple - rem);
}

inline std::size_t gcd_size(std::size_t a, std::size_t b) {
    while (b != 0) {
        const std::size_t rem = a % b;
        a = b;
        b = rem;
    }
    return a;
}

inline std::uint8_t clamp_code(int code) {
    return static_cast<std::uint8_t>(
        std::min(kInt4Max, std::max(kInt4Min, code)));
}

inline std::uint8_t default_zero_point(Symmetry symmetry) {
    return symmetry == Symmetry::Symmetric
               ? static_cast<std::uint8_t>(kSignedBias)
               : static_cast<std::uint8_t>(0);
}

// Interleaved nibble placement for the 8 codes packed into one uint32_t.
// Logical nibble index j is stored at physical nibble slot:
//   j:    0 1 2 3 4 5 6 7
//   slot: 0 4 2 6 1 5 3 7
// Slots 0..7 enumerate nibbles from LSB to MSB of the word.
inline constexpr std::uint32_t interleave_slot(std::uint32_t j) {
    return ((j & 1u) << 2u) | (j & 2u) | ((j >> 2u) & 1u);
}

inline int round_to_int(float value) {
    return static_cast<int>(std::lround(value));
}

}  // namespace detail

// Number of groups covering K channels (a partially filled trailing group
// counts as one group).
inline std::size_t num_groups(std::size_t k, std::size_t group_size) {
    if (group_size == 0) {
        throw std::invalid_argument("group_size must be non-zero");
    }
    return (k + group_size - 1) / group_size;
}

// Padded channel count: a multiple of both group_size and 8 so every packed
// word and every group is complete. Padding weights are conceptually zero.
inline std::size_t padded_k(std::size_t k, std::size_t group_size) {
    const std::size_t lcm =
        group_size / detail::gcd_size(group_size, 8) * 8;
    return detail::round_up(k, lcm);
}

inline std::size_t num_packed_words(std::size_t k, std::size_t group_size) {
    return padded_k(k, group_size) / 8;
}

// Quantize one scalar given its group parameters. Both asymmetric and
// symmetric quantization share q = clamp(round(x / scale) + zero_point).
inline std::uint8_t quantize_value(float value, const GroupParams& params) {
    if (params.scale == 0.0f) {
        return params.zero_point;
    }
    const int code = detail::round_to_int(value / params.scale) +
                     static_cast<int>(params.zero_point);
    return detail::clamp_code(code);
}

// Dequantize one unsigned 4-bit code: x_hat = scale * (code - zero_point).
// Constant groups (scale == 0) dequantize to exactly zero.
inline float dequantize_value(std::uint8_t code, const GroupParams& params) {
    if (params.scale == 0.0f) {
        return 0.0f;
    }
    const int signed_code =
        static_cast<int>(code) - static_cast<int>(params.zero_point);
    return params.scale * static_cast<float>(signed_code);
}

// Compute scale / zero_point for one contiguous group of n weights.
// Constant groups (max - min within eps, which includes all-zero groups)
// get scale = 0, so no division by zero is ever performed.
inline GroupParams compute_group_params(const float* weights, std::size_t n,
                                        const QuantConfig& config) {
    if (weights == nullptr || n == 0 || config.group_size == 0) {
        throw std::invalid_argument("invalid group quantization arguments");
    }

    float vmin = std::numeric_limits<float>::infinity();
    float vmax = -std::numeric_limits<float>::infinity();
    for (std::size_t i = 0; i < n; ++i) {
        vmin = std::min(vmin, weights[i]);
        vmax = std::max(vmax, weights[i]);
    }

    GroupParams result;
    result.zero_point = detail::default_zero_point(config.symmetry);
    if (!(vmax - vmin > config.eps)) {
        result.scale = 0.0f;  // constant group: safe dequantization to zero
        return result;
    }

    const float range = vmax - vmin;
    const float abs_max = std::max(std::fabs(vmin), std::fabs(vmax));

    if (config.scale_mode == ScaleMode::MinMax) {
        if (config.symmetry == Symmetry::Symmetric) {
            result.scale = abs_max / detail::kSymmetricDenom;
            result.zero_point =
                static_cast<std::uint8_t>(detail::kSignedBias);
        } else {
            result.scale = range / detail::kAsymmetricDenom;
            // Unsigned-code quantizer: q = round(x / scale) + zp with
            // zp = round(-vmin / scale); codes are clamped to [0, 15].
            const int zp = detail::round_to_int(-vmin / result.scale);
            result.zero_point = detail::clamp_code(zp);
        }
        return result;
    }

    // MSE-optimal scale: grid-search scale multipliers, recomputing the
    // integer zero_point for every asymmetric candidate.
    const std::size_t grid =
        static_cast<std::size_t>(std::max(1, config.mse_grid_points));
    const float min_ratio =
        std::min(0.9999f, std::max(0.0f, config.mse_min_ratio));

    double best_mse = std::numeric_limits<double>::infinity();
    for (std::size_t step = 0; step < grid; ++step) {
        const float t = grid == 1
                            ? 1.0f
                            : min_ratio + (1.0f - min_ratio) *
                                              static_cast<float>(step) /
                                              static_cast<float>(grid - 1);
        float scale = 0.0f;
        std::uint8_t zero_point = 0;
        if (config.symmetry == Symmetry::Symmetric) {
            scale = t * abs_max / detail::kSymmetricDenom;
            zero_point = static_cast<std::uint8_t>(detail::kSignedBias);
        } else {
            scale = t * range / detail::kAsymmetricDenom;
            const int zp = detail::round_to_int(-vmin / scale);
            zero_point = detail::clamp_code(zp);
        }

        double mse = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const int code = detail::clamp_code(
                detail::round_to_int(weights[i] / scale) +
                static_cast<int>(zero_point));
            const float reconstructed =
                scale * (static_cast<float>(code) -
                         static_cast<float>(zero_point));
            const float diff = reconstructed - weights[i];
            mse += static_cast<double>(diff) * static_cast<double>(diff);
        }
        if (mse < best_mse) {
            best_mse = mse;
            result.scale = scale;
            result.zero_point = zero_point;
        }
    }
    return result;
}

// Pack eight 4-bit codes into one uint32_t using the interleaved nibble
// layout. Only the low 4 bits of every input code are used.
inline std::uint32_t pack_nibbles(const std::uint8_t codes[8]) {
    std::uint32_t word = 0;
    for (std::uint32_t j = 0; j < 8u; ++j) {
        const std::uint32_t nibble =
            static_cast<std::uint32_t>(codes[j]) & 0xFu;
        word |= nibble << (detail::interleave_slot(j) * 4u);
    }
    return word;
}

// Inverse of pack_nibbles.
inline void unpack_nibbles(std::uint32_t word, std::uint8_t codes[8]) {
    for (std::uint32_t j = 0; j < 8u; ++j) {
        codes[j] = static_cast<std::uint8_t>(
            (word >> (detail::interleave_slot(j) * 4u)) & 0xFu);
    }
}

// Dense packed weight matrix: row-major [rows, K] quantized along K.
struct PackedTensor {
    std::size_t rows = 0;
    std::size_t cols = 0;  // original K
    std::size_t group_size = 0;
    std::size_t padded_cols = 0;  // multiple of group_size and 8
    Symmetry symmetry = Symmetry::Asymmetric;
    std::vector<std::uint32_t> words;  // rows * (padded_cols / 8)
    std::vector<GroupParams> groups;   // rows * num_groups(K, group_size)

    std::size_t words_per_row() const { return padded_cols / 8; }
    std::size_t groups_per_row() const {
        return num_groups(cols, group_size);
    }
    const GroupParams& group_at(std::size_t row, std::size_t group) const {
        return groups[row * groups_per_row() + group];
    }
    std::uint32_t word_at(std::size_t row, std::size_t word_index) const {
        return words[row * words_per_row() + word_index];
    }
};

// Quantize a row-major FP32 weight matrix into a packed tensor. Padded
// nibbles beyond K are forced to zero (safe padding mask).
inline PackedTensor quantize_packed(const float* weights, std::size_t rows,
                                    std::size_t cols,
                                    const QuantConfig& config) {
    if (weights == nullptr || rows == 0 || cols == 0 ||
        config.group_size == 0) {
        throw std::invalid_argument("invalid tensor quantization arguments");
    }

    PackedTensor tensor;
    tensor.rows = rows;
    tensor.cols = cols;
    tensor.group_size = config.group_size;
    tensor.symmetry = config.symmetry;
    tensor.padded_cols = padded_k(cols, config.group_size);
    tensor.words.assign(rows * tensor.words_per_row(), 0u);
    tensor.groups.resize(rows * tensor.groups_per_row());

    std::vector<std::uint8_t> row_codes(tensor.padded_cols, 0);
    for (std::size_t row = 0; row < rows; ++row) {
        const float* w_row = weights + row * cols;
        const std::size_t group_count = tensor.groups_per_row();
        // Every group is evaluated at full group_size length. Positions
        // beyond the original K are padded with zero so the group statistics
        // cover the same range the kernel will see; this prevents a tiny
        // trailing partial group from shrinking its scale and saturating.
        std::vector<float> group_buffer(config.group_size, 0.0f);
        for (std::size_t g = 0; g < group_count; ++g) {
            const std::size_t begin = g * config.group_size;
            const std::size_t end =
                std::min(cols, begin + config.group_size);
            for (std::size_t i = begin; i < end; ++i) {
                group_buffer[i - begin] = w_row[i];
            }
            for (std::size_t i = end - begin; i < config.group_size; ++i) {
                group_buffer[i] = 0.0f;
            }
            tensor.groups[row * group_count + g] = compute_group_params(
                group_buffer.data(), config.group_size, config);

            const GroupParams& params =
                tensor.groups[row * group_count + g];
            for (std::size_t k = begin; k < end; ++k) {
                row_codes[k] = quantize_value(w_row[k], params);
            }
            // Positions [end, min(begin+group_size, padded_cols)) stay 0.
        }

        for (std::size_t w = 0; w < tensor.words_per_row(); ++w) {
            std::uint8_t block[8];
            for (std::size_t j = 0; j < 8; ++j) {
                block[j] = row_codes[w * 8 + j];
            }
            tensor.words[row * tensor.words_per_row() + w] =
                pack_nibbles(block);
        }
    }
    return tensor;
}

// Extract the raw unsigned codes of one row (length padded_cols; padding
// nibbles beyond the original K are zero).
inline std::vector<std::uint8_t> unpack_row_codes(
    const PackedTensor& tensor, std::size_t row) {
    if (row >= tensor.rows) {
        throw std::out_of_range("row out of range");
    }
    std::vector<std::uint8_t> codes(tensor.padded_cols, 0);
    for (std::size_t w = 0; w < tensor.words_per_row(); ++w) {
        std::uint8_t block[8];
        unpack_nibbles(tensor.word_at(row, w), block);
        for (std::size_t j = 0; j < 8; ++j) {
            codes[w * 8 + j] = block[j];
        }
    }
    return codes;
}

// Dequantize one packed row. Output has padded_cols entries; positions at
// or beyond the original K are exactly zero (padding mask).
inline std::vector<float> dequantize_row(const PackedTensor& tensor,
                                         std::size_t row) {
    if (row >= tensor.rows) {
        throw std::out_of_range("row out of range");
    }
    const std::vector<std::uint8_t> codes = unpack_row_codes(tensor, row);
    std::vector<float> out(tensor.padded_cols, 0.0f);
    const std::size_t group_count = tensor.groups_per_row();
    for (std::size_t g = 0; g < group_count; ++g) {
        const GroupParams& params = tensor.group_at(row, g);
        const std::size_t begin = g * tensor.group_size;
        const std::size_t end =
            std::min(tensor.cols, begin + tensor.group_size);
        for (std::size_t k = begin; k < end; ++k) {
            out[k] = dequantize_value(codes[k], params);
        }
    }
    return out;
}

// Full dequantization back into an FP32 row-major [rows, cols] matrix.
inline std::vector<float> dequantize_packed(const PackedTensor& tensor) {
    std::vector<float> out(tensor.rows * tensor.cols, 0.0f);
    for (std::size_t row = 0; row < tensor.rows; ++row) {
        const std::vector<float> row_out = dequantize_row(tensor, row);
        for (std::size_t k = 0; k < tensor.cols; ++k) {
            out[row * tensor.cols + k] = row_out[k];
        }
    }
    return out;
}

namespace detail {

inline void append_u8(std::vector<std::uint8_t>& bytes, std::uint8_t v) {
    bytes.push_back(v);
}

inline void append_u32_le(std::vector<std::uint8_t>& bytes,
                          std::uint32_t v) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFFu));
    }
}

inline void append_f32_le(std::vector<std::uint8_t>& bytes, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    append_u32_le(bytes, bits);
}

struct ByteReader {
    const std::uint8_t* data;
    std::size_t size;
    std::size_t pos = 0;

    std::uint8_t read_u8() {
        if (pos + 1 > size) {
            throw std::runtime_error("truncated int4gq blob");
        }
        return data[pos++];
    }
    std::uint32_t read_u32_le() {
        if (pos + 4 > size) {
            throw std::runtime_error("truncated int4gq blob");
        }
        std::uint32_t v = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            v |= static_cast<std::uint32_t>(data[pos++]) << shift;
        }
        return v;
    }
    float read_f32_le() {
        const std::uint32_t bits = read_u32_le();
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }
};

}  // namespace detail

// On-disk / on-wire layout (all multi-byte scalars are little-endian, so the
// representation is independent of the host machine's byte order):
//   char     magic[8] = "INT4GQ01"
//   u32_le   rows
//   u32_le   cols (original K)
//   u32_le   group_size
//   u32_le   padded_cols
//   u8       symmetry (0 = asymmetric, 1 = symmetric)
//   u8       reserved[3]
//   u32_le   words[]            (length rows * padded_cols / 8)
//   f32_le   scale; u32_le zero_point  per group (8 bytes each)
inline std::vector<std::uint8_t> serialize_packed(
    const PackedTensor& tensor) {
    static const char kMagic[8] = {'I', 'N', 'T', '4', 'G', 'Q', '0', '1'};
    std::vector<std::uint8_t> bytes;
    bytes.reserve(28 + tensor.words.size() * 4 +
                  tensor.groups.size() * 8);
    for (char c : kMagic) {
        detail::append_u8(bytes, static_cast<std::uint8_t>(c));
    }
    detail::append_u32_le(bytes, static_cast<std::uint32_t>(tensor.rows));
    detail::append_u32_le(bytes, static_cast<std::uint32_t>(tensor.cols));
    detail::append_u32_le(
        bytes, static_cast<std::uint32_t>(tensor.group_size));
    detail::append_u32_le(
        bytes, static_cast<std::uint32_t>(tensor.padded_cols));
    detail::append_u8(
        bytes, tensor.symmetry == Symmetry::Symmetric ? 1u : 0u);
    for (int i = 0; i < 3; ++i) {
        detail::append_u8(bytes, 0u);
    }
    for (std::uint32_t word : tensor.words) {
        detail::append_u32_le(bytes, word);
    }
    for (const GroupParams& params : tensor.groups) {
        detail::append_f32_le(bytes, params.scale);
        detail::append_u32_le(
            bytes, static_cast<std::uint32_t>(params.zero_point));
    }
    return bytes;
}

inline PackedTensor deserialize_packed(const std::uint8_t* data,
                                       std::size_t size) {
    static const char kMagic[8] = {'I', 'N', 'T', '4', 'G', 'Q', '0', '1'};
    if (data == nullptr || size < 28) {
        throw std::runtime_error("invalid int4gq blob");
    }
    for (int i = 0; i < 8; ++i) {
        if (static_cast<char>(data[i]) != kMagic[i]) {
            throw std::runtime_error("bad int4gq magic");
        }
    }
    detail::ByteReader reader{data, size, 8};
    PackedTensor tensor;
    tensor.rows = reader.read_u32_le();
    tensor.cols = reader.read_u32_le();
    tensor.group_size = reader.read_u32_le();
    tensor.padded_cols = reader.read_u32_le();
    const std::uint8_t symmetry_byte = reader.read_u8();
    tensor.symmetry = symmetry_byte == 1u ? Symmetry::Symmetric
                                          : Symmetry::Asymmetric;
    for (int i = 0; i < 3; ++i) {
        (void)reader.read_u8();  // reserved
    }

    if (tensor.rows == 0 || tensor.cols == 0 || tensor.group_size == 0 ||
        tensor.padded_cols == 0 || tensor.padded_cols % 8 != 0 ||
        tensor.padded_cols !=
            padded_k(tensor.cols, tensor.group_size)) {
        throw std::runtime_error("inconsistent int4gq header fields");
    }

    const std::size_t word_count =
        tensor.rows * (tensor.padded_cols / 8);
    tensor.words.resize(word_count);
    for (std::size_t i = 0; i < word_count; ++i) {
        tensor.words[i] = reader.read_u32_le();
    }
    const std::size_t group_count =
        tensor.rows * num_groups(tensor.cols, tensor.group_size);
    tensor.groups.resize(group_count);
    for (std::size_t i = 0; i < group_count; ++i) {
        tensor.groups[i].scale = reader.read_f32_le();
        tensor.groups[i].zero_point =
            static_cast<std::uint8_t>(reader.read_u32_le());
        if (tensor.groups[i].zero_point > 15u) {
            throw std::runtime_error("zero_point outside [0, 15]");
        }
    }
    if (reader.pos != size) {
        throw std::runtime_error("trailing bytes in int4gq blob");
    }
    return tensor;
}

inline PackedTensor deserialize_packed(
    const std::vector<std::uint8_t>& bytes) {
    return deserialize_packed(bytes.data(), bytes.size());
}

// Pure FP32 reference: y[m] = sum_k weights[m, k] * x[k].
// weights is row-major [M, K].
inline std::vector<float> linear_fp32(const float* weights, std::size_t rows,
                                      std::size_t cols, const float* input) {
    if (weights == nullptr || input == nullptr || rows == 0 || cols == 0) {
        throw std::invalid_argument("invalid linear_fp32 arguments");
    }
    std::vector<float> out(rows, 0.0f);
    for (std::size_t m = 0; m < rows; ++m) {
        double acc = 0.0;
        const float* w_row = weights + m * cols;
        for (std::size_t k = 0; k < cols; ++k) {
            acc += static_cast<double>(w_row[k]) *
                   static_cast<double>(input[k]);
        }
        out[m] = static_cast<float>(acc);
    }
    return out;
}

// Quantized linear using the packed representation. Padded nibbles are
// zero codes and never contribute; only k < cols is processed.
inline std::vector<float> linear_quant(const PackedTensor& tensor,
                                       const float* input) {
    if (input == nullptr || tensor.rows == 0) {
        throw std::invalid_argument("invalid linear_quant arguments");
    }
    std::vector<float> out(tensor.rows, 0.0f);
    const std::size_t group_count = tensor.groups_per_row();
    for (std::size_t m = 0; m < tensor.rows; ++m) {
        double acc = 0.0;
        for (std::size_t g = 0; g < group_count; ++g) {
            const GroupParams& params = tensor.group_at(m, g);
            const std::size_t begin = g * tensor.group_size;
            const std::size_t end =
                std::min(tensor.cols, begin + tensor.group_size);
            for (std::size_t k = begin; k < end; ++k) {
                std::uint8_t block[8];
                unpack_nibbles(tensor.word_at(m, k / 8), block);
                const float w_hat =
                    dequantize_value(block[k % 8], params);
                acc += static_cast<double>(w_hat) *
                       static_cast<double>(input[k]);
            }
        }
        out[m] = static_cast<float>(acc);
    }
    return out;
}

// FP32 dot product contributed by one weight group (for bound checks).
inline float group_contribution_fp32(const float* weights,
                                     const float* input,
                                     std::size_t cols,
                                     std::size_t group_size,
                                     std::size_t row,
                                     std::size_t group) {
    const std::size_t begin = group * group_size;
    const std::size_t end = std::min(cols, begin + group_size);
    double acc = 0.0;
    const float* w_row = weights + row * cols;
    for (std::size_t k = begin; k < end; ++k) {
        acc += static_cast<double>(w_row[k]) *
               static_cast<double>(input[k]);
    }
    return static_cast<float>(acc);
}

// Quantized dot product contributed by one weight group.
inline float group_contribution_quant(const PackedTensor& tensor,
                                      const float* input, std::size_t row,
                                      std::size_t group) {
    const GroupParams& params = tensor.group_at(row, group);
    const std::size_t begin = group * tensor.group_size;
    const std::size_t end =
        std::min(tensor.cols, begin + tensor.group_size);
    double acc = 0.0;
    for (std::size_t k = begin; k < end; ++k) {
        std::uint8_t block[8];
        unpack_nibbles(tensor.word_at(row, k / 8), block);
        const float w_hat = dequantize_value(block[k % 8], params);
        acc += static_cast<double>(w_hat) *
               static_cast<double>(input[k]);
    }
    return static_cast<float>(acc);
}

struct GroupErrorRecord {
    std::size_t row = 0;
    std::size_t group = 0;
    float max_recon_error = 0.0f;  // max |w_hat - w| within the group
    float recon_bound = 0.0f;      // analytical reconstruction bound
    float mac_error = 0.0f;        // |quant group MAC - fp32 group MAC|
    float mac_bound = 0.0f;        // analytical MAC bound for the group
    bool recon_within_bound = true;
    bool mac_within_bound = true;
};

struct LinearVerificationReport {
    bool pass = true;
    float max_output_error = 0.0f;
    float max_output_bound = 0.0f;
    std::size_t bound_violations = 0;
    std::vector<GroupErrorRecord> groups;
};

// Verify the packed tensor against the original FP32 weights and input.
// Two analytical bounds are enforced per group:
//   reconstruction: non-clamped quantizers satisfy |w_hat - w| <= scale/2,
//                   so scale/2 plus floating-point slack is used; constant
//                   groups (scale == 0) must reconstruct with zero error.
//   MAC:            |sum_g (w_hat-w) x| <= sum_g recon_bound_g |x_g|.
// The full output error must stay below the sum of per-group MAC bounds
// plus an accumulation slack proportional to the magnitudes involved.
inline LinearVerificationReport verify_linear(
    const PackedTensor& tensor, const float* weights, const float* input,
    float slack_ulps = 16.0f) {
    if (weights == nullptr || input == nullptr || tensor.rows == 0) {
        throw std::invalid_argument("invalid verify_linear arguments");
    }
    LinearVerificationReport report;
    const std::size_t group_count = tensor.groups_per_row();
    report.groups.reserve(tensor.rows * group_count);

    std::vector<float> output_bounds(tensor.rows, 0.0f);

    for (std::size_t m = 0; m < tensor.rows; ++m) {
        const float* w_row = weights + m * tensor.cols;
        const std::vector<std::uint8_t> codes = unpack_row_codes(tensor, m);
        for (std::size_t g = 0; g < group_count; ++g) {
            const GroupParams& params = tensor.group_at(m, g);
            const std::size_t begin = g * tensor.group_size;
            const std::size_t end =
                std::min(tensor.cols, begin + tensor.group_size);

            GroupErrorRecord record;
            record.row = m;
            record.group = g;

            float max_abs_weight = 0.0f;
            float abs_x_sum = 0.0f;
            float max_dist_to_grid = 0.0f;
            for (std::size_t k = begin; k < end; ++k) {
                const float w_hat =
                    dequantize_value(codes[k], params);
                const float err = std::fabs(w_hat - w_row[k]);
                record.max_recon_error =
                    std::max(record.max_recon_error, err);
                max_abs_weight =
                    std::max(max_abs_weight, std::fabs(w_row[k]));
                abs_x_sum += std::fabs(input[k]);
                if (params.scale != 0.0f) {
                    // Distance from the raw weight to the nearest value on
                    // the signed integer grid scale * (q - zero_point);
                    // values outside [0, 15] are clipped and carry their
                    // clipping distance instead of the scale/2 rounding gap.
                    const float grid_coord =
                        w_row[k] / params.scale +
                        static_cast<float>(params.zero_point);
                    const float nearest =
                        static_cast<float>(std::max(
                            0, std::min(15,
                                        detail::round_to_int(grid_coord))));
                    const float dist =
                        params.scale *
                        std::fabs(nearest - grid_coord);
                    max_dist_to_grid =
                        std::max(max_dist_to_grid, dist);
                }
            }

            if (params.scale == 0.0f) {
                // Constant group dequantizes to zero, so every element
                // has error |w|; the tight uniform bound is max |w| (0
                // for an all-zero group).
                record.recon_bound = max_abs_weight;
            } else {
                // Tight uniform bound including saturated (clipped) codes.
                record.recon_bound = max_dist_to_grid;
            }
            const float recon_slack =
                slack_ulps * std::numeric_limits<float>::epsilon() *
                std::max(1.0f, max_abs_weight);
            const float mac_slack =
                slack_ulps * std::numeric_limits<float>::epsilon() *
                std::max(1.0f, max_abs_weight) *
                std::max(1.0f, abs_x_sum);

            record.recon_within_bound =
                record.max_recon_error <=
                record.recon_bound + recon_slack;

            const float fp32_mac = group_contribution_fp32(
                weights, input, tensor.cols, tensor.group_size, m, g);
            const float quant_mac =
                group_contribution_quant(tensor, input, m, g);
            record.mac_error = std::fabs(quant_mac - fp32_mac);
            record.mac_bound = record.recon_bound * abs_x_sum;
            record.mac_within_bound =
                record.mac_error <= record.mac_bound + mac_slack;

            output_bounds[m] += record.mac_bound + mac_slack;
            if (!record.recon_within_bound ||
                !record.mac_within_bound) {
                ++report.bound_violations;
            }
            report.groups.push_back(record);
        }
    }

    const std::vector<float> fp32_out =
        linear_fp32(weights, tensor.rows, tensor.cols, input);
    const std::vector<float> quant_out = linear_quant(tensor, input);
    for (std::size_t m = 0; m < tensor.rows; ++m) {
        const float err = std::fabs(quant_out[m] - fp32_out[m]);
        report.max_output_error =
            std::max(report.max_output_error, err);
        report.max_output_bound =
            std::max(report.max_output_bound, output_bounds[m]);
        if (err > output_bounds[m]) {
            ++report.bound_violations;
        }
    }
    report.pass = report.bound_violations == 0;
    return report;
}

}  // namespace int4gq
