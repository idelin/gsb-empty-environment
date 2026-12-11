#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int vrmp_matrix_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                        double *mp, int64_t *mpi);
int vrmp_naive_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                       double *mp, int64_t *mpi);

static uint64_t rng_state = 0x123456789abcdefULL;
static double rng_u01(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (double)(rng_state >> 11) / (double)(1ULL << 53);
}
static double rng_n(void) {
    double u1 = rng_u01(), u2 = rng_u01();
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static int check_against_naive(const double *x, int64_t n, int64_t m,
                               int64_t exc, double tol, const char *tag) {
    int64_t w = n - m + 1;
    double *mp1 = malloc(sizeof(double) * (size_t)w);
    double *mp2 = malloc(sizeof(double) * (size_t)w);
    int64_t *mi1 = malloc(sizeof(int64_t) * (size_t)w);
    int64_t *mi2 = malloc(sizeof(int64_t) * (size_t)w);
    int rc1 = vrmp_matrix_profile(x, n, m, exc, mp1, mi1);
    int rc2 = vrmp_naive_profile(x, n, m, exc, mp2, mi2);
    int fails = 0;
    if (rc1 != 0 || rc2 != 0) {
        printf("[%s] bad rc %d %d\n", tag, rc1, rc2);
        return 1;
    }
    for (int64_t i = 0; i < w; ++i) {
        if (mi1[i] != mi2[i]) {
            if (!(mi1[i] < 0 && mi2[i] < 0)) {
                printf("[%s] idx mismatch i=%lld fast=%lld naive=%lld\n",
                       tag, (long long)i, (long long)mi1[i], (long long)mi2[i]);
                if (++fails > 5) goto done;
                continue;
            }
        }
        double a = mp1[i], b = mp2[i];
        double err = fabs(a - b);
        double scale = fmax(1.0, fabs(b));
        if (err > tol * scale && !(isinf(a) && isinf(b))) {
            printf("[%s] dist mismatch i=%lld fast=%.15g naive=%.15g err=%.3g\n",
                   tag, (long long)i, a, b, err);
            if (++fails > 5) goto done;
        }
    }
done:
    printf("[%s] n=%lld m=%lld exc=%lld %s\n", tag, (long long)n,
           (long long)m, (long long)exc, fails ? "FAIL" : "PASS");
    free(mp1); free(mp2); free(mi1); free(mi2);
    return fails ? 1 : 0;
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

int main(void) {
    int bad = 0;

    /* 1. Random series, several window sizes. */
    for (int64_t n = 400; n <= 1200; n += 400) {
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n();
        int64_t ms[] = {1, 2, 7, 32, 64, 100, 257};
        for (size_t t = 0; t < sizeof(ms) / sizeof(ms[0]); ++t) {
            int64_t m = ms[t];
            if (m > n) continue;
            bad += check_against_naive(x, n, m, m / 2, 1e-9, "random");
            bad += check_against_naive(x, n, m, 0, 1e-9, "random-exc0");
            bad += check_against_naive(x, n, m, m, 1e-9, "random-excm");
        }
        free(x);
    }

    /* 2. NaN / Inf gaps. */
    {
        int64_t n = 600, m = 32;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n();
        x[100] = NAN; x[101] = INFINITY; x[300] = -INFINITY; x[450] = NAN;
        bad += check_against_naive(x, n, m, m / 2, 1e-9, "gaps");
        free(x);
    }

    /* 3. Flat zero-variance windows mixed with normal data. */
    {
        int64_t n = 800, m = 16;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n() * 0.01;
        for (int64_t i = 200; i < 260; ++i) x[i] = 3.5;   /* flat plateau */
        for (int64_t i = 500; i < 516; ++i) x[i] = 0.0;   /* zero plateau */
        bad += check_against_naive(x, n, m, m / 2, 1e-9, "flat");
        free(x);
    }

    /* 4. Entirely flat series: every profile entry must be inf / -1. */
    {
        int64_t n = 300, m = 20, w = n - m + 1;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = 7.0;
        double *mp = malloc(sizeof(double) * (size_t)w);
        int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
        vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        int ok = 1;
        for (int64_t i = 0; i < w; ++i)
            if (!(isinf(mp[i]) && mi[i] == -1)) ok = 0;
        printf("[all-flat] %s\n", ok ? "PASS" : "FAIL");
        bad += !ok;
        free(x); free(mp); free(mi);
    }

    /* 5. Billion-scale DC offset: shifted statistics must keep full precision. */
    {
        int64_t n = 1000, m = 50;
        double *x = malloc(sizeof(double) * (size_t)n);
        double off = 1.0e9;
        for (int64_t i = 0; i < n; ++i) x[i] = off + rng_n() * 1e-3;
        bad += check_against_naive(x, n, m, m / 2, 1e-9, "dcoffset");
        free(x);
    }

    /* 6. Exact duplicate windows produce distance 0 and smallest index wins. */
    {
        int64_t n = 400, m = 24, w = n - m + 1;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n();
        memcpy(x + 200, x + 20, sizeof(double) * (size_t)m);
        double *mp = malloc(sizeof(double) * (size_t)w);
        int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
        vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        int ok = (mp[20] == 0.0 && mi[20] == 200) &&
                 (mp[200] == 0.0 && mi[200] == 20);
        printf("[duplicate] %s (mp=%g idx=%lld/%lld)\n", ok ? "PASS" : "FAIL",
               mp[20], (long long)mi[20], (long long)mi[200]);
        bad += !ok;
        free(x); free(mp); free(mi);
    }

    /* 7. Performance at realistic sizes. */
    /* 7a. Degenerate and boundary shapes. */
    {
        int64_t n = 300, m = 300, w = 1;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n();
        double *mp = malloc(sizeof(double) * (size_t)w);
        int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
        int rc = vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        int ok = rc == 0 && isinf(mp[0]) && mi[0] == -1;
        printf("[m-equals-n] %s\n", ok ? "PASS" : "FAIL");
        bad += !ok;
        free(x); free(mp); free(mi);
    }
    {
        int64_t n = 200, m = 16, w = n - m + 1;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = NAN;
        double *mp = malloc(sizeof(double) * (size_t)w);
        int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
        vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        int ok = 1;
        for (int64_t i = 0; i < w; ++i)
            if (!(isinf(mp[i]) && mi[i] == -1)) ok = 0;
        printf("[all-nan] %s\n", ok ? "PASS" : "FAIL");
        bad += !ok;
        free(x); free(mp); free(mi);
    }
    {
        int64_t n = 3000;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = 1.0e8 + rng_n();
        int64_t ms[] = {64, 512, 1024};
        for (size_t t = 0; t < 3; ++t)
            bad += check_against_naive(x, n, ms[t], ms[t] / 2, 1e-9,
                                       "bigoffset-windows");
        free(x);
    }
    {
        /* Tiny negative / denormal variance must not crash and must match. */
        int64_t n = 500, m = 10;
        double *x = malloc(sizeof(double) * (size_t)n);
        for (int64_t i = 0; i < n; ++i) x[i] = 1.0 + 5e-13 * rng_n();
        bad += check_against_naive(x, n, m, m / 2, 1e-9, "tiny-variance");
        free(x);
    }

    for (int64_t n = 5000; n <= 100000; n *= (n < 20000 ? 4 : 5)) {
        int64_t m = 128, w = n - m + 1;
        double *x = malloc(sizeof(double) * (size_t)n);
        double *mp = malloc(sizeof(double) * (size_t)w);
        int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
        double *mpn = NULL; int64_t *min_ = NULL;
        for (int64_t i = 0; i < n; ++i) x[i] = rng_n();
        double t0 = now_sec();
        int rc = vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        double t1 = now_sec();
        double naive_time = 0.0;
        if (n <= 20000) {
            mpn = malloc(sizeof(double) * (size_t)w);
            min_ = malloc(sizeof(int64_t) * (size_t)w);
            double tn0 = now_sec();
            vrmp_naive_profile(x, n, m, m / 2, mpn, min_);
            naive_time = now_sec() - tn0;
        }
        double gflops = (2.0 * (double)w * (double)w) / (t1 - t0) / 1e9;
        if (naive_time > 0.0)
            printf("[perf] rc=%d n=%lld m=%lld fast=%.3fs naive=%.3fs "
                   "speedup=%.1fx ~%.2f G/s\n", rc, (long long)n,
                   (long long)m, t1 - t0, naive_time,
                   naive_time / (t1 - t0), gflops);
        else
            printf("[perf] rc=%d n=%lld m=%lld fast=%.3fs ~%.2f G/s "
                   "mp[0]=%.6f idx=%lld\n", rc, (long long)n, (long long)m,
                   t1 - t0, gflops, mp[0], (long long)mi[0]);
        free(x); free(mp); free(mi); free(mpn); free(min_);
    }

    printf(bad ? "OVERALL: FAIL (%d)\n" : "OVERALL: PASS\n", bad);
    return bad ? 1 : 0;
}
