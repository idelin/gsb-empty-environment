#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int vrmp_matrix_profile(const double *x, int64_t n, int64_t m, int64_t exc,
                        double *mp, int64_t *mpi);

static uint64_t st = 0x9e3779b97f4a7c15ULL;
static double rnd(void) {
    st ^= st << 13; st ^= st >> 7; st ^= st << 17;
    return (double)(st >> 11) / (double)(1ULL << 53);
}
static double gauss(void) {
    double u = rnd(); if (u < 1e-12) u = 1e-12;
    return sqrt(-2 * log(u)) * cos(6.283185307179586 * rnd());
}
static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    int64_t n = argc > 1 ? atoll(argv[1]) : 1000000;
    int64_t m = argc > 2 ? atoll(argv[2]) : 128;
    int64_t w = n - m + 1;
    double *x = malloc(sizeof(double) * (size_t)n);
    double *mp = malloc(sizeof(double) * (size_t)w);
    int64_t *mi = malloc(sizeof(int64_t) * (size_t)w);
    if (!x || !mp || !mi) { printf("alloc fail\n"); return 2; }
    for (int64_t i = 0; i < n; ++i) x[i] = gauss();

    double t0 = now_sec();
    int rc = vrmp_matrix_profile(x, n, m, m / 2, mp, mi);
    double t1 = now_sec();
    if (rc != 0) { printf("rc=%d\n", rc); return 3; }

    int64_t worst = 0, nvalid = 0;
    for (int64_t i = 0; i < w; ++i) {
        if (isinf(mp[i]) || mi[i] < 0) continue;
        ++nvalid;
        if (mp[i] > mp[worst]) worst = i;
    }
    double gops = (2.0 * (double)w * (double)w) / (t1 - t0) / 1e9;
    size_t work_bytes = (size_t)n * 8 + (size_t)w * (8 + 8 + 8 + 8 + 1);
    printf("n=%lld m=%lld time=%.2fs %.2f G/s valid=%lld worst_idx=%lld "
           "worst_dist=%.6f nn=%lld work_mem=%.1f MB\n",
           (long long)n, (long long)m, t1 - t0, gops, (long long)nvalid,
           (long long)worst, mp[worst], (long long)mi[worst],
           work_bytes / (1024.0 * 1024.0));

    /* Repeated invocation on a small series to check stability / leaks. */
    int64_t sn = 20000, sm = 128, sw = sn - sm + 1;
    double *sx = malloc(sizeof(double) * (size_t)sn);
    double *smp = malloc(sizeof(double) * (size_t)sw);
    int64_t *smi = malloc(sizeof(int64_t) * (size_t)sw);
    for (int64_t i = 0; i < sn; ++i) sx[i] = gauss();
    for (int rep = 0; rep < 5; ++rep) {
        double a = now_sec();
        vrmp_matrix_profile(sx, sn, sm, sm / 2, smp, smi);
        double b = now_sec();
        printf("repeat %d time=%.3fs mp[0]=%.6f idx=%lld\n", rep,
               b - a, smp[0], (long long)smi[0]);
    }
    free(sx); free(smp); free(smi);
    free(x); free(mp); free(mi);
    return 0;
}
