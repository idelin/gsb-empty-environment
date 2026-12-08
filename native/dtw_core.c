/*
 * mc_dtw native DTW core: instantiates the templated banded kernel for
 * float64 and float32 row-major multichannel sequences.
 */
#include "dtw_core.h"

#include <math.h>
#include <stdlib.h>

/*
 * Canonical scalar frame distance: one IEEE double accumulator, channels
 * summed in ascending order. This is bit-for-bit the same operation order
 * as the pure-Python reference (mc_dtw/reference.py), so finite inputs
 * produce identical costs.
 *
 * The hot batch benchmark can opt into SIMD via MC_DTW_USE_SIMD (defined
 * by the extension build on supported architectures); the standalone
 * correctness harness keeps the scalar oracle path.
 */
#if defined(MC_DTW_USE_SIMD) && defined(__aarch64__)
#include <arm_neon.h>

static inline double mcdtw_frame_dist_f64_simd(const double *a,
                                               const double *b, int c) {
    float64x2_t acc0 = vdupq_n_f64(0.0);
    float64x2_t acc1 = vdupq_n_f64(0.0);
    int k = 0;
    for (; k + 4 <= c; k += 4) {
        float64x2_t da = vsubq_f64(vld1q_f64(a + k), vld1q_f64(b + k));
        acc0 = vaddq_f64(acc0, vabsq_f64(da));
        float64x2_t da2 =
            vsubq_f64(vld1q_f64(a + k + 2), vld1q_f64(b + k + 2));
        acc1 = vaddq_f64(acc1, vabsq_f64(da2));
    }
    float64x2_t sum = vaddq_f64(acc0, acc1);
    double total = vgetq_lane_f64(sum, 0) + vgetq_lane_f64(sum, 1);
    for (; k < c; ++k) {
        double diff = a[k] - b[k];
        total += fabs(diff);
    }
    return total;
}

static inline double mcdtw_frame_dist_f32_simd(const float *a,
                                              const float *b, int c) {
    float32x4_t acc0 = vdupq_n_f32(0.0f);
    float32x4_t acc1 = vdupq_n_f32(0.0f);
    int k = 0;
    for (; k + 8 <= c; k += 8) {
        float32x4_t da = vsubq_f32(vld1q_f32(a + k), vld1q_f32(b + k));
        acc0 = vaddq_f32(acc0, vabsq_f32(da));
        float32x4_t da2 =
            vsubq_f32(vld1q_f32(a + k + 4), vld1q_f32(b + k + 4));
        acc1 = vaddq_f32(acc1, vabsq_f32(da2));
    }
    float32x4_t sum = vaddq_f32(acc0, acc1);
    float32x2_t half = vpadd_f32(vget_low_f32(sum), vget_high_f32(sum));
    float32_t total_f = vget_lane_f32(vpadd_f32(half, half), 0);
    double total = (double)total_f;
    for (; k < c; ++k) {
        double diff = (double)a[k] - (double)b[k];
        total += fabs(diff);
    }
    return total;
}

#define MCDTW_FRAME_DIST(ap, bp, cc, out)                                     \
    do {                                                                       \
        if (sizeof(MCDTW_ELEM) == sizeof(double)) {                             \
            (out) = mcdtw_frame_dist_f64_simd((const double *)(ap),            \
                                             (const double *)(bp), (cc));     \
        } else {                                                               \
            (out) = mcdtw_frame_dist_f32_simd((const float *)(ap),            \
                                               (const float *)(bp), (cc));    \
        }                                                                      \
    } while (0)

#else
#define MCDTW_FRAME_DIST(ap, bp, cc, out)                                     \
    do {                                                                       \
        const MCDTW_ELEM *_mcdtw_a = (ap);                                    \
        const MCDTW_ELEM *_mcdtw_b = (bp);                                    \
        double _mcdtw_acc = 0.0;                                              \
        for (int _mcdtw_c = 0; _mcdtw_c < (cc); ++_mcdtw_c) {                \
            double _mcdtw_diff =                                              \
                (double)_mcdtw_a[_mcdtw_c] - (double)_mcdtw_b[_mcdtw_c];      \
            _mcdtw_acc += fabs(_mcdtw_diff);                                   \
        }                                                                      \
        (out) = _mcdtw_acc;                                                   \
    } while (0)
#endif

#define MCDTW_ELEM double
#define MCDTW_NAME mcdtw_pair_f64_impl
#include "dtw_kernel.inl"
#undef MCDTW_ELEM
#undef MCDTW_NAME

#define MCDTW_ELEM float
#define MCDTW_NAME mcdtw_pair_f32_impl
#include "dtw_kernel.inl"
#undef MCDTW_ELEM
#undef MCDTW_NAME

int mcdtw_pair_f64(const double *a, const double *b, int na, int nb,
                   int channels, int window, double cutoff, int want_path,
                   int *path_i, int *path_j, int path_cap, int *path_len,
                   int *truncated, double *cost) {
    return mcdtw_pair_f64_impl(a, b, na, nb, channels, window, cutoff,
                               want_path, path_i, path_j, path_cap,
                               path_len, truncated, cost);
}

int mcdtw_pair_f32(const float *a, const float *b, int na, int nb,
                   int channels, int window, double cutoff, int want_path,
                   int *path_i, int *path_j, int path_cap, int *path_len,
                   int *truncated, double *cost) {
    return mcdtw_pair_f32_impl(a, b, na, nb, channels, window, cutoff,
                               want_path, path_i, path_j, path_cap,
                               path_len, truncated, cost);
}

const char *mcdtw_strerror(int code) {
    switch (code) {
    case MC_DTW_OK:
        return "ok";
    case MC_DTW_ERR_INVALID_ARG:
        return "invalid DTW argument";
    case MC_DTW_ERR_ZERO_LENGTH:
        return "DTW sequences must be non-empty (length >= 1)";
    case MC_DTW_ERR_WINDOW_UNREACHABLE:
        return "DTW window offset is smaller than the endpoint length gap; "
               "no alignment path stays inside the symmetric band";
    case MC_DTW_ERR_CHANNELS:
        return "DTW sequences must have at least one channel";
    case MC_DTW_ERR_NOMEM:
        return "DTW kernel out of memory";
    default:
        return "unknown DTW error";
    }
}
