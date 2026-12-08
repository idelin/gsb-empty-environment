/*
 * Standalone verification + benchmark driver for the mc_dtw C kernel.
 * Compiled directly against native/dtw_core.c (no Python required):
 *
 *   clang -O3 -std=c11 -Wall -Wextra -I native \
 *       tools/c_core_check.c native/dtw_core.c -o "$TMPDIR/c_core_check" -lm
 *   "$TMPDIR/c_core_check" selftest
 *   "$TMPDIR/c_core_check" bench [window] [cutoff] [N]
 *
 * The selftest compares the banded rolling kernel against an independent
 * full-matrix reference implementing the same contract.
 */
#include "dtw_core.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>

/* ---------------- deterministic PRNG ---------------- */

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

static uint64_t rng_u64(void) {
    uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double rng_unit(void) {
    return (double)(rng_u64() >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_range(double lo, double hi) {
    return lo + (hi - lo) * rng_unit();
}

/* ---------------- independent full-matrix oracle ---------------- */

/*
 * Full (na+1) x (nb+1) DP with explicit band masking. Mirrors the
 * contract in mc_dtw/reference.py but is written independently with
 * flat full-row indexing.
 */
static int oracle_pair(const double *a, const double *b, int na, int nb,
                       int C, int w, double cutoff,
                       double *out_cost, int *out_trunc,
                       int *out_pi, int *out_pj, int *out_len) {
    if (na <= 0 || nb <= 0) return MC_DTW_ERR_ZERO_LENGTH;
    if (C <= 0) return MC_DTW_ERR_CHANNELS;
    int gap = abs(na - nb);
    if (w < 0 || w < gap) return MC_DTW_ERR_WINDOW_UNREACHABLE;

    int W = nb + 1;
    size_t cells = (size_t)(na + 1) * (nb + 1);
    double *D = (double *)malloc(cells * sizeof(double));
    unsigned char *code = (unsigned char *)malloc(cells);
    if (!D || !code) {
        free(D);
        free(code);
        return MC_DTW_ERR_NOMEM;
    }
    for (size_t k = 0; k < cells; ++k) {
        D[k] = INFINITY;
        code[k] = 255;
    }
    D[0] = 0.0; /* D[0][0] */

    int truncated = 0;
    for (int i = 1; i <= na; ++i) {
        int jlo = i - w;
        if (jlo < 1) jlo = 1;
        int jhi = i + w;
        if (jhi > nb) jhi = nb;
        int row_finite = 0, row_nan = 0;
        for (int j = jlo; j <= jhi; ++j) {
            double d = 0.0;
            const double *af = a + (size_t)(i - 1) * C;
            const double *bf = b + (size_t)(j - 1) * C;
            for (int c = 0; c < C; ++c) {
                d += fabs((double)af[c] - (double)bf[c]);
            }
            double diag = D[(size_t)(i - 1) * W + (j - 1)];
            double up = D[(size_t)(i - 1) * W + j];
            double left = D[(size_t)i * W + (j - 1)];
            double best = diag;
            unsigned char pc = 0;
            if (up < best) { best = up; pc = 1; }
            if (left < best) { best = left; pc = 2; }
            double v = d + best;
            code[(size_t)i * W + j] = pc;
            double stored = v;
            if (!isnan(v) && v > cutoff) stored = INFINITY;
            D[(size_t)i * W + j] = stored;
            if (isnan(stored)) row_nan = 1;
            else if (!isinf(stored)) row_finite = 1;
        }
        if (!row_finite && !row_nan) {
            truncated = 1;
            break;
        }
    }
    double cost = D[(size_t)na * W + nb];
    if (truncated || (isinf(cost) && !isnan(cost) && cutoff != INFINITY)) {
        truncated = 1;
        cost = INFINITY;
    }
    *out_cost = cost;
    *out_trunc = truncated;
    *out_len = 0;
    if (!truncated && !isnan(cost)) {
        int pi = na, pj = nb, len = 0;
        while (pi >= 1 && pj >= 1) {
            out_pi[len] = pi - 1;
            out_pj[len] = pj - 1;
            ++len;
            unsigned char pc = code[(size_t)pi * W + pj];
            if (pc == 0) { --pi; --pj; }
            else if (pc == 1) { --pi; }
            else { --pj; }
        }
        for (int k = 0; k < len / 2; ++k) {
            int ti = out_pi[k]; out_pi[k] = out_pi[len - 1 - k];
            out_pi[len - 1 - k] = ti;
            int tj = out_pj[k]; out_pj[k] = out_pj[len - 1 - k];
            out_pj[len - 1 - k] = tj;
        }
        *out_len = len;
    }
    free(D);
    free(code);
    return MC_DTW_OK;
}

/* ---------------- helpers ---------------- */

static int path_equal(const int *pi1, const int *pj1, int l1,
                      const int *pi2, const int *pj2, int l2) {
    if (l1 != l2) return 0;
    for (int k = 0; k < l1; ++k) {
        if (pi1[k] != pi2[k] || pj1[k] != pj2[k]) return 0;
    }
    return 1;
}

static int cost_match(double x, double y) {
    if (isnan(x) && isnan(y)) return 1;
    if (isnan(x) || isnan(y)) return 0;
    if (isinf(x) || isinf(y)) return x == y;
    double scale = fmax(1.0, fmax(fabs(x), fabs(y)));
    return fabs(x - y) <= 1e-12 * scale;
}

static int failures = 0;

static void check_case(const double *a, const double *b, int na, int nb,
                        int C, int w, double cutoff, const char *label) {
    int cap = na + nb + 4;
    int *ki = (int *)malloc(cap * sizeof(int));
    int *kj = (int *)malloc(cap * sizeof(int));
    int *oi = (int *)malloc(cap * sizeof(int));
    int *oj = (int *)malloc(cap * sizeof(int));
    int klen = -1, kt = -1, olen = -1, ot = -1;
    double kcost = 123456.0, ocost = 123456.0;
    int krc = mcdtw_pair_f64(a, b, na, nb, C, w, cutoff, 1,
                             ki, kj, cap, &klen, &kt, &kcost);
    int orc = oracle_pair(a, b, na, nb, C, w, cutoff,
                          &ocost, &ot, oi, oj, &olen);
    if (krc != orc) {
        printf("FAIL[%s] rc kernel=%d oracle=%d (na=%d nb=%d C=%d w=%d "
               "cutoff=%g)\n", label, krc, orc, na, nb, C, w, cutoff);
        ++failures;
    } else if (krc == MC_DTW_OK) {
        if (kt != ot || !cost_match(kcost, ocost) ||
            !path_equal(ki, kj, klen, oi, oj, olen)) {
            printf("FAIL[%s] mismatch cost k=%.17g o=%.17g trunc k=%d o=%d "
                   "len k=%d o=%d (na=%d nb=%d C=%d w=%d cutoff=%g)\n",
                   label, kcost, ocost, kt, ot, klen, olen, na, nb, C, w,
                   cutoff);
            if (klen != olen) {
                printf("  kpath:");
                for (int k = 0; k < klen && k < 24; ++k)
                    printf(" (%d,%d)", ki[k], kj[k]);
                printf("\n  opath:");
                for (int k = 0; k < olen && k < 24; ++k)
                    printf(" (%d,%d)", oi[k], oj[k]);
                printf("\n");
            }
            ++failures;
        }
    }
    free(ki); free(kj); free(oi); free(oj);
}

/* ---------------- selftest ---------------- */

static int run_selftest(void) {
    rng_state = 0x1234abcd5678ef01ULL;

    /* Hand-built fixtures. */
    {
        double a[] = {3.0};
        double b[] = {5.0};
        int pi[8], pj[8], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 1, 1, 1, 0, INFINITY, 1,
                                pi, pj, 8, &len, &tr, &cost);
        if (rc != 0 || cost != 2.0 || len != 1 || pi[0] != 0 || pj[0] != 0) {
            printf("FAIL hand 1x1: rc=%d cost=%g len=%d\n", rc, cost, len);
            ++failures;
        }
    }
    {
        double a[] = {0.0, 0.0, 0.0, 0.0};
        double b[] = {0.0, 0.0, 0.0, 0.0};
        int pi[16], pj[16], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 4, 4, 1, 2, INFINITY, 1,
                                pi, pj, 16, &len, &tr, &cost);
        int ok = (rc == 0 && cost == 0.0 && len == 4);
        for (int k = 0; k < 4 && ok; ++k)
            if (pi[k] != k || pj[k] != k) ok = 0;
        if (!ok) {
            printf("FAIL tie diagonal: rc=%d cost=%g len=%d\n", rc, cost, len);
            ++failures;
        }
    }
    {
        double a[] = {1.0, 2.0};
        double b[] = {1.0, 2.0};
        int pi[16], pj[16], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 2, 2, 1, 0, INFINITY, 1,
                                pi, pj, 16, &len, &tr, &cost);
        if (rc != 0 || cost != 0.0 || len != 2 || pi[0] != 0 || pj[0] != 0 ||
            pi[1] != 1 || pj[1] != 1) {
            printf("FAIL exact self: rc=%d cost=%g len=%d\n", rc, cost, len);
            ++failures;
        }
    }
    {
        double a[] = {1.0, 2.0, 3.0, 4.0, 5.0};
        double b[] = {1.0, 2.0};
        int rc;
        rc = mcdtw_pair_f64(a, b, 5, 2, 1, 2, INFINITY, 0, NULL, NULL, 0,
                            &(int){0}, &(int){0}, &(double){0.0});
        if (rc != MC_DTW_ERR_WINDOW_UNREACHABLE) {
            printf("FAIL window reachability w=2 gap=3: rc=%d\n", rc);
            ++failures;
        }
        rc = mcdtw_pair_f64(a, b, 5, 2, 1, 3, INFINITY, 0, NULL, NULL, 0,
                            &(int){0}, &(int){0}, &(double){0.0});
        if (rc != MC_DTW_OK) {
            printf("FAIL window reachability w=3: rc=%d\n", rc);
            ++failures;
        }
        rc = mcdtw_pair_f64(a, b, 0, 2, 1, 9, INFINITY, 0, NULL, NULL, 0,
                            &(int){0}, &(int){0}, &(double){0.0});
        if (rc != MC_DTW_ERR_ZERO_LENGTH) {
            printf("FAIL zero length: rc=%d\n", rc);
            ++failures;
        }
    }
    {
        /* NaN propagation: NaN frame distance must surface as NaN cost
         * under the ordered-pick contract for this constructed case. */
        double a[] = {NAN, 1.0};
        double b[] = {0.0, 1.0};
        int pi[16], pj[16], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 2, 2, 1, 5, INFINITY, 1,
                                pi, pj, 16, &len, &tr, &cost);
        if (rc != 0 || !isnan(cost)) {
            printf("FAIL nan propagation: rc=%d cost=%g\n", rc, cost);
            ++failures;
        }
    }
    {
        double a[] = {INFINITY, 1.0};
        double b[] = {0.0, 1.0};
        int pi[16], pj[16], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 2, 2, 1, 5, INFINITY, 1,
                                pi, pj, 16, &len, &tr, &cost);
        if (rc != 0 || !isinf(cost) || isnan(cost)) {
            printf("FAIL inf propagation: rc=%d cost=%g\n", rc, cost);
            ++failures;
        }
    }
    {
        /* cutoff truncation: large per-frame distances, tiny cutoff. */
        double a[] = {100.0, 100.0, 100.0};
        double b[] = {0.0, 0.0, 0.0};
        int pi[16], pj[16], len = 0, tr = 0;
        double cost = 0;
        int rc = mcdtw_pair_f64(a, b, 3, 3, 1, 5, 10.0, 1,
                                pi, pj, 16, &len, &tr, &cost);
        if (rc != 0 || tr != 1 || !isinf(cost)) {
            printf("FAIL cutoff truncation: rc=%d tr=%d cost=%g\n", rc, tr,
                   cost);
            ++failures;
        }
    }

    /* Randomized differential testing. */
    for (int trial = 0; trial < 6000; ++trial) {
        int C = 1 + (int)(rng_unit() * 4.0);
        int na = 1 + (int)(rng_unit() * 22.0);
        int nb = 1 + (int)(rng_unit() * 22.0);
        int wmode = (int)(rng_unit() * 4.0);
        int w;
        if (wmode == 0) w = 0;
        else if (wmode == 1) w = abs(na - nb);
        else if (wmode == 2) w = 1 + (int)(rng_unit() * 12.0);
        else w = (int)(rng_unit() * (fmax(na, nb) + 2));
        double cutoff;
        int cmode = (int)(rng_unit() * 5.0);
        if (cmode == 0) cutoff = INFINITY;
        else if (cmode == 1) cutoff = 0.0;
        else if (cmode == 2) cutoff = rng_range(0.0, 8.0);
        else if (cmode == 3) cutoff = rng_range(0.0, 60.0);
        else cutoff = rng_range(0.0, 400.0);

        double *a = (double *)malloc((size_t)na * C * sizeof(double));
        double *b = (double *)malloc((size_t)nb * C * sizeof(double));
        for (int k = 0; k < na * C; ++k) {
            int kind = (int)(rng_unit() * 10.0);
            if (kind == 0) a[k] = NAN;
            else if (kind == 1) a[k] = (rng_unit() < 0.5 ? INFINITY : -INFINITY);
            else if (kind == 2) a[k] = (double)((int)(rng_unit() * 21.0) - 10);
            else a[k] = rng_range(-5.0, 5.0);
        }
        for (int k = 0; k < nb * C; ++k) {
            int kind = (int)(rng_unit() * 10.0);
            if (kind == 0) b[k] = NAN;
            else if (kind == 1) b[k] = (rng_unit() < 0.5 ? INFINITY : -INFINITY);
            else if (kind == 2) b[k] = (double)((int)(rng_unit() * 21.0) - 10);
            else b[k] = rng_range(-5.0, 5.0);
        }
        char label[64];
        snprintf(label, sizeof(label), "rand#%d", trial);
        check_case(a, b, na, nb, C, w, cutoff, label);
        free(a);
        free(b);
        if (failures > 20) {
            printf("too many failures, stopping early\n");
            break;
        }
    }

    /* float32 instantiation smoke + parity against f64-promoted oracle. */
    for (int trial = 0; trial < 500; ++trial) {
        int C = 1 + (int)(rng_unit() * 4.0);
        int na = 1 + (int)(rng_unit() * 16.0);
        int nb = 1 + (int)(rng_unit() * 16.0);
        int w = abs(na - nb) + (int)(rng_unit() * (fmax(na, nb) + 1));
        float *af = (float *)malloc((size_t)na * C * sizeof(float));
        float *bf = (float *)malloc((size_t)nb * C * sizeof(float));
        double *ad = (double *)malloc((size_t)na * C * sizeof(double));
        double *bd = (double *)malloc((size_t)nb * C * sizeof(double));
        for (int k = 0; k < na * C; ++k) { af[k] = (float)rng_range(-3, 3); ad[k] = (double)af[k]; }
        for (int k = 0; k < nb * C; ++k) { bf[k] = (float)rng_range(-3, 3); bd[k] = (double)bf[k]; }
        int pi[64], pj[64], len = 0, tr = 0;
        double c32 = 0, c64 = 0;
        int r32 = mcdtw_pair_f32(af, bf, na, nb, C, w, INFINITY, 1,
                                  pi, pj, 64, &len, &tr, &c32);
        int cap = na + nb + 4;
        int *oi = (int *)malloc(cap * sizeof(int));
        int *oj = (int *)malloc(cap * sizeof(int));
        int olen = 0, ot = 0;
        int r64 = oracle_pair(ad, bd, na, nb, C, w, INFINITY,
                               &c64, &ot, oi, oj, &olen);
        if (r32 != r64) {
            printf("FAIL f32#%d rc mismatch %d/%d\n", trial, r32, r64);
            ++failures;
        } else if (r32 == MC_DTW_OK &&
                   (!cost_match(c32, c64) ||
                    !path_equal(pi, pj, len, oi, oj, olen))) {
            printf("FAIL f32#%d rc=%d/%d cost %.12g vs %.12g len %d/%d\n",
                   trial, r32, r64, c32, c64, len, olen);
            ++failures;
        }
        free(af); free(bf); free(ad); free(bd); free(oi); free(oj);
    }

    if (failures == 0) {
        printf("SELFTEST OK: all kernel/oracle comparisons passed\n");
        return 0;
    }
    printf("SELFTEST FAILED: %d failure(s)\n", failures);
    return 1;
}

/* ---------------- benchmark workload (mirrors benchmark.py) ---------------- */

typedef struct {
    double *data;
    int T;
} Seq;

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int run_bench(int argc, char **argv) {
    int w = argc > 2 ? atoi(argv[2]) : 64;
    double cutoff = argc > 3 ? atof(argv[3]) : INFINITY;
    int N = argc > 4 ? atoi(argv[4]) : 500;
    const int C = 16;
    rng_state = 0x5151deadbeef0001ULL;

    Seq *seqs = (Seq *)calloc((size_t)N, sizeof(Seq));
    for (int i = 0; i < N; ++i) {
        int T = 770 + (int)(rng_unit() * 61.0); /* 770..830, mean ~800 */
        int k = i % 8;
        double jitter = rng_range(-0.15, 0.15);
        seqs[i].T = T;
        seqs[i].data = (double *)malloc((size_t)T * C * sizeof(double));
        for (int t = 0; t < T; ++t) {
            double u = (double)t / (double)T;
            for (int c = 0; c < C; ++c) {
                double phase = 0.6 * k + 0.35 * c + jitter;
                double v = (0.55 + 0.05 * c) *
                               cos(2.0 * M_PI * u * (1.5 + 0.25 * k) + phase) +
                           (0.25 + 0.02 * c) *
                               sin(2.0 * M_PI * u * (0.7 + 0.10 * k) +
                                   0.2 * c);
                v += rng_range(-0.15, 0.15);
                seqs[i].data[(size_t)t * C + c] = v;
            }
        }
    }

    long long pairs = (long long)N * (N - 1) / 2;
    double t0 = now_seconds();
    double checksum = 0.0;
    long truncated_count = 0;
    double cost_min = INFINITY, cost_max = -INFINITY, cost_sum = 0.0;
    for (int i = 0; i < N; ++i) {
        for (int j = i + 1; j < N; ++j) {
            int tr = 0, plen = 0;
            double cost = 0.0;
            int rc = mcdtw_pair_f64(seqs[i].data, seqs[j].data,
                                    seqs[i].T, seqs[j].T, C, w, cutoff, 0,
                                    NULL, NULL, 0, &plen, &tr, &cost);
            if (rc != MC_DTW_OK) {
                printf("bench kernel error rc=%d pair %d,%d: %s\n", rc, i, j,
                       mcdtw_strerror(rc));
                return 2;
            }
            checksum += cost;
            cost_sum += cost;
            if (tr) ++truncated_count;
            if (isfinite(cost)) {
                if (cost < cost_min) cost_min = cost;
                if (cost > cost_max) cost_max = cost;
            }
        }
    }
    double elapsed = now_seconds() - t0;
    printf("BENCH N=%d C=%d w=%d cutoff=%g pairs=%lld\n", N, C, w, cutoff,
           pairs);
    printf("elapsed=%.3f s  throughput=%.0f pairs/s (%.2f ms/pair)\n",
           elapsed, pairs / elapsed, 1000.0 * elapsed / pairs);
    printf("truncated=%ld (%.1f%%)  cost min=%.1f max=%.1f mean=%.1f\n",
           (long)truncated_count, 100.0 * (double)truncated_count /
               (double)pairs,
           cost_min, cost_max, cost_sum / (double)pairs);
    printf("checksum=%.6f\n", checksum);
    for (int i = 0; i < N; ++i) free(seqs[i].data);
    free(seqs);
    return 0;
}

/* ---------------- threaded benchmark (mirrors extension batch) ---------------- */

typedef struct {
    const Seq *seqs;
    int N, C, w;
    double cutoff;
    int tid, nthreads;
    double checksum;
    long long truncated_count;
    int error_rc;
} bench_worker_t;

static void *bench_worker(void *arg) {
    bench_worker_t *wk = (bench_worker_t *)arg;
    wk->checksum = 0.0;
    wk->truncated_count = 0;
    wk->error_rc = 0;
    for (int i = wk->tid; i < wk->N; i += wk->nthreads) {
        for (int j = i; j < wk->N; ++j) {
            int tr = 0, plen = 0;
            double cost = 0.0;
            int rc = mcdtw_pair_f64(wk->seqs[i].data, wk->seqs[j].data,
                                    wk->seqs[i].T, wk->seqs[j].T, wk->C,
                                    wk->w, wk->cutoff, 0, NULL, NULL, 0,
                                    &plen, &tr, &cost);
            if (rc != MC_DTW_OK) {
                wk->error_rc = rc;
                return NULL;
            }
            wk->checksum += cost;
            if (tr) ++wk->truncated_count;
        }
    }
    return NULL;
}

static int run_bench_parallel(int argc, char **argv) {
    int w = argc > 2 ? atoi(argv[2]) : 64;
    double cutoff = argc > 3 ? atof(argv[3]) : INFINITY;
    int N = argc > 4 ? atoi(argv[4]) : 500;
    int nthreads = argc > 5 ? atoi(argv[5]) : (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (nthreads < 1) nthreads = 1;
    if (nthreads > 16) nthreads = 16;
    const int C = 16;
    rng_state = 0x5151deadbeef0001ULL;

    Seq *seqs = (Seq *)calloc((size_t)N, sizeof(Seq));
    for (int i = 0; i < N; ++i) {
        int T = 770 + (int)(rng_unit() * 61.0);
        int k = i % 8;
        double jitter = rng_range(-0.15, 0.15);
        seqs[i].T = T;
        seqs[i].data = (double *)malloc((size_t)T * C * sizeof(double));
        for (int t = 0; t < T; ++t) {
            double u = (double)t / (double)T;
            for (int c = 0; c < C; ++c) {
                double phase = 0.6 * k + 0.35 * c + jitter;
                double v = (0.55 + 0.05 * c) *
                               cos(2.0 * M_PI * u * (1.5 + 0.25 * k) + phase) +
                           (0.25 + 0.02 * c) *
                               sin(2.0 * M_PI * u * (0.7 + 0.10 * k) +
                                   0.2 * c);
                v += rng_range(-0.15, 0.15);
                seqs[i].data[(size_t)t * C + c] = v;
            }
        }
    }

    long long pairs = (long long)N * (N + 1) / 2; /* incl. diagonal */
    pthread_t *threads = (pthread_t *)malloc((size_t)nthreads * sizeof(pthread_t));
    bench_worker_t *workers =
        (bench_worker_t *)calloc((size_t)nthreads, sizeof(bench_worker_t));
    for (int t = 0; t < nthreads; ++t) {
        workers[t].seqs = seqs;
        workers[t].N = N;
        workers[t].C = C;
        workers[t].w = w;
        workers[t].cutoff = cutoff;
        workers[t].tid = t;
        workers[t].nthreads = nthreads;
    }
    double t0 = now_seconds();
    for (int t = 1; t < nthreads; ++t)
        pthread_create(&threads[t], NULL, bench_worker, &workers[t]);
    bench_worker(&workers[0]);
    for (int t = 1; t < nthreads; ++t) pthread_join(threads[t], NULL);
    double elapsed = now_seconds() - t0;

    double checksum = workers[0].checksum;
    long long trunc_count = workers[0].truncated_count;
    int err = workers[0].error_rc;
    for (int t = 1; t < nthreads; ++t) {
        checksum += workers[t].checksum;
        trunc_count += workers[t].truncated_count;
        if (workers[t].error_rc) err = workers[t].error_rc;
    }
    if (err) {
        printf("parallel bench kernel error rc=%d: %s\n", err,
               mcdtw_strerror(err));
        return 2;
    }
    printf("BENCH-P N=%d C=%d w=%d cutoff=%g threads=%d pairs=%lld "
           "(incl diag)\n",
           N, C, w, cutoff, nthreads, pairs);
    printf("elapsed=%.3f s  throughput=%.0f pairs/s (%.3f ms/pair)\n",
           elapsed, (double)pairs / elapsed, 1000.0 * elapsed / pairs);
    printf("truncated=%lld (%.1f%%) checksum=%.6f\n", trunc_count,
           100.0 * (double)trunc_count / (double)pairs, checksum);
    free(threads);
    free(workers);
    for (int i = 0; i < N; ++i) free(seqs[i].data);
    free(seqs);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "bench") == 0) {
        return run_bench(argc, argv);
    } else if (argc >= 2 && strcmp(argv[1], "benchp") == 0) {
        return run_bench_parallel(argc, argv);
    }
    return run_selftest();
}
