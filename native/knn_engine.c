#include "knn_engine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>
#define KNN_HAVE_BLAS 1
#endif

#if defined(__ARM_NEON__)
#include <arm_neon.h>
#define KNN_HAVE_NEON 1
#endif

#define KNN_QTILE_NEON 4
#define KNN_NTILE_NEON 256
#define KNN_QB_BLAS 64
#define KNN_NB_BLAS 8192

const char *knn_version_string(void) { return "fastknn-native/1.1.0"; }

int knn_has_neon(void) {
#if defined(KNN_HAVE_NEON)
    return 1;
#else
    return 0;
#endif
}

/* ------------------------------------------------------------------ */
/* Ordering and top-K heap (root = worst kept pair)                   */
/* ------------------------------------------------------------------ */

static inline int pair_worse_ip(float sa, int32_t ia, float sb, int32_t ib) {
    if (sa != sb) return sa < sb;
    return ia > ib;
}

static inline int pair_worse_l2(float da, int32_t ia, float db, int32_t ib) {
    if (da != db) return da > db;
    return ia > ib;
}

typedef struct {
    float val;
    int32_t idx;
} knn_pair_t;

static _Thread_local int g_sort_metric = KNN_METRIC_IP;

static int pair_cmp(const void *pa, const void *pb) {
    const knn_pair_t *a = (const knn_pair_t *)pa;
    const knn_pair_t *b = (const knn_pair_t *)pb;
    if (g_sort_metric == KNN_METRIC_IP) {
        if (a->val != b->val) return a->val < b->val ? 1 : -1;
    } else {
        if (a->val != b->val) return a->val > b->val ? 1 : -1;
    }
    if (a->idx < b->idx) return -1;
    if (a->idx > b->idx) return 1;
    return 0;
}

static inline void heap_sift_down(float *hs, int32_t *hi, int k, int pos, int metric) {
    for (;;) {
        int left = pos * 2 + 1;
        int right = left + 1;
        int worst = pos;
        if (left < k) {
            int w = (metric == KNN_METRIC_IP)
                        ? pair_worse_ip(hs[left], hi[left], hs[worst], hi[worst])
                        : pair_worse_l2(hs[left], hi[left], hs[worst], hi[worst]);
            if (w) worst = left;
        }
        if (right < k) {
            int w = (metric == KNN_METRIC_IP)
                        ? pair_worse_ip(hs[right], hi[right], hs[worst], hi[worst])
                        : pair_worse_l2(hs[right], hi[right], hs[worst], hi[worst]);
            if (w) worst = right;
        }
        if (worst == pos) break;
        float tv = hs[pos]; hs[pos] = hs[worst]; hs[worst] = tv;
        int32_t ti = hi[pos]; hi[pos] = hi[worst]; hi[worst] = ti;
        pos = worst;
    }
}

static inline void heap_offer(float *hs, int32_t *hi, int k, int metric,
                              float val, int32_t idx) {
    float root_val = hs[0];
    int32_t root_idx = hi[0];
    int root_worse = (metric == KNN_METRIC_IP)
                         ? pair_worse_ip(root_val, root_idx, val, idx)
                         : pair_worse_l2(root_val, root_idx, val, idx);
    if (!root_worse) return;
    hs[0] = val;
    hi[0] = idx;
    heap_sift_down(hs, hi, k, 0, metric);
}

static void emit_ordered(int q, int k, int metric, const float *hv, const int32_t *hi,
                         int64_t *out_idx, float *out_val) {
    knn_pair_t *pairs = (knn_pair_t *)malloc((size_t)k * sizeof(knn_pair_t));
    if (!pairs) return; /* caller validated allocations; output stays unset only on OOM */
    for (int kk = 0; kk < k; ++kk) {
        pairs[kk].val = hv[kk];
        pairs[kk].idx = hi[kk];
    }
    g_sort_metric = metric;
    qsort(pairs, (size_t)k, sizeof(knn_pair_t), pair_cmp);
    int64_t *oi = out_idx + (size_t)q * k;
    float *ov = out_val ? out_val + (size_t)q * k : NULL;
    for (int kk = 0; kk < k; ++kk) {
        oi[kk] = (int64_t)pairs[kk].idx;
        if (ov) ov[kk] = pairs[kk].val;
    }
    free(pairs);
}

static float dot_generic(const float *q, const float *b, int d) {
    float acc = 0.0f;
    for (int i = 0; i < d; ++i) acc += q[i] * b[i];
    return acc;
}

static float l2sq_generic(const float *q, const float *b, int d) {
    float acc = 0.0f;
    for (int i = 0; i < d; ++i) {
        float diff = q[i] - b[i];
        acc += diff * diff;
    }
    return acc;
}

/* ------------------------------------------------------------------ */
/* NEON fused 4-query row kernel (D == 128) and cache-blocked search   */
/* ------------------------------------------------------------------ */

#if defined(KNN_HAVE_NEON)
static inline float neon_horiz4(float32x4_t x) {
    float32x2_t p = vadd_f32(vget_low_f32(x), vget_high_f32(x));
    return vget_lane_f32(vpadd_f32(p, p), 0);
}

static inline float self_sq128(const float *restrict v) {
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = vdupq_n_f32(0.0f);
    float32x4_t s2 = vdupq_n_f32(0.0f), s3 = vdupq_n_f32(0.0f);
    for (int d = 0; d < 128; d += 16) {
        float32x4_t a0 = vld1q_f32(v + d);
        float32x4_t a1 = vld1q_f32(v + d + 4);
        float32x4_t a2 = vld1q_f32(v + d + 8);
        float32x4_t a3 = vld1q_f32(v + d + 12);
        s0 = vfmaq_f32(s0, a0, a0);
        s1 = vfmaq_f32(s1, a1, a1);
        s2 = vfmaq_f32(s2, a2, a2);
        s3 = vfmaq_f32(s3, a3, a3);
    }
    return neon_horiz4(vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3)));
}

static inline void row_kernel128(const float *const qp[KNN_QTILE_NEON], int qb,
                                const float *restrict b, int metric, float out[KNN_QTILE_NEON]) {
    if (metric == KNN_METRIC_IP) {
        float32x4_t s00 = vdupq_n_f32(0.0f), s01 = vdupq_n_f32(0.0f);
        float32x4_t s02 = vdupq_n_f32(0.0f), s03 = vdupq_n_f32(0.0f);
        float32x4_t s10 = vdupq_n_f32(0.0f), s11 = vdupq_n_f32(0.0f);
        float32x4_t s12 = vdupq_n_f32(0.0f), s13 = vdupq_n_f32(0.0f);
        float32x4_t s20 = vdupq_n_f32(0.0f), s21 = vdupq_n_f32(0.0f);
        float32x4_t s22 = vdupq_n_f32(0.0f), s23 = vdupq_n_f32(0.0f);
        float32x4_t s30 = vdupq_n_f32(0.0f), s31 = vdupq_n_f32(0.0f);
        float32x4_t s32 = vdupq_n_f32(0.0f), s33 = vdupq_n_f32(0.0f);
        for (int d = 0; d < 128; d += 16) {
            float32x4_t b0 = vld1q_f32(b + d);
            float32x4_t b1 = vld1q_f32(b + d + 4);
            float32x4_t b2 = vld1q_f32(b + d + 8);
            float32x4_t b3 = vld1q_f32(b + d + 12);
            float32x4_t a;
            a = vld1q_f32(qp[0] + d);      s00 = vfmaq_f32(s00, a, b0);
            a = vld1q_f32(qp[0] + d + 4);  s01 = vfmaq_f32(s01, a, b1);
            a = vld1q_f32(qp[0] + d + 8);  s02 = vfmaq_f32(s02, a, b2);
            a = vld1q_f32(qp[0] + d + 12); s03 = vfmaq_f32(s03, a, b3);
            if (qb > 1) {
                a = vld1q_f32(qp[1] + d);      s10 = vfmaq_f32(s10, a, b0);
                a = vld1q_f32(qp[1] + d + 4);  s11 = vfmaq_f32(s11, a, b1);
                a = vld1q_f32(qp[1] + d + 8);  s12 = vfmaq_f32(s12, a, b2);
                a = vld1q_f32(qp[1] + d + 12); s13 = vfmaq_f32(s13, a, b3);
            }
            if (qb > 2) {
                a = vld1q_f32(qp[2] + d);      s20 = vfmaq_f32(s20, a, b0);
                a = vld1q_f32(qp[2] + d + 4);  s21 = vfmaq_f32(s21, a, b1);
                a = vld1q_f32(qp[2] + d + 8);  s22 = vfmaq_f32(s22, a, b2);
                a = vld1q_f32(qp[2] + d + 12); s23 = vfmaq_f32(s23, a, b3);
            }
            if (qb > 3) {
                a = vld1q_f32(qp[3] + d);      s30 = vfmaq_f32(s30, a, b0);
                a = vld1q_f32(qp[3] + d + 4);  s31 = vfmaq_f32(s31, a, b1);
                a = vld1q_f32(qp[3] + d + 8);  s32 = vfmaq_f32(s32, a, b2);
                a = vld1q_f32(qp[3] + d + 12); s33 = vfmaq_f32(s33, a, b3);
            }
        }
        out[0] = neon_horiz4(vaddq_f32(vaddq_f32(s00, s01), vaddq_f32(s02, s03)));
        if (qb > 1)
            out[1] = neon_horiz4(vaddq_f32(vaddq_f32(s10, s11), vaddq_f32(s12, s13)));
        if (qb > 2)
            out[2] = neon_horiz4(vaddq_f32(vaddq_f32(s20, s21), vaddq_f32(s22, s23)));
        if (qb > 3)
            out[3] = neon_horiz4(vaddq_f32(vaddq_f32(s30, s31), vaddq_f32(s32, s33)));
    } else {
        float32x4_t s00 = vdupq_n_f32(0.0f), s01 = vdupq_n_f32(0.0f);
        float32x4_t s02 = vdupq_n_f32(0.0f), s03 = vdupq_n_f32(0.0f);
        float32x4_t s10 = vdupq_n_f32(0.0f), s11 = vdupq_n_f32(0.0f);
        float32x4_t s12 = vdupq_n_f32(0.0f), s13 = vdupq_n_f32(0.0f);
        float32x4_t s20 = vdupq_n_f32(0.0f), s21 = vdupq_n_f32(0.0f);
        float32x4_t s22 = vdupq_n_f32(0.0f), s23 = vdupq_n_f32(0.0f);
        float32x4_t s30 = vdupq_n_f32(0.0f), s31 = vdupq_n_f32(0.0f);
        float32x4_t s32 = vdupq_n_f32(0.0f), s33 = vdupq_n_f32(0.0f);
        for (int d = 0; d < 128; d += 16) {
            float32x4_t b0 = vld1q_f32(b + d);
            float32x4_t b1 = vld1q_f32(b + d + 4);
            float32x4_t b2 = vld1q_f32(b + d + 8);
            float32x4_t b3 = vld1q_f32(b + d + 12);
            float32x4_t a, df;
            a = vld1q_f32(qp[0] + d);      df = vsubq_f32(a, b0); s00 = vfmaq_f32(s00, df, df);
            a = vld1q_f32(qp[0] + d + 4);  df = vsubq_f32(a, b1); s01 = vfmaq_f32(s01, df, df);
            a = vld1q_f32(qp[0] + d + 8);  df = vsubq_f32(a, b2); s02 = vfmaq_f32(s02, df, df);
            a = vld1q_f32(qp[0] + d + 12); df = vsubq_f32(a, b3); s03 = vfmaq_f32(s03, df, df);
            if (qb > 1) {
                a = vld1q_f32(qp[1] + d);      df = vsubq_f32(a, b0); s10 = vfmaq_f32(s10, df, df);
                a = vld1q_f32(qp[1] + d + 4);  df = vsubq_f32(a, b1); s11 = vfmaq_f32(s11, df, df);
                a = vld1q_f32(qp[1] + d + 8);  df = vsubq_f32(a, b2); s12 = vfmaq_f32(s12, df, df);
                a = vld1q_f32(qp[1] + d + 12); df = vsubq_f32(a, b3); s13 = vfmaq_f32(s13, df, df);
            }
            if (qb > 2) {
                a = vld1q_f32(qp[2] + d);      df = vsubq_f32(a, b0); s20 = vfmaq_f32(s20, df, df);
                a = vld1q_f32(qp[2] + d + 4);  df = vsubq_f32(a, b1); s21 = vfmaq_f32(s21, df, df);
                a = vld1q_f32(qp[2] + d + 8);  df = vsubq_f32(a, b2); s22 = vfmaq_f32(s22, df, df);
                a = vld1q_f32(qp[2] + d + 12); df = vsubq_f32(a, b3); s23 = vfmaq_f32(s23, df, df);
            }
            if (qb > 3) {
                a = vld1q_f32(qp[3] + d);      df = vsubq_f32(a, b0); s30 = vfmaq_f32(s30, df, df);
                a = vld1q_f32(qp[3] + d + 4);  df = vsubq_f32(a, b1); s31 = vfmaq_f32(s31, df, df);
                a = vld1q_f32(qp[3] + d + 8);  df = vsubq_f32(a, b2); s32 = vfmaq_f32(s32, df, df);
                a = vld1q_f32(qp[3] + d + 12); df = vsubq_f32(a, b3); s33 = vfmaq_f32(s33, df, df);
            }
        }
        out[0] = neon_horiz4(vaddq_f32(vaddq_f32(s00, s01), vaddq_f32(s02, s03)));
        if (qb > 1)
            out[1] = neon_horiz4(vaddq_f32(vaddq_f32(s10, s11), vaddq_f32(s12, s13)));
        if (qb > 2)
            out[2] = neon_horiz4(vaddq_f32(vaddq_f32(s20, s21), vaddq_f32(s22, s23)));
        if (qb > 3)
            out[3] = neon_horiz4(vaddq_f32(vaddq_f32(s30, s31), vaddq_f32(s32, s33)));
    }
}
#endif

static inline float self_sq_f32(const float *v, int d) {
#if defined(KNN_HAVE_NEON)
    if (d == 128) return self_sq128(v);
#endif
    return dot_generic(v, v, d);
}

static int search_neon(const float *base, int n, int d, const float *query, int m, int k,
                       int metric, int64_t *out_idx, float *out_val) {
    const size_t qk = (size_t)m * (size_t)k;
    float *heap_val = (float *)malloc(qk * sizeof(float));
    int32_t *heap_idx = (int32_t *)malloc(qk * sizeof(int32_t));
    if (!heap_val || !heap_idx) { free(heap_val); free(heap_idx); return KNN_ERR_NOMEM; }
    const float worst_val = (metric == KNN_METRIC_IP) ? -INFINITY : INFINITY;
    for (size_t i = 0; i < qk; ++i) { heap_val[i] = worst_val; heap_idx[i] = -1; }

    static const float zero_vec[128] = {0};
    const int fast128 = (d == 128);

    for (int n0 = 0; n0 < n; n0 += KNN_NTILE_NEON) {
        int nb = n - n0;
        if (nb > KNN_NTILE_NEON) nb = KNN_NTILE_NEON;
        for (int q0 = 0; q0 < m; q0 += KNN_QTILE_NEON) {
            int qb = m - q0;
            if (qb > KNN_QTILE_NEON) qb = KNN_QTILE_NEON;
            if (fast128
#if !defined(KNN_HAVE_NEON)
                && 0
#endif
            ) {
#if defined(KNN_HAVE_NEON)
                const float *qp[KNN_QTILE_NEON];
                for (int qq = 0; qq < KNN_QTILE_NEON; ++qq)
                    qp[qq] = (qq < qb) ? query + (size_t)(q0 + qq) * d : zero_vec;
                float scores[KNN_QTILE_NEON];
                for (int nn = 0; nn < nb; ++nn) {
                    int32_t bidx = (int32_t)(n0 + nn);
                    const float *bp = base + (size_t)bidx * d;
                    row_kernel128(qp, qb, bp, metric, scores);
                    for (int qq = 0; qq < qb; ++qq) {
                        heap_offer(heap_val + (size_t)(q0 + qq) * k,
                                    heap_idx + (size_t)(q0 + qq) * k, k, metric,
                                    scores[qq], bidx);
                    }
                }
#endif
            } else {
                for (int nn = 0; nn < nb; ++nn) {
                    int32_t bidx = (int32_t)(n0 + nn);
                    const float *bp = base + (size_t)bidx * d;
                    for (int qq = 0; qq < qb; ++qq) {
                        int qidx = q0 + qq;
                        const float *qp = query + (size_t)qidx * d;
                        float s = (metric == KNN_METRIC_IP) ? dot_generic(qp, bp, d)
                                                           : l2sq_generic(qp, bp, d);
                        heap_offer(heap_val + (size_t)qidx * k,
                                   heap_idx + (size_t)qidx * k, k, metric, s, bidx);
                    }
                }
            }
        }
    }

    for (int q = 0; q < m; ++q)
        emit_ordered(q, k, metric, heap_val + (size_t)q * k, heap_idx + (size_t)q * k,
                     out_idx, out_val);
    free(heap_val);
    free(heap_idx);
    return KNN_OK;
}

/* ------------------------------------------------------------------ */
/* Accelerate/BLAS tile backend: GEMM-scored tiles fused with top-K   */
/* ------------------------------------------------------------------ */

#if defined(KNN_HAVE_BLAS)
static int search_blas(const float *base, int n, int d, const float *query, int m, int k,
                       int metric, int64_t *out_idx, float *out_val) {
    const int qbmax = KNN_QB_BLAS;
    float *tile = (float *)malloc((size_t)qbmax * KNN_NB_BLAS * sizeof(float));
    float *hv = (float *)malloc((size_t)qbmax * k * sizeof(float));
    int32_t *hi = (int32_t *)malloc((size_t)qbmax * k * sizeof(int32_t));
    float *bnorm = NULL;
    float *qnorm = (float *)malloc((size_t)qbmax * sizeof(float));
    if (!tile || !hv || !hi || !qnorm) {
        free(tile); free(hv); free(hi); free(qnorm);
        return KNN_ERR_NOMEM;
    }

    if (metric == KNN_METRIC_L2) {
        bnorm = (float *)malloc((size_t)n * sizeof(float));
        if (!bnorm) { free(tile); free(hv); free(hi); free(qnorm); return KNN_ERR_NOMEM; }
        for (int i = 0; i < n; ++i) bnorm[i] = self_sq_f32(base + (size_t)i * d, d);
    }

    const float worst_val = (metric == KNN_METRIC_IP) ? -INFINITY : INFINITY;

    for (int q0 = 0; q0 < m; q0 += qbmax) {
        int qb = m - q0;
        if (qb > qbmax) qb = qbmax;
        for (int qq = 0; qq < qb * k; ++qq) { hv[qq] = worst_val; hi[qq] = -1; }

        if (metric == KNN_METRIC_L2) {
            for (int qq = 0; qq < qb; ++qq)
                qnorm[qq] = self_sq_f32(query + (size_t)(q0 + qq) * d, d);
        }

        for (int n0 = 0; n0 < n; n0 += KNN_NB_BLAS) {
            int nb = n - n0;
            if (nb > KNN_NB_BLAS) nb = KNN_NB_BLAS;

            /* tile[qq*nb+nn] = sum_d query[q0+qq,d] * base[n0+nn,d] */
            cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                        qb, nb, d, 1.0f,
                        query + (size_t)q0 * d, d,
                        base + (size_t)n0 * d, d,
                        0.0f, tile, nb);

            if (metric == KNN_METRIC_L2) {
                for (int qq = 0; qq < qb; ++qq) {
                    float qn = qnorm[qq];
                    float *row = tile + (size_t)qq * nb;
                    for (int nn = 0; nn < nb; ++nn) {
                        float bn = bnorm[n0 + nn];
                        float ip = row[nn];
                        row[nn] = (qn + bn) - 2.0f * ip;
                    }
                }
            }

            for (int qq = 0; qq < qb; ++qq) {
                float *hvq = hv + (size_t)qq * k;
                int32_t *hiq = hi + (size_t)qq * k;
                const float *row = tile + (size_t)qq * nb;
                for (int nn = 0; nn < nb; ++nn)
                    heap_offer(hvq, hiq, k, metric, row[nn], (int32_t)(n0 + nn));
            }
        }

        for (int qq = 0; qq < qb; ++qq)
            emit_ordered(q0 + qq, k, metric, hv + (size_t)qq * k, hi + (size_t)qq * k,
                         out_idx, out_val);
    }

    free(tile);
    free(hv);
    free(hi);
    free(qnorm);
    free(bnorm);
    return KNN_OK;
}
#endif /* KNN_HAVE_BLAS */

/* ------------------------------------------------------------------ */
/* Public entry                                                        */
/* ------------------------------------------------------------------ */

int knn_batch_search_f32(const float *base, int n, int d,
                         const float *query, int m, int k, int metric,
                         int64_t *out_idx, float *out_val) {
    if (!base || !query || !out_idx) return KNN_ERR_ARGS;
    if (n <= 0 || d <= 0 || m < 0 || k <= 0) return KNN_ERR_ARGS;
    if (metric != KNN_METRIC_IP && metric != KNN_METRIC_L2) return KNN_ERR_ARGS;
    if (k > n) k = n;
    if (m == 0) return KNN_OK;

    const char *backend = getenv("FASTKNN_BACKEND");
    int use_blas = 1;
    if (backend && backend[0] != '\0') {
        if (strcmp(backend, "neon") == 0 || strcmp(backend, "simd") == 0) use_blas = 0;
        else if (strcmp(backend, "blas") == 0 || strcmp(backend, "accel") == 0) use_blas = 1;
    }

#if defined(KNN_HAVE_BLAS)
    if (use_blas) {
        int rc = search_blas(base, n, d, query, m, k, metric, out_idx, out_val);
        if (rc == KNN_OK) return KNN_OK;
        /* OOM or unexpected failure: fall back to the memory-light generic path */
    }
#endif
    return search_neon(base, n, d, query, m, k, metric, out_idx, out_val);
}
