// Reference validation suite for the group-wise INT4 quantization library.
// Standard library only; compile with:
//   g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic -O2
//       -Iinclude tests/test_int4_group_quant.cpp -o test_int4

#include "int4_group_quant.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace int4gq;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

bool nearly_equal(float a, float b, float rel_tol = 1e-5f,
                  float abs_tol = 1e-6f) {
    return std::fabs(a - b) <=
           std::max(abs_tol, rel_tol *
                                 std::max(std::fabs(a), std::fabs(b)));
}

std::mt19937 make_rng() {
    // Fixed seed: deterministic reference validation.
    return std::mt19937(0x494E5434u);
}

std::vector<float> random_matrix(std::mt19937& rng, std::size_t rows,
                                 std::size_t cols, float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    std::vector<float> data(rows * cols);
    for (float& v : data) {
        v = dist(rng);
    }
    return data;
}

std::vector<float> random_vector(std::mt19937& rng, std::size_t n,
                                 float lo, float hi) {
    return random_matrix(rng, 1, n, lo, hi);
}

// ---------------------------------------------------------------------------
// 1. Interleaved low/high nibble packing, exact inverse and bit layout.
// ---------------------------------------------------------------------------
void test_nibble_interleave_layout() {
    constexpr std::array<std::uint8_t, 8> kCodes = {0, 1, 2, 3,
                                                     4, 5, 6, 7};
    const std::uint32_t word = pack_nibbles(kCodes.data());
    // slot(j) = [0, 4, 2, 6, 1, 5, 3, 7], so word =
    // 0<<0 | 4<<16 | 2<<8 | 6<<24 | 1<<4 | 5<<20 | 3<<12 | 7<<28
    constexpr std::uint32_t kExpected = 0x73516240u;
    check(word == kExpected, "interleaved nibble word layout mismatch");

    std::array<std::uint8_t, 8> decoded{};
    unpack_nibbles(word, decoded.data());
    for (std::size_t i = 0; i < 8; ++i) {
        check(decoded[i] == kCodes[i],
              "unpack_nibbles must invert pack_nibbles");
    }

    // Exhaustive 4-bit code coverage, including all-0xF nibbles.
    std::array<std::uint8_t, 8> all_f{};
    all_f.fill(15);
    check(pack_nibbles(all_f.data()) == 0xFFFFFFFFu,
          "all-fifteen nibbles must fill every bit");
    std::array<std::uint8_t, 8> decoded_f{};
    unpack_nibbles(0xFFFFFFFFu, decoded_f.data());
    for (std::uint8_t v : decoded_f) {
        check(v == 15, "all-ones word must decode to fifteen everywhere");
    }

    // Values above 15 must be masked to their low nibble, never overflow.
    std::array<std::uint8_t, 8> wide{};
    for (std::size_t i = 0; i < 8; ++i) {
        wide[i] = static_cast<std::uint8_t>(0x10u + i);
    }
    std::array<std::uint8_t, 8> low{};
    for (std::size_t i = 0; i < 8; ++i) {
        low[i] = static_cast<std::uint8_t>(i);
    }
    check(pack_nibbles(wide.data()) == pack_nibbles(low.data()),
          "packing must use only the low 4 bits of each code");
}

// ---------------------------------------------------------------------------
// 2. Endian-independent little-endian serialization round trip.
// ---------------------------------------------------------------------------
void test_serialization_round_trip() {
    std::mt19937 rng = make_rng();
    QuantConfig config;
    config.group_size = 16;
    const std::size_t rows = 3;
    const std::size_t cols = 37;  // not a multiple of group_size or 8
    const std::vector<float> weights =
        random_matrix(rng, rows, cols, -2.0f, 2.0f);
    const PackedTensor tensor =
        quantize_packed(weights.data(), rows, cols, config);

    const std::vector<std::uint8_t> blob = serialize_packed(tensor);
    check(blob.size() ==
              28 + tensor.words.size() * 4 + tensor.groups.size() * 8,
          "serialized blob size must match the documented layout");

    const PackedTensor restored = deserialize_packed(blob);
    check(restored.rows == tensor.rows && restored.cols == tensor.cols &&
              restored.group_size == tensor.group_size &&
              restored.padded_cols == tensor.padded_cols &&
              restored.symmetry == tensor.symmetry,
          "deserialized header fields must match");
    check(restored.words == tensor.words,
          "deserialized packed words must be bit-identical");
    check(restored.groups.size() == tensor.groups.size(),
          "deserialized group count must match");
    for (std::size_t i = 0; i < tensor.groups.size(); ++i) {
        check(restored.groups[i].scale == tensor.groups[i].scale &&
                  restored.groups[i].zero_point ==
                      tensor.groups[i].zero_point,
              "deserialized group parameters must be bit-identical");
    }

    // First bytes are the fixed magic, regardless of host endianness.
    static const std::array<std::uint8_t, 8> kMagic = {
        'I', 'N', 'T', '4', 'G', 'Q', '0', '1'};
    for (std::size_t i = 0; i < kMagic.size(); ++i) {
        check(blob[i] == kMagic[i], "blob must start with the magic bytes");
    }

    // Corrupted blobs must be rejected rather than silently decoded.
    std::vector<std::uint8_t> bad_magic = blob;
    bad_magic[0] = 'X';
    bool threw = false;
    try {
        (void)deserialize_packed(bad_magic);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "bad magic must be rejected");

    std::vector<std::uint8_t> truncated(blob.begin(), blob.end() - 1);
    threw = false;
    try {
        (void)deserialize_packed(truncated);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "truncated blob must be rejected");

    std::vector<std::uint8_t> trailing = blob;
    trailing.push_back(0);
    threw = false;
    try {
        (void)deserialize_packed(trailing);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "trailing-byte blob must be rejected");
}

// ---------------------------------------------------------------------------
// 3. All-zero group: no division by zero, scale == 0, exact zero output.
// ---------------------------------------------------------------------------
void test_all_zero_group() {
    QuantConfig config;
    config.group_size = 8;
    const std::size_t n = 16;
    const std::vector<float> weights(n, 0.0f);
    const GroupParams params =
        compute_group_params(weights.data(), n, config);
    check(params.scale == 0.0f,
          "all-zero group must record scale 0 (no division by zero)");

    const PackedTensor tensor =
        quantize_packed(weights.data(), 1, n, config);
    check(tensor.groups.size() == 2, "two groups expected for 16 channels");
    for (const GroupParams& gp : tensor.groups) {
        check(gp.scale == 0.0f, "every all-zero group must have scale 0");
    }
    const std::vector<float> deq = dequantize_packed(tensor);
    for (float v : deq) {
        check(v == 0.0f, "all-zero group must dequantize to exact zero");
    }

    // Linear on all-zero weights must produce exact zero outputs.
    std::mt19937 rng = make_rng();
    const std::vector<float> input =
        random_vector(rng, n, -100.0f, 100.0f);
    const std::vector<float> out = linear_quant(tensor, input.data());
    check(out.size() == 1 && out[0] == 0.0f,
          "quantized linear of zero weights must be exactly zero");

    // A group that is constant but non-zero also avoids division by zero;
    // it dequantizes to zero and its reconstruction bound is |constant|.
    const std::vector<float> constant(n, 3.5f);
    const GroupParams cp =
        compute_group_params(constant.data(), n, config);
    check(cp.scale == 0.0f,
          "constant non-zero group must also record scale 0");
    const std::vector<float> cdeq =
        dequantize_packed(quantize_packed(constant.data(), 1, n, config));
    for (float v : cdeq) {
        check(v == 0.0f,
              "constant non-zero group dequantizes to zero by design");
    }
}

// ---------------------------------------------------------------------------
// 4. Extreme overflow: out-of-range values clamp to codes 0 / 15 and never
// escape the 4-bit range.
// ---------------------------------------------------------------------------
void test_extreme_overflow() {
    QuantConfig config;
    config.group_size = 8;
    const std::size_t n = 8;
    const std::vector<float> weights = {-1e30f, -100.0f, -1.0f, -0.1f,
                                         0.0f,   0.25f,  1.0f,  1e30f};
    const GroupParams params =
        compute_group_params(weights.data(), n, config);
    check(params.zero_point <= 15, "zero_point must stay in [0, 15]");
    check(params.scale > 0.0f && std::isfinite(params.scale),
          "extreme-value group must get a finite positive scale");

    const std::uint8_t low_code = quantize_value(-1e30f, params);
    const std::uint8_t high_code = quantize_value(1e30f, params);
    check(low_code == 0, "negative overflow must clamp to code 0");
    check(high_code == 15, "positive overflow must clamp to code 15");

    for (float v : weights) {
        const std::uint8_t code = quantize_value(v, params);
        check(code <= 15, "every code must fit in 4 bits");
    }

    // Edge values right at the representable boundaries map exactly.
    const float lo_bound =
        -params.scale * static_cast<float>(params.zero_point);
    const float hi_bound =
        params.scale *
        static_cast<float>(15 - static_cast<int>(params.zero_point));
    check(quantize_value(lo_bound, params) == 0,
          "lower representable boundary maps to code 0");
    check(quantize_value(hi_bound, params) == 15,
          "upper representable boundary maps to code 15");

    // A whole tensor containing extreme values still passes MAC bounds.
    std::mt19937 rng = make_rng();
    std::vector<float> big = random_matrix(rng, 4, 24, -1.0f, 1.0f);
    big[0] = -1e20f;
    big[23] = 1e20f;
    const PackedTensor tensor =
        quantize_packed(big.data(), 4, 24, config);
    const std::vector<float> input =
        random_vector(rng, 24, -1.0f, 1.0f);
    const LinearVerificationReport report =
        verify_linear(tensor, big.data(), input.data());
    check(report.pass,
          "extreme overflow tensor must still satisfy MAC error bounds");
}

// ---------------------------------------------------------------------------
// 5. Unaligned dimensions: K divisible by neither group_size nor 8. Padding
// nibbles are forced to zero and masked out of every computation.
// ---------------------------------------------------------------------------
void test_unaligned_dimensions_and_padding() {
    QuantConfig config;
    config.group_size = 16;
    const std::size_t rows = 2;
    const std::size_t cols = 21;  // groups: 2; padded: 32 (4 words)
    std::mt19937 rng = make_rng();
    const std::vector<float> weights =
        random_matrix(rng, rows, cols, -1.0f, 1.0f);
    const PackedTensor tensor =
        quantize_packed(weights.data(), rows, cols, config);

    check(tensor.padded_cols == 32, "K must be padded to a multiple of 8");
    check(tensor.words.size() == rows * 4,
          "one uint32_t per eight padded channels");
    check(tensor.groups.size() == rows * 2,
          "trailing partial group still counts as one group");

    for (std::size_t row = 0; row < rows; ++row) {
        const std::vector<std::uint8_t> codes =
            unpack_row_codes(tensor, row);
        check(codes.size() == 32, "codes cover the padded channel count");
        for (std::size_t k = cols; k < 32; ++k) {
            check(codes[k] == 0, "padding nibbles must be zero");
        }
        const std::vector<float> deq = dequantize_row(tensor, row);
        for (std::size_t k = cols; k < 32; ++k) {
            check(deq[k] == 0.0f, "padding must dequantize to zero");
        }
    }

    // Padding never contributes even when the input vector is large.
    std::vector<float> input(32, 1000.0f);
    const std::vector<float> q_out = linear_quant(tensor, input.data());
    const std::vector<float> fp_out =
        linear_fp32(weights.data(), rows, cols, input.data());
    // FP32 reference must see exactly the same first `cols` activations.
    std::vector<float> fp_direct(rows, 0.0f);
    for (std::size_t m = 0; m < rows; ++m) {
        double acc = 0.0;
        for (std::size_t k = 0; k < cols; ++k) {
            acc += static_cast<double>(weights[m * cols + k]) * 1000.0;
        }
        fp_direct[m] = static_cast<float>(acc);
    }
    for (std::size_t m = 0; m < rows; ++m) {
        // The only difference here is INT4 quantization (~scale/2 per
        // channel); padding nibbles themselves contribute exactly zero.
        check(std::fabs(q_out[m] - fp_direct[m]) <=
                  0.05f * std::max(1.0f, std::fabs(fp_direct[m])),
              "padding channels must not affect the MAC result");
        check(nearly_equal(fp_out[m], fp_direct[m], 1e-6f),
              "reference MACs must agree on the shared input slice");
    }

    // The documented size helpers stay self-consistent.
    check(num_packed_words(cols, config.group_size) == 4,
          "num_packed_words must count the padded words");
    check(num_groups(cols, config.group_size) == 2,
          "num_groups must count the partial trailing group");
}

// ---------------------------------------------------------------------------
// 6. Signed INT4 bias: symmetric quantization always uses zero_point == 8,
// with zero mapping to code 8 and symmetric reconstruction around zero.
// ---------------------------------------------------------------------------
void test_signed_bias_symmetric() {
    QuantConfig config;
    config.group_size = 8;
    config.symmetry = Symmetry::Symmetric;
    const std::size_t n = 8;
    const std::vector<float> weights = {-7.0f, -3.5f, -1.0f, -0.25f,
                                         0.0f,  0.5f,  2.0f,  7.0f};
    const GroupParams params =
        compute_group_params(weights.data(), n, config);
    check(params.zero_point == 8,
          "symmetric quantization must apply the +8 signed bias");
    check(nearly_equal(params.scale, 1.0f, 1e-6f),
          "symmetric min-max scale is max|w| / 7");

    check(quantize_value(0.0f, params) == 8, "zero maps to code 8");
    check(quantize_value(7.0f, params) == 15, "+7 maps to code 15");
    check(quantize_value(-7.0f, params) == 1, "-7 maps to code 1");
    check(dequantize_value(8, params) == 0.0f,
          "code 8 dequantizes to exact zero");
    check(dequantize_value(15, params) == 7.0f,
          "code 15 dequantizes to +7 * scale");
    check(dequantize_value(1, params) == -7.0f,
          "code 1 dequantizes to -7 * scale");

    // Symmetric zero point must stay at 8 even under MSE search.
    QuantConfig mse_config = config;
    mse_config.scale_mode = ScaleMode::Mse;
    const GroupParams mse_params =
        compute_group_params(weights.data(), n, mse_config);
    check(mse_params.zero_point == 8,
          "MSE symmetric search must keep zero_point at 8");
}

// ---------------------------------------------------------------------------
// 7. Asymmetric zero points stay inside [0, 15]; a min-max [0, positive]
// group drives zero_point toward 0.
// ---------------------------------------------------------------------------
void test_asymmetric_zero_point() {
    QuantConfig config;
    config.group_size = 8;
    const std::size_t n = 8;
    const std::vector<float> weights = {0.0f, 0.5f, 1.0f, 1.5f,
                                         2.0f, 2.5f, 3.0f, 3.75f};
    const GroupParams params =
        compute_group_params(weights.data(), n, config);
    check(params.zero_point <= 15, "asymmetric zero_point within [0, 15]");
    check(params.zero_point == 0,
          "non-negative group should produce zero_point 0");
    check(nearly_equal(params.scale, 3.75f / 15.0f, 1e-6f),
          "asymmetric min-max scale is range / 15");
    check(quantize_value(0.0f, params) == 0, "zero maps to code 0");
    check(quantize_value(3.75f, params) == 15, "maximum maps to code 15");

    // Mixed-sign group lands at an interior zero point.
    const std::vector<float> mixed = {-1.0f, -0.5f, 0.0f, 0.25f,
                                       0.5f,  1.0f,  1.5f, 2.0f};
    const GroupParams mp = compute_group_params(mixed.data(), n, config);
    check(mp.zero_point > 0 && mp.zero_point < 15,
          "mixed-sign group should produce an interior zero_point");
    for (float v : mixed) {
        const std::uint8_t code = quantize_value(v, mp);
        check(code <= 15, "asymmetric codes stay within 4 bits");
        check(nearly_equal(dequantize_value(code, mp), v, 0.0f, mp.scale),
              "round-trip error must not exceed one quantization step");
    }
}

// ---------------------------------------------------------------------------
// 8. MSE-optimal scale never performs worse than min-max on the same group.
// ---------------------------------------------------------------------------
void test_mse_vs_minmax() {
    std::mt19937 rng = make_rng();
    QuantConfig minmax_config;
    minmax_config.group_size = 64;
    QuantConfig mse_config = minmax_config;
    mse_config.scale_mode = ScaleMode::Mse;
    mse_config.mse_grid_points = 64;

    int mse_wins_or_ties = 0;
    const int trials = 40;
    for (int trial = 0; trial < trials; ++trial) {
        // Sparse outliers make min-max waste range; MSE should prefer a
        // tighter scale.
        std::vector<float> weights =
            random_vector(rng, minmax_config.group_size, -1.0f, 1.0f);
        for (std::size_t i = 0; i < weights.size(); i += 17) {
            weights[i] = (i % 2 == 0) ? 8.0f : -8.0f;
        }

        const GroupParams mm =
            compute_group_params(weights.data(), weights.size(),
                                 minmax_config);
        const GroupParams mse =
            compute_group_params(weights.data(), weights.size(),
                                 mse_config);
        check(mse.scale > 0.0f && mse.zero_point <= 15,
              "MSE parameters must remain valid");

        double mm_err = 0.0;
        double mse_err = 0.0;
        for (float v : weights) {
            const float a = dequantize_value(quantize_value(v, mm), mm);
            const float b = dequantize_value(quantize_value(v, mse), mse);
            mm_err += static_cast<double>(a - v) *
                      static_cast<double>(a - v);
            mse_err += static_cast<double>(b - v) *
                       static_cast<double>(b - v);
        }
        check(mse_err <= mm_err + 1e-12,
              "MSE-optimal scale must not be worse than min-max");
        if (mse_err <= mm_err) {
            ++mse_wins_or_ties;
        }
    }
    check(mse_wins_or_ties == trials,
          "MSE search should match or beat min-max on every trial");
}

// ---------------------------------------------------------------------------
// 9. Quantized linear vs pure FP32 linear with full per-group bound checks,
// across aligned and unaligned shapes, all symmetry / scale combinations.
// ---------------------------------------------------------------------------
void test_linear_error_bounds() {
    std::mt19937 rng = make_rng();
    const std::vector<std::size_t> shapes = {8, 16, 17, 33, 64, 100, 129};
    const std::vector<std::size_t> group_sizes = {8, 16, 64};

    for (std::size_t cols : shapes) {
        for (std::size_t group_size : group_sizes) {
            for (int symmetry = 0; symmetry < 2; ++symmetry) {
                for (int mode = 0; mode < 2; ++mode) {
                    QuantConfig config;
                    config.group_size = group_size;
                    config.symmetry = symmetry == 0
                                          ? Symmetry::Asymmetric
                                          : Symmetry::Symmetric;
                    config.scale_mode = mode == 0 ? ScaleMode::MinMax
                                                  : ScaleMode::Mse;
                    config.mse_grid_points = 24;
                    const std::size_t rows = 5;
                    const std::vector<float> weights = random_matrix(
                        rng, rows, cols, -3.0f, 3.0f);
                    const std::vector<float> input =
                        random_vector(rng, cols, -2.0f, 2.0f);

                    const PackedTensor tensor = quantize_packed(
                        weights.data(), rows, cols, config);
                    const std::vector<float> fp = linear_fp32(
                        weights.data(), rows, cols, input.data());
                    const std::vector<float> q =
                        linear_quant(tensor, input.data());
                    const LinearVerificationReport report = verify_linear(
                        tensor, weights.data(), input.data());

                    check(report.pass,
                          "all per-group reconstruction/MAC bounds must hold");
                    check(report.groups.size() ==
                              rows * num_groups(cols, group_size),
                          "verification must inspect every group");
                    for (std::size_t m = 0; m < rows; ++m) {
                        check(std::fabs(q[m] - fp[m]) <=
                                  report.max_output_bound + 1e-4f,
                              "quantized MAC error stays within the "
                              "analytical per-group bound");
                    }

                    // Dequantization itself must satisfy the same bound.
                    const std::vector<float> deq =
                        dequantize_packed(tensor);
                    for (std::size_t m = 0; m < rows; ++m) {
                        for (std::size_t g = 0;
                             g < tensor.groups_per_row(); ++g) {
                            const GroupParams& gp =
                                tensor.group_at(m, g);
                            const std::size_t begin =
                                g * tensor.group_size;
                            const std::size_t end =
                                std::min(cols, begin + tensor.group_size);
                            for (std::size_t k = begin; k < end; ++k) {
                                const float w = weights[m * cols + k];
                                float bound = 0.0f;
                                if (gp.scale == 0.0f) {
                                    bound = std::fabs(w);
                                } else {
                                    // Tight bound including saturation:
                                    // distance to the nearest clipped code.
                                    const float coord =
                                        w / gp.scale +
                                        static_cast<float>(gp.zero_point);
                                    const int clipped =
                                        std::max(0, std::min(15,
                                                             static_cast<int>(
                                                                 std::lround(
                                                                     coord))));
                                    bound = gp.scale *
                                            std::fabs(
                                                static_cast<float>(clipped) -
                                                coord);
                                }
                                check(std::fabs(deq[m * cols + k] - w) <=
                                          bound + 1e-5f,
                                      "dequant error within tight code bound");
                            }
                        }
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 10. Randomized fuzz: arbitrary shapes and configs, including zeros and
// extreme magnitudes; all invariants must always hold.
// ---------------------------------------------------------------------------
void test_fuzz_invariants() {
    std::mt19937 rng = make_rng();
    std::uniform_int_distribution<std::size_t> shape_dist(1, 200);
    std::uniform_int_distribution<std::size_t> group_dist(1, 80);
    std::uniform_int_distribution<int> mode_dist(0, 3);

    for (int trial = 0; trial < 120; ++trial) {
        const std::size_t rows = shape_dist(rng);
        const std::size_t cols = shape_dist(rng);
        QuantConfig config;
        config.group_size = group_dist(rng);
        const int mode = mode_dist(rng);
        config.symmetry = (mode & 1) == 0 ? Symmetry::Asymmetric
                                          : Symmetry::Symmetric;
        config.scale_mode = (mode & 2) == 0 ? ScaleMode::MinMax
                                            : ScaleMode::Mse;
        config.mse_grid_points = 16;

        std::vector<float> weights(rows * cols);
        std::uniform_real_distribution<float> value_dist(-5.0f, 5.0f);
        for (float& v : weights) {
            v = value_dist(rng);
        }
        // Sprinkle zeros and extreme values.
        for (std::size_t i = 0; i < weights.size(); i += 23) {
            weights[i] = 0.0f;
        }
        for (std::size_t i = 1; i < weights.size(); i += 41) {
            weights[i] = (i % 2 == 0) ? 1e15f : -1e15f;
        }

        const PackedTensor tensor =
            quantize_packed(weights.data(), rows, cols, config);
        check(tensor.padded_cols % 8 == 0 &&
                  tensor.padded_cols % tensor.group_size == 0,
              "padded K is a multiple of both 8 and group_size");
        check(tensor.words.size() ==
                  rows * (tensor.padded_cols / 8),
              "packed word count matches the padded shape");
        for (const GroupParams& gp : tensor.groups) {
            check(gp.zero_point <= 15,
                  "fuzz: zero_point always inside [0, 15]");
            check(gp.scale >= 0.0f,
                  "fuzz: scale is never negative or NaN");
            if (config.symmetry == Symmetry::Symmetric &&
                gp.scale != 0.0f) {
                check(gp.zero_point == 8,
                      "fuzz: non-constant symmetric group keeps bias 8");
            }
        }
        for (std::size_t row = 0; row < rows; ++row) {
            const std::vector<std::uint8_t> codes =
                unpack_row_codes(tensor, row);
            for (std::size_t k = cols; k < tensor.padded_cols; ++k) {
                check(codes[k] == 0, "fuzz: padding nibble stays zero");
            }
        }

        // Serialization must survive every shape as well.
        const std::vector<std::uint8_t> blob =
            serialize_packed(tensor);
        const PackedTensor restored = deserialize_packed(blob);
        check(restored.words == tensor.words &&
                  restored.groups.size() == tensor.groups.size(),
              "fuzz: serialization round trip is lossless");

        const std::vector<float> input =
            random_vector(rng, cols, -1.0f, 1.0f);
        const LinearVerificationReport report =
            verify_linear(tensor, weights.data(), input.data());
        check(report.pass, "fuzz: MAC error bounds must always hold");
    }
}

// ---------------------------------------------------------------------------
// 11. Argument validation: invalid configs and buffers are rejected.
// ---------------------------------------------------------------------------
void test_argument_validation() {
    QuantConfig config;
    config.group_size = 0;
    const std::vector<float> weights(8, 1.0f);
    bool threw = false;
    try {
        (void)quantize_packed(weights.data(), 1, 8, config);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "group_size 0 must be rejected");

    threw = false;
    try {
        (void)num_groups(8, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "num_groups with group_size 0 must be rejected");

    threw = false;
    try {
        (void)quantize_packed(nullptr, 1, 8, QuantConfig{});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "null weight buffer must be rejected");
}

}  // namespace

int main() {
    test_nibble_interleave_layout();
    test_serialization_round_trip();
    test_all_zero_group();
    test_extreme_overflow();
    test_unaligned_dimensions_and_padding();
    test_signed_bias_symmetric();
    test_asymmetric_zero_point();
    test_mse_vs_minmax();
    test_linear_error_bounds();
    test_fuzz_invariants();
    test_argument_validation();

    std::cout << "checks: " << g_checks
              << ", failures: " << g_failures << '\n';
    if (g_failures != 0) {
        return EXIT_FAILURE;
    }
    std::cout << "ALL INT4 GROUP-QUANT TESTS PASSED\n";
    return EXIT_SUCCESS;
}
