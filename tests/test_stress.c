#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int vrmp_matrix_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                        double *mp, int64_t *mpi);

static uint64_t st = 99;
static double rnd(void) {
    st ^= st << 13; st ^= st >> 7; st ^= st << 17;
    return (double)(st >> 11) / (double)(1ULL << 53);
}
static double gauss(void) {
    double u = rnd(); if (u < 1e-12) u = 1e-12;
    return sqrt(-2 * log(u)) * cos(6.2831853 * rnd());
}

int main(void) {
    int64_t maxn = 4000;
    double *x = malloc(sizeof(double) * maxn);
    double *mp = malloc(sizeof(double) * maxn);
    int64_t *mi = malloc(sizeof(int64_t) * maxn);
    int rc_total = 0;
    for (int rep = 0; rep < 300; ++rep) {
        int64_t n = 200 + (int64_t)(rnd() * (maxn - 200));
        int64_t m = 1 + (int64_t)(rnd() * 400);
        if (m > n) m = n;
        for (int64_t i = 0; i < n; ++i) x[i] = gauss();
        /* Sprinkle gaps and flat plateaus. */
        int gaps = (int)(rnd() * 6);
        for (int g = 0; g < gaps; ++g) {
            int64_t p = (int64_t)(rnd() * n);
            x[p] = (g & 1) ? NAN : INFINITY;
        }
        int64_t fl = (int64_t)(rnd() * 100);
        for (int64_t k = 0; k < fl && k < n; ++k) x[k] = 2.5;
        int rc = vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
        if (rc != 0) { printf("rc=%d at rep=%d\n", rc, rep); rc_total = 1; break; }
        int64_t w = n - m + 1;
        for (int64_t i = 0; i < w; ++i) {
            if (mi[i] >= 0 && (!isfinite(mp[i]) || mp[i] < 0.0)) {
                printf("bad entry rep=%d i=%lld\n", rep, (long long)i);
                rc_total = 1; break;
            }
        }
    }
    /* Determinism: same input twice must give bit-identical output. */
    for (int64_t i = 0; i < maxn; ++i) x[i] = gauss();
    int64_t n = 3000, m = 128, w = n - m + 1;
    double *mp2 = malloc(sizeof(double) * w);
    int64_t *mi2 = malloc(sizeof(int64_t) * w);
    vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
    vrmp_matrix_profile(x, n, m, m / 2, mp2, mi2);
    for (int64_t i = 0; i < w; ++i)
        if (mp[i] != mp2[i] || mi[i] != mi2[i]) { rc_total = 1; break; }
    printf(rc_total ? "STRESS FAIL\n" : "STRESS PASS (300 calls, deterministic)\n");
    free(x); free(mp); free(mi); free(mp2); free(mi2);
    return rc_total;
}
