#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define VRMP_NEON 1
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#define VRMP_AVX 1
#endif

#define VRMP_INVALID (-1L)

/*
 * Exact self-join matrix profile with z-normalised Euclidean distance.
 *
 * Input  : x[0..n-1] double precision time series (may contain NaN/Inf).
 * Output : mp[i]  = minimum z-normalised squared Euclidean distance sqrt(...)
 *          mpi[i] = start index of the nearest neighbour (long, -1 if none)
 *
 * Semantics (mirrors a double precision naive sliding-window reference):
 *   - Window i is "valid" only when every x[i+k], k in [0,m), is finite and
 *     its sample variance is strictly positive.
 *   - Candidate j must be valid and |i-j| > exc (exclusion neighbourhood,
 *     typically floor(m/2)).
 *   - Equal distances resolve to the smallest j (strict < comparison while
 *     scanning j ascending).
 *   - No admissible candidate  -> mp = +inf, mpi = -1.
 */
int vrmp_matrix_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                        double *mp, int64_t *mpi) {
    if (n <= 0 || m <= 0 || m > n || exc < 0) return -1;

    const int64_t wcount = n - m + 1;
    /*
     * Global shift to small-amplitude coordinates. Rolling dot products and
     * correlation numerators are then free of billion-scale DC cancellation.
     */
    double shift = 0.0;
    for (int64_t i = 0; i < n; ++i) {
        if (isfinite(x[i])) { shift = x[i]; break; }
    }
    double *z = (double *)malloc((size_t)n * sizeof(double));
    double *mean = (double *)malloc((size_t)wcount * sizeof(double));
    double *sstd = (double *)malloc((size_t)wcount * sizeof(double));
    uint8_t *valid = (uint8_t *)malloc((size_t)wcount * sizeof(uint8_t));
    if (!z || !mean || !sstd || !valid) {
        free(z); free(mean); free(sstd); free(valid);
        return -2;
    }
    for (int64_t i = 0; i < n; ++i) z[i] = x[i] - shift;

    const double inv_m = 1.0 / (double)m;
    const double flat_tol = 1e-12;

    /*
     * Two-pass window statistics in shifted coordinates, identical summation
     * order to the naive reference so results match bit-for-bit.
     */
    for (int64_t i = 0; i < wcount; ++i) {
        if (!isfinite(z[i])) {
            valid[i] = 0; mean[i] = 0.0; sstd[i] = 0.0;
            continue;
        }
        double s = 0.0;
        int bad = 0;
        for (int64_t k = 0; k < m; ++k) {
            double v = z[i + k];
            if (!isfinite(v)) { bad = 1; break; }
            s += v;
        }
        if (bad) {
            valid[i] = 0; mean[i] = 0.0; sstd[i] = 0.0;
            continue;
        }
        double mu = s * inv_m;
        double var = 0.0;
        for (int64_t k = 0; k < m; ++k) {
            double d = z[i + k] - mu;
            var += d * d;
        }
        var *= inv_m;
        if (!(var > flat_tol)) {
            valid[i] = 0; mean[i] = 0.0; sstd[i] = 0.0;
        } else {
            valid[i] = 1; mean[i] = mu; sstd[i] = sqrt(var);
        }
    }
    int any_invalid = 0;
    for (int64_t i = 0; i < wcount; ++i)
        if (!valid[i]) { any_invalid = 1; break; }
#if defined(VRMP_NEON) && !defined(VRMP_NO_SIMD)
#define VRMP_HAVE_SIMD 1
#elif defined(__AVX2__) && !defined(VRMP_NO_SIMD)
#define VRMP_HAVE_SIMD 1
#else
#define VRMP_HAVE_SIMD 0
#endif
#if !VRMP_HAVE_SIMD
    (void)any_invalid;
#endif

    /*
     * Double-buffered rolling dot products.
     * prev[j] = <window i-1, window j>; cur[j] is built for window i.
     * Re-anchoring every REANCHOR_STEPS rows bounds floating-point drift.
     */
    /*
     * Adaptive re-anchor interval. Short windows re-anchor often (cheaply) so
     * tiny near-tie distance differences stay identical to the reference;
     * long windows keep the rolling overhead negligible.
     */
    int64_t reanchor_every;
    if (m <= 2) reanchor_every = 1;
    else if (m <= 4) reanchor_every = 32;
    else if (m <= 32) reanchor_every = 64;
    else if (m <= 128) reanchor_every = 128;
    else if (m <= 512) reanchor_every = 256;
    else reanchor_every = 512;
    double *prev = (double *)malloc((size_t)wcount * sizeof(double));
    double *cur = (double *)malloc((size_t)wcount * sizeof(double));
    double *inv_sstd = (double *)malloc((size_t)wcount * sizeof(double));
    if (!prev || !cur || !inv_sstd) {
        free(z); free(mean); free(sstd); free(valid); free(prev); free(cur);
        free(inv_sstd);
        return -2;
    }
    memset(prev, 0, (size_t)wcount * sizeof(double));
    memset(cur, 0, (size_t)wcount * sizeof(double));
    for (int64_t j = 0; j < wcount; ++j)
        inv_sstd[j] = valid[j] ? 1.0 / sstd[j] : 0.0;

    const double two_m = 2.0 * (double)m;

    for (int64_t i = 0; i < wcount; ++i) {
        double best_dist = INFINITY;
        int64_t best_j = VRMP_INVALID;

        if (valid[i]) {
            int64_t lo = i - exc; if (lo < 0) lo = 0;
            int64_t hi = i + exc; if (hi > wcount - 1) hi = wcount - 1;
            int reanchor = (i == 0 || (i % reanchor_every) == 0 ||
                            !valid[i - 1]);

            if (reanchor) {
                /* Full dot products for the anchor window. */
                const double *a = z + i;
                for (int64_t j = 0; j < wcount; ++j) {
                    if (!valid[j]) { cur[j] = 0.0; continue; }
                    const double *b = z + j;
                    double acc = 0.0;
                    for (int64_t k = 0; k < m; ++k) acc += a[k] * b[k];
                    cur[j] = acc;
                }
            } else {
                /*
                 * STOMP rolling update from the previous window row:
                 *   <W_i,W_j>   = <W_{i-1},W_{j-1}> - z[i-1]z[j-1]
                 *                                    + z[i+m-1]z[j+m-1]
                 * i.e. cur[j] = prev[j-1] + boundary corrections.
                 * An invalid predecessor forces a direct dot product so NaN
                 * or Inf gaps never poison the recursion.
                 */
                double x_out = z[i - 1];
                double x_in = z[i + m - 1];
#if VRMP_HAVE_SIMD
                if (!any_invalid && valid[i - 1]) {
                    /* j = 0 direct dot product. */
                    {
                        const double *a = z + i;
                        const double *b = z;
                        double acc = 0.0;
                        for (int64_t k = 0; k < m; ++k) acc += a[k] * b[k];
                        cur[0] = acc;
                    }
#if defined(VRMP_NEON)
                    float64x2_t vout = vdupq_n_f64(x_out);
                    float64x2_t vin = vdupq_n_f64(x_in);
                    int64_t j = 1;
                    for (; j + 2 <= wcount; j += 2) {
                        float64x2_t p = vld1q_f64(prev + j - 1);
                        float64x2_t zl = vld1q_f64(z + j - 1);
                        float64x2_t zr = vld1q_f64(z + j + m - 1);
                        float64x2_t r = vaddq_f64(
                            vsubq_f64(p, vmulq_f64(vout, zl)),
                            vmulq_f64(vin, zr));
                        vst1q_f64(cur + j, r);
                    }
                    for (; j < wcount; ++j)
                        cur[j] = prev[j - 1] - x_out * z[j - 1]
                                 + x_in * z[j + m - 1];
#elif defined(VRMP_AVX)
                    __m256d vout = _mm256_set1_pd(x_out);
                    __m256d vin = _mm256_set1_pd(x_in);
                    int64_t j = 1;
                    for (; j + 4 <= wcount; j += 4) {
                        __m256d p = _mm256_loadu_pd(prev + j - 1);
                        __m256d zl = _mm256_loadu_pd(z + j - 1);
                        __m256d zr = _mm256_loadu_pd(z + j + m - 1);
                        __m256d r = _mm256_add_pd(
                            _mm256_sub_pd(p, _mm256_mul_pd(vout, zl)),
                            _mm256_mul_pd(vin, zr));
                        _mm256_storeu_pd(cur + j, r);
                    }
                    for (; j < wcount; ++j)
                        cur[j] = prev[j - 1] - x_out * z[j - 1]
                                 + x_in * z[j + m - 1];
#endif
                } else
#endif
                {
                    for (int64_t j = 0; j < wcount; ++j) {
                        if (!valid[j]) {
                            cur[j] = 0.0;
                        } else if (j == 0 || !valid[i - 1] ||
                                   !valid[j - 1]) {
                            const double *a = z + i;
                            const double *b = z + j;
                            double acc = 0.0;
                            for (int64_t k = 0; k < m; ++k)
                                acc += a[k] * b[k];
                            cur[j] = acc;
                        } else {
                            cur[j] = prev[j - 1] - x_out * z[j - 1]
                                     + x_in * z[j + m - 1];
                        }
                    }
                }
            }

            double mi = mean[i];
            double si = sstd[i];

            /*
             * Scan candidates ascending so a strict < keeps the smallest index
             * on exact ties.
             */
#if VRMP_HAVE_SIMD
            /*
             * Stage 1: SIMD coarse filter on the mathematically equivalent
             * statistic corr = (cur - m*mi*mean) / (m*si*sstd). The window
             * with the largest corr has the smallest distance. The best few
             * candidates are re-judged in scalar stage 2 so the final distance
             * and smallest-index tie rule stay bit-faithful to the reference.
             */
            if (m > 4) {
                enum { KEEP = 8 };
                double keep_corr[KEEP];
                int64_t keep_idx[KEEP];
                for (int t = 0; t < KEEP; ++t) {
                    keep_corr[t] = -2.0; keep_idx[t] = -1;
                }
                int64_t j = 0;
                for (; j + 4 <= wcount; j += 4) {
#if defined(VRMP_NEON)
                    const float64x2_t vmmi = vdupq_n_f64((double)m * mi);
                    const float64x2_t vinvden =
                        vdupq_n_f64(1.0 / ((double)m * si));
                    float64x2_t q0 = vld1q_f64(cur + j);
                    float64x2_t q1 = vld1q_f64(cur + j + 2);
                    float64x2_t mu0 = vld1q_f64(mean + j);
                    float64x2_t mu1 = vld1q_f64(mean + j + 2);
                    float64x2_t is0 = vld1q_f64(inv_sstd + j);
                    float64x2_t is1 = vld1q_f64(inv_sstd + j + 2);
                    float64x2_t c0 = vmulq_f64(
                        vmulq_f64(vsubq_f64(q0, vmulq_f64(vmmi, mu0)),
                                  vinvden), is0);
                    float64x2_t c1 = vmulq_f64(
                        vmulq_f64(vsubq_f64(q1, vmulq_f64(vmmi, mu1)),
                                  vinvden), is1);
                    double cv[4] = {
                        vgetq_lane_f64(c0, 0), vgetq_lane_f64(c0, 1),
                        vgetq_lane_f64(c1, 0), vgetq_lane_f64(c1, 1)};
#elif defined(VRMP_AVX)
                    const __m256d vmmi = _mm256_set1_pd((double)m * mi);
                    const __m256d vinvden =
                        _mm256_set1_pd(1.0 / ((double)m * si));
                    __m256d q = _mm256_loadu_pd(cur + j);
                    __m256d mu = _mm256_loadu_pd(mean + j);
                    __m256d iss = _mm256_loadu_pd(inv_sstd + j);
                    __m256d cvv = _mm256_mul_pd(
                        _mm256_mul_pd(_mm256_sub_pd(q,
                                        _mm256_mul_pd(vmmi, mu)), vinvden),
                        iss);
                    double cv[4];
                    _mm256_storeu_pd(cv, cvv);
#endif
                    for (int lane = 0; lane < 4; ++lane) {
                        int64_t cj = j + lane;
                        if (!valid[cj] || (cj >= lo && cj <= hi)) continue;
                        double c = cv[lane];
                        if (c <= keep_corr[KEEP - 1]) continue;
                        int slot = KEEP - 1;
                        while (slot > 0 && c > keep_corr[slot - 1]) {
                            keep_corr[slot] = keep_corr[slot - 1];
                            keep_idx[slot] = keep_idx[slot - 1];
                            --slot;
                        }
                        keep_corr[slot] = c;
                        keep_idx[slot] = cj;
                    }
                }
                for (; j < wcount; ++j) {
                    if (!valid[j] || (j >= lo && j <= hi)) continue;
                    double c = (cur[j] - (double)m * mi * mean[j]) *
                               (1.0 / ((double)m * si)) * inv_sstd[j];
                    if (c <= keep_corr[KEEP - 1]) continue;
                    int slot = KEEP - 1;
                    while (slot > 0 && c > keep_corr[slot - 1]) {
                        keep_corr[slot] = keep_corr[slot - 1];
                        keep_idx[slot] = keep_idx[slot - 1];
                        --slot;
                    }
                    keep_corr[slot] = c;
                    keep_idx[slot] = j;
                }
                /* Stage 2: authoritative scalar judgement over kept windows. */
                for (int t = 0; t < KEEP; ++t) {
                    int64_t jj = keep_idx[t];
                    if (jj < 0) continue;
                    double num = cur[jj] - (double)m * mi * mean[jj];
                    double corr2 = num / ((double)m * si * sstd[jj]);
                    if (corr2 > 1.0) corr2 = 1.0;
                    if (corr2 < -1.0) corr2 = -1.0;
                    double sq = two_m * (1.0 - corr2);
                    if (sq < 0.0) sq = 0.0;
                    double dist = sqrt(sq);
                    if (dist < best_dist) { best_dist = dist; best_j = jj; }
                }
            } else {
                for (int64_t j = 0; j < wcount; ++j) {
                    if (!valid[j] || (j >= lo && j <= hi)) continue;
                    double num = cur[j] - (double)m * mi * mean[j];
                    double corr2 = num / ((double)m * si * sstd[j]);
                    if (corr2 > 1.0) corr2 = 1.0;
                    if (corr2 < -1.0) corr2 = -1.0;
                    double sq = two_m * (1.0 - corr2);
                    if (sq < 0.0) sq = 0.0;
                    double dist = sqrt(sq);
                    if (dist < best_dist) { best_dist = dist; best_j = j; }
                }
            }
#else
            for (int64_t j = 0; j < wcount; ++j) {
                if (!valid[j] || (j >= lo && j <= hi)) continue;
                double num = cur[j] - (double)m * mi * mean[j];
                double denom = m * si * sstd[j];
                double corr = num / denom;
                if (corr > 1.0) corr = 1.0;
                if (corr < -1.0) corr = -1.0;
                double sq = two_m * (1.0 - corr);
                if (sq < 0.0) sq = 0.0;
                double dist = sqrt(sq);
                if (dist < best_dist) {
                    best_dist = dist;
                    best_j = j;
                }
            }
#endif
        } else {
            for (int64_t j = 0; j < wcount; ++j) cur[j] = 0.0;
        }

        mp[i] = best_dist;
        mpi[i] = best_j;
        double *swap = prev; prev = cur; cur = swap;
    }

    free(prev);
    free(cur);
    free(inv_sstd);
    free(z);
    free(valid);
    free(sstd);
    free(mean);
    return 0;
}

/*
 * Naive O(wcount^2 * m) double precision reference, used only by tests.
 */
int vrmp_naive_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                       double *mp, int64_t *mpi) {
    if (n <= 0 || m <= 0 || m > n || exc < 0) return -1;
    const int64_t wcount = n - m + 1;
    const double inv_m = 1.0 / (double)m;
    double shift = 0.0;
    for (int64_t i = 0; i < n; ++i) {
        if (isfinite(x[i])) { shift = x[i]; break; }
    }
    double *z = (double *)malloc((size_t)n * sizeof(double));
    double *mean = (double *)calloc((size_t)wcount, sizeof(double));
    double *sstd = (double *)calloc((size_t)wcount, sizeof(double));
    uint8_t *valid = (uint8_t *)calloc((size_t)wcount, 1);
    if (!z || !mean || !sstd || !valid) {
        free(z); free(mean); free(sstd); free(valid); return -2;
    }
    for (int64_t i = 0; i < n; ++i) z[i] = x[i] - shift;
    for (int64_t i = 0; i < wcount; ++i) {
        double s = 0.0; int bad = 0;
        for (int64_t k = 0; k < m; ++k)
            if (!isfinite(z[i + k])) { bad = 1; break; } else s += z[i + k];
        if (bad) continue;
        double mu = s * inv_m;
        double var = 0.0;
        for (int64_t k = 0; k < m; ++k) {
            double d = z[i + k] - mu; var += d * d;
        }
        var *= inv_m;
        if (!(var > 1e-12)) continue;
        valid[i] = 1; mean[i] = mu; sstd[i] = sqrt(var);
    }
    for (int64_t i = 0; i < wcount; ++i) {
        double best = INFINITY; int64_t bj = -1;
        if (valid[i]) {
            for (int64_t j = 0; j < wcount; ++j) {
                if (!valid[j] || llabs(i - j) <= exc) continue;
                double dot = 0.0;
                for (int64_t k = 0; k < m; ++k) dot += z[i + k] * z[j + k];
                double corr = (dot - m * mean[i] * mean[j]) /
                              (m * sstd[i] * sstd[j]);
                if (corr > 1.0) corr = 1.0;
                if (corr < -1.0) corr = -1.0;
                double sq = 2.0 * m * (1.0 - corr);
                if (sq < 0.0) sq = 0.0;
                double d = sqrt(sq);
                if (d < best) { best = d; bj = j; }
            }
        }
        mp[i] = best; mpi[i] = bj;
    }
    free(z); free(valid); free(sstd); free(mean);
    return 0;
}
