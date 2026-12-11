#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int vrmp_matrix_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                        double *mp, int64_t *mpi);
int vrmp_naive_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                       double *mp, int64_t *mpi);

static uint64_t st = 7;
static double rnd(void) {
    st ^= st << 13; st ^= st >> 7; st ^= st << 17;
    return (double)(st >> 11) / (double)(1ULL << 53);
}
static double gauss(void) {
    double u = rnd(); if (u < 1e-12) u = 1e-12;
    return sqrt(-2 * log(u)) * cos(6.2831853 * rnd());
}

int main(void) {
    /* Long run with m in the target band; compare every finite distance. */
    int64_t n = 12000;
    int64_t ms[] = {64, 256, 1024};
    int bad = 0;
    for (size_t t = 0; t < 3; ++t) {
        int64_t m = ms[t], w = n - m + 1;
        double *x = malloc(sizeof(double) * n);
        double *a = malloc(sizeof(double) * w), *b = malloc(sizeof(double) * w);
        int64_t *ia = malloc(sizeof(int64_t) * w), *ib = malloc(sizeof(int64_t) * w);
        for (int64_t i = 0; i < n; ++i) x[i] = 1.0e7 + gauss();
        vrmp_matrix_profile(x, n, m, m / 2, a, ia);
        vrmp_naive_profile(x, n, m, m / 2, b, ib);
        double max_rel = 0.0; int64_t idxbad = 0;
        for (int64_t i = 0; i < w; ++i) {
            if (ia[i] != ib[i] && !(ia[i] < 0 && ib[i] < 0)) ++idxbad;
            if (isfinite(b[i])) {
                double e = fabs(a[i] - b[i]) / fmax(1.0, fabs(b[i]));
                if (e > max_rel) max_rel = e;
            }
        }
        printf("m=%lld max_rel_err=%.3e idx_mismatches=%lld %s\n",
               (long long)m, max_rel, (long long)idxbad,
               (max_rel < 1e-9 && idxbad == 0) ? "PASS" : "FAIL");
        if (max_rel >= 1e-9 || idxbad) bad = 1;
        free(x); free(a); free(b); free(ia); free(ib);
    }
    printf(bad ? "DRIFT FAIL\n" : "DRIFT PASS\n");
    return bad;
}
