#pragma once

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <vector>

#include "seqalign/sequence_alignment.hpp"

#if defined(__aarch64__) || defined(_M_ARM64)
#  if defined(__ARM_NEON) || defined(_M_ARM64)
#    define SEQALIGN_HAVE_NEON_DIAG 1
#    include <arm_neon.h>
#  endif
#endif

namespace seqalign::detail {

constexpr std::int16_t kNeonSentinel = -29000;
constexpr std::int64_t kNeonInputMagnitudeLimit = 128;
constexpr std::int64_t kNeonPathBoundLimit = 24000;

inline bool neon_diagonal_available() noexcept {
#if defined(SEQALIGN_HAVE_NEON_DIAG)
    return true;
#else
    return false;
#endif
}

// Conservative upper bound on |score| for every prefix path. Pair columns
// contribute substitution scores; each gap run has one open marginal and all
// remaining gap columns use extend. At most p+1 runs can occur around p pairs.
inline std::int64_t bounded_path_magnitude(int n, int m,
                                           std::int64_t substitution_limit,
                                           std::int64_t open_abs,
                                           std::int64_t extend_abs) {
    const int paired_limit = std::min(n, m);
    std::int64_t best = 0;
    for (int p = 0; p <= paired_limit; ++p) {
        const std::int64_t gap_columns =
            static_cast<std::int64_t>(n) + m - 2LL * p;
        const std::int64_t run_limit =
            std::min<std::int64_t>(gap_columns, static_cast<std::int64_t>(p) + 1);
        std::int64_t gap_bound = gap_columns * extend_abs;
        if (open_abs > extend_abs) {
            gap_bound += run_limit * (open_abs - extend_abs);
        }
        best = std::max(best, static_cast<std::int64_t>(p) * substitution_limit +
                                  gap_bound);
    }
    return best;
}

inline bool neon_int16_safe(const std::vector<Symbol>& a,
                            const std::vector<Symbol>& b,
                            const ScoreTable& table,
                            const GapParameters& gap) {
    if (!neon_diagonal_available()) return false;
    if (gap.open < -kNeonInputMagnitudeLimit ||
        gap.open > kNeonInputMagnitudeLimit ||
        gap.extend < -kNeonInputMagnitudeLimit ||
        gap.extend > kNeonInputMagnitudeLimit) {
        return false;
    }
    std::int64_t substitution_limit = 0;
    for (Score value : table.values()) {
        const std::int64_t magnitude = value >= 0 ? value : -value;
        if (magnitude > kNeonInputMagnitudeLimit) return false;
        substitution_limit = std::max(substitution_limit, magnitude);
    }
    if (static_cast<int>(a.size()) == 0 || static_cast<int>(b.size()) == 0)
        return false;
    for (Symbol symbol : a) {
        if (!table.contains(symbol)) return false;
    }
    for (Symbol symbol : b) {
        if (!table.contains(symbol)) return false;
    }
    const std::int64_t open_abs = gap.open >= 0 ? gap.open : -gap.open;
    const std::int64_t extend_abs = gap.extend >= 0 ? gap.extend : -gap.extend;
    const std::int64_t bound = bounded_path_magnitude(
        static_cast<int>(a.size()), static_cast<int>(b.size()),
        substitution_limit, open_abs, extend_abs);
    return bound <= kNeonPathBoundLimit;
}

inline std::vector<std::int16_t> make_compact_int16_table(
    const ScoreTable& table) {
    std::vector<std::int16_t> compact(table.values().size());
    for (std::size_t i = 0; i < table.values().size(); ++i) {
        compact[i] = static_cast<std::int16_t>(table.values()[i]);
    }
    // The four-alphabet TBL path reads two 16-byte table registers.
    if (compact.size() < 16) compact.resize(16, 0);
    return compact;
}

#if defined(SEQALIGN_HAVE_NEON_DIAG)
// Standard affine Gotoh recurrence scheduled by anti-diagonals. Independent
// cells on one diagonal are processed eight at a time with int16 NEON.
// Caller must have passed neon_int16_safe.
inline Score neon_diagonal_score_i16(const std::vector<Symbol>& a,
                                     const std::vector<Symbol>& b,
                                     const std::vector<std::int16_t>& compact_table,
                                     int alphabet,
                                     GapParameters gap) {
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    const std::int16_t* table_values = compact_table.data();

    std::vector<std::int16_t> p2_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p2_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p2_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> substitution(n + 1);

    p1_p[0] = 0;
    const int16x8_t open_vector = vdupq_n_s16(static_cast<std::int16_t>(gap.open));
    const int16x8_t extend_vector =
        vdupq_n_s16(static_cast<std::int16_t>(gap.extend));

    for (int diagonal = 1; diagonal <= n + m; ++diagonal) {
        const int low = std::max(1, diagonal - m);
        const int high = std::min(n, diagonal - 1);

        int score_i = low;
        if (alphabet <= 4) {
            for (; score_i + 7 <= high; score_i += 8) {
                const int base = diagonal - score_i - 1;
                auto reverse_four = [](int32x4_t value) {
                    return vcombine_s32(vrev64_s32(vget_high_s32(value)),
                                        vrev64_s32(vget_low_s32(value)));
                };

                const int32x4_t a_first = vld1q_s32(&a[score_i - 1]);
                const int32x4_t a_last = vld1q_s32(&a[score_i + 3]);
                const int32x4_t b_asc0 = vld1q_s32(&b[base - 7]);
                const int32x4_t b_asc1 = vld1q_s32(&b[base - 3]);
                const int32x4_t b_first = reverse_four(b_asc1);
                const int32x4_t b_last = reverse_four(b_asc0);
                const int32x4_t index_first =
                    vaddq_s32(vmulq_n_s32(a_first, alphabet), b_first);
                const int32x4_t index_last =
                    vaddq_s32(vmulq_n_s32(a_last, alphabet), b_last);
                const int16x8_t indices =
                    vcombine_s16(vqmovn_s32(index_first),
                                 vqmovn_s32(index_last));

                const int16x8_t low_offsets = vshlq_n_s16(indices, 1);
                const int16x8_t high_offsets =
                    vaddq_s16(low_offsets, vdupq_n_s16(1));
                const uint8x8_t low_bytes =
                    vreinterpret_u8_s8(vmovn_s16(low_offsets));
                const uint8x8_t high_bytes =
                    vreinterpret_u8_s8(vmovn_s16(high_offsets));
                const uint8x8x2_t zipped = vzip_u8(low_bytes, high_bytes);
                const uint8x16_t byte_indices =
                    vcombine_u8(zipped.val[0], zipped.val[1]);

                const auto* table_bytes =
                    reinterpret_cast<const std::uint8_t*>(table_values);
                const uint8x16_t table0 = vld1q_u8(table_bytes);
                const uint8x16_t table1 = vld1q_u8(table_bytes + 16);
                const uint8x16x2_t table_registers{table0, table1};
                const uint8x16_t looked_up =
                    vqtbl2q_u8(table_registers, byte_indices);
                vst1q_s16(&substitution[score_i],
                          vreinterpretq_s16_u8(looked_up));
            }
        }
        for (; score_i <= high; ++score_i) {
            const int j = diagonal - score_i;
            substitution[score_i] =
                table_values[static_cast<std::size_t>(a[score_i - 1]) *
                                 static_cast<std::size_t>(alphabet) +
                             static_cast<std::size_t>(b[j - 1])];
        }

        if (diagonal <= m) {
            cur_p[0] = static_cast<std::int16_t>(kNeonSentinel);
            cur_v[0] = static_cast<std::int16_t>(kNeonSentinel);
            cur_h[0] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_h[0] + gap.extend,
                                       p1_p[0] + gap.open));
        }
        if (diagonal <= n) {
            const int i = diagonal;
            cur_p[i] = static_cast<std::int16_t>(kNeonSentinel);
            cur_h[i] = static_cast<std::int16_t>(kNeonSentinel);
            cur_v[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_v[i - 1] + gap.extend,
                                       p1_p[i - 1] + gap.open));
        }

        int i = low;
        for (; i + 7 <= high; i += 8) {
            const int16x8_t substitution_vector = vld1q_s16(&substitution[i]);

            int16x8_t pair_source =
                vmaxq_s16(vld1q_s16(&p2_p[i - 1]), vld1q_s16(&p2_v[i - 1]));
            pair_source =
                vmaxq_s16(pair_source, vld1q_s16(&p2_h[i - 1]));
            vst1q_s16(&cur_p[i],
                       vaddq_s16(pair_source, substitution_vector));

            const int16x8_t vertical_extend =
                vaddq_s16(vld1q_s16(&p1_v[i - 1]), extend_vector);
            const int16x8_t vertical_open =
                vaddq_s16(vld1q_s16(&p1_p[i - 1]), open_vector);
            vst1q_s16(&cur_v[i],
                      vmaxq_s16(vertical_extend, vertical_open));

            const int16x8_t horizontal_extend =
                vaddq_s16(vld1q_s16(&p1_h[i]), extend_vector);
            const int16x8_t horizontal_open =
                vaddq_s16(vld1q_s16(&p1_p[i]), open_vector);
            vst1q_s16(&cur_h[i],
                      vmaxq_s16(horizontal_extend, horizontal_open));
        }

        for (; i <= high; ++i) {
            const int j = diagonal - i;
            (void)j;
            cur_p[i] = static_cast<std::int16_t>(
                substitution[i] +
                std::max({p2_p[i - 1], p2_v[i - 1], p2_h[i - 1]}));
            cur_v[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_v[i - 1] + gap.extend,
                                       p1_p[i - 1] + gap.open));
            cur_h[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_h[i] + gap.extend,
                                       p1_p[i] + gap.open));
        }

        p2_p.swap(p1_p);
        p2_v.swap(p1_v);
        p2_h.swap(p1_h);
        p1_p.swap(cur_p);
        p1_v.swap(cur_v);
        p1_h.swap(cur_h);
    }

    return static_cast<Score>(std::max({p1_p[n], p1_v[n], p1_h[n]}));
}

// Fast path for the common uniform match/mismatch table produced by
// ScoreTable::identity. The equality score line is auto-vectorized by
// Clang/GCC into width-8 NEON operations.
inline bool neon_identity_parameters(const ScoreTable& table,
                                     Score& match_score,
                                     Score& mismatch_score) {
    const int alphabet = table.alphabet_size();
    if (alphabet <= 0 || table.values().empty()) return false;
    bool have_match = false;
    bool have_mismatch = false;
    match_score = 0;
    mismatch_score = 0;
    for (int i = 0; i < alphabet; ++i) {
        for (int j = 0; j < alphabet; ++j) {
            const Score value =
                table.values()[static_cast<std::size_t>(i) * alphabet + j];
            if (i == j) {
                if (!have_match) {
                    match_score = value;
                    have_match = true;
                } else if (value != match_score) {
                    return false;
                }
            } else if (value != mismatch_score) {
                if (!have_mismatch) {
                    mismatch_score = value;
                    have_mismatch = true;
                } else if (value != mismatch_score) {
                    return false;
                }
            }
        }
    }
    return have_match;
}

inline Score neon_diagonal_score_identity_i16(
    const std::vector<Symbol>& a,
    const std::vector<Symbol>& b,
    std::int16_t match_value,
    std::int16_t mismatch_value,
    GapParameters gap) {
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());

    std::vector<std::int16_t> p2_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p2_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p2_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> p1_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_p(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_v(n + 1, kNeonSentinel);
    std::vector<std::int16_t> cur_h(n + 1, kNeonSentinel);
    std::vector<std::int16_t> substitution(n + 1);

    p1_p[0] = 0;
    const int16x8_t open_vector = vdupq_n_s16(static_cast<std::int16_t>(gap.open));
    const int16x8_t extend_vector =
        vdupq_n_s16(static_cast<std::int16_t>(gap.extend));

    for (int diagonal = 1; diagonal <= n + m; ++diagonal) {
        const int low = std::max(1, diagonal - m);
        const int high = std::min(n, diagonal - 1);

#pragma clang loop vectorize(enable)
#pragma clang loop interleave_count(4)
        for (int i = low; i <= high; ++i) {
            const int j = diagonal - i;
            substitution[i] =
                (a[i - 1] == b[j - 1]) ? match_value : mismatch_value;
        }

        if (diagonal <= m) {
            cur_p[0] = static_cast<std::int16_t>(kNeonSentinel);
            cur_v[0] = static_cast<std::int16_t>(kNeonSentinel);
            cur_h[0] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_h[0] + gap.extend,
                                       p1_p[0] + gap.open));
        }
        if (diagonal <= n) {
            const int i = diagonal;
            cur_p[i] = static_cast<std::int16_t>(kNeonSentinel);
            cur_h[i] = static_cast<std::int16_t>(kNeonSentinel);
            cur_v[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_v[i - 1] + gap.extend,
                                       p1_p[i - 1] + gap.open));
        }

        int i = low;
        for (; i + 7 <= high; i += 8) {
            const int16x8_t substitution_vector = vld1q_s16(&substitution[i]);

            int16x8_t pair_source =
                vmaxq_s16(vld1q_s16(&p2_p[i - 1]), vld1q_s16(&p2_v[i - 1]));
            pair_source =
                vmaxq_s16(pair_source, vld1q_s16(&p2_h[i - 1]));
            vst1q_s16(&cur_p[i],
                       vaddq_s16(pair_source, substitution_vector));

            const int16x8_t vertical_extend =
                vaddq_s16(vld1q_s16(&p1_v[i - 1]), extend_vector);
            const int16x8_t vertical_open =
                vaddq_s16(vld1q_s16(&p1_p[i - 1]), open_vector);
            vst1q_s16(&cur_v[i],
                      vmaxq_s16(vertical_extend, vertical_open));

            const int16x8_t horizontal_extend =
                vaddq_s16(vld1q_s16(&p1_h[i]), extend_vector);
            const int16x8_t horizontal_open =
                vaddq_s16(vld1q_s16(&p1_p[i]), open_vector);
            vst1q_s16(&cur_h[i],
                      vmaxq_s16(horizontal_extend, horizontal_open));
        }

        for (; i <= high; ++i) {
            cur_p[i] = static_cast<std::int16_t>(
                substitution[i] +
                std::max({p2_p[i - 1], p2_v[i - 1], p2_h[i - 1]}));
            cur_v[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_v[i - 1] + gap.extend,
                                       p1_p[i - 1] + gap.open));
            cur_h[i] = static_cast<std::int16_t>(
                std::max<std::int32_t>(p1_h[i] + gap.extend,
                                       p1_p[i] + gap.open));
        }

        p2_p.swap(p1_p);
        p2_v.swap(p1_v);
        p2_h.swap(p1_h);
        p1_p.swap(cur_p);
        p1_v.swap(cur_v);
        p1_h.swap(cur_h);
    }

    return static_cast<Score>(std::max({p1_p[n], p1_v[n], p1_h[n]}));
}
#endif

}  // namespace seqalign::detail
