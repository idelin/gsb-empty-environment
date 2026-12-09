#include <Accelerate/Accelerate.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint32_t state = 0x9e3779b9u;
static float random_float(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return ((float)(state & 0x00ffffffu) / 8388608.0f) - 1.0f;
}
static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int main(void) {
    const int64_t nbase = 1000000;
    const int dim = 96;
    const int64_t nq = 20000;
    float *base = malloc((size_t)nbase * dim * sizeof(float));
    float *queries = malloc((size_t)nq * dim * sizeof(float));
    float *scores = malloc((size_t)1024 * 16384 * sizeof(float));
    for (int64_t i = 0; i < nbase * dim; ++i) base[i] = random_float();
    for (int64_t i = 0; i < nq * dim; ++i) queries[i] = random_float();
    double t0 = now();
    for (int64_t b0 = 0; b0 < nbase; b0 += 16384) {
        int bn = (int)((nbase - b0 < 16384) ? nbase - b0 : 16384);
        for (int64_t q0 = 0; q0 < nq; q0 += 1024) {
            int qn = (int)((nq - q0 < 1024) ? nq - q0 : 1024);
            cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                        qn, bn, dim, 1.0f,
                        queries + q0 * dim, dim, base + b0 * dim, dim,
                        0.0f, scores, bn);
        }
    }
    printf("gemm only %.3f s checksum=%.9g\n", now() - t0,
           (double)scores[0] + (double)scores[12345]);
    free(base);
    free(queries);
    free(scores);
    return 0;
}
