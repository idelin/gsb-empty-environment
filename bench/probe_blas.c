#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <Accelerate/Accelerate.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint32_t st = 0x9e3779b9u;
static float rf(void) {
    uint32_t x = st; x ^= x << 13; x ^= x >> 17; x ^= x << 5; st = x;
    return (int32_t)(x >> 1) / (float)0x7fffffff;
}

#define D 128
int main(int argc, char **argv) {
    int N = argc > 1 ? atoi(argv[1]) : 1000000;
    int Q = argc > 2 ? atoi(argv[2]) : 32;
    float *base = aligned_alloc(64, (size_t)N*D*4);
    float *query = aligned_alloc(64, (size_t)Q*D*4);
    float *score = aligned_alloc(64, (size_t)Q*N*4);
    if (!base || !query || !score) { fprintf(stderr,"alloc fail\n"); return 1; }
    for (size_t i=0;i<(size_t)N*D;i++) base[i]=rf();
    for (size_t i=0;i<(size_t)Q*D;i++) query[i]=rf();

    /* warmup */
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, Q, N, D,
                1.0f, query, D, base, D, 0.0f, score, N);
    double t0 = now_sec();
    int reps = argc > 3 ? atoi(argv[3]) : 1;
    for (int r=0;r<reps;r++)
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, Q, N, D,
                    1.0f, query, D, base, D, 0.0f, score, N);
    double dt = (now_sec()-t0)/reps;
    double flops = 2.0*(double)Q*N*D;
    volatile float sink = score[(size_t)(Q/2)*N + N/2];
    printf("sgemm N=%d Q=%d threads_env=%s time=%.4fs %.1f GFLOP/s extrap_Q100k=%.1fs sink=%g\n",
           N, Q, getenv("VECLIB_MAXIMUM_THREADS")?getenv("VECLIB_MAXIMUM_THREADS"):"default",
           dt, flops/dt/1e9, dt*100000.0/Q, (double)sink);
    free(base); free(query); free(score);
    return 0;
}
