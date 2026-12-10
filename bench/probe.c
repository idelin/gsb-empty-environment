#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <math.h>
#if defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* deterministic xorshift32 generator */
static uint32_t rng_state = 0x12345678u;
static float rand_f(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x;
    /* map to roughly N(0,1)-ish uniform [-1,1) */
    return ((int32_t)(x >> 1) / (float)0x7fffffff);
}

#define D 128

/* scalar sequential dot, float32 accumulation */
static float dot_scalar(const float *a, const float *b) {
    float acc = 0.0f;
    for (int d = 0; d < D; ++d) acc += a[d] * b[d];
    return acc;
}

#if defined(__ARM_NEON__)
static float dot_neon(const float *a, const float *b) {
    float32x4_t s0 = vdupq_n_f32(0.0f);
    float32x4_t s1 = vdupq_n_f32(0.0f);
    float32x4_t s2 = vdupq_n_f32(0.0f);
    float32x4_t s3 = vdupq_n_f32(0.0f);
    for (int d = 0; d < D; d += 16) {
        float32x4_t a0 = vld1q_f32(a + d);
        float32x4_t b0 = vld1q_f32(b + d);
        float32x4_t a1 = vld1q_f32(a + d + 4);
        float32x4_t b1 = vld1q_f32(b + d + 4);
        float32x4_t a2 = vld1q_f32(a + d + 8);
        float32x4_t b2 = vld1q_f32(b + d + 8);
        float32x4_t a3 = vld1q_f32(a + d + 12);
        float32x4_t b3 = vld1q_f32(b + d + 12);
        s0 = vfmaq_f32(s0, a0, b0);
        s1 = vfmaq_f32(s1, a1, b1);
        s2 = vfmaq_f32(s2, a2, b2);
        s3 = vfmaq_f32(s3, a3, b3);
    }
    s0 = vaddq_f32(s0, s1);
    s2 = vaddq_f32(s2, s3);
    s0 = vaddq_f32(s0, s2);
    float32x2_t lo = vadd_f32(vget_low_f32(s0), vget_high_f32(s0));
    return vget_lane_f32(vpadd_f32(lo, lo), 0);
}
#endif

int main(int argc, char **argv) {
    int N = argc > 1 ? atoi(argv[1]) : 1000000;
    int Q = argc > 2 ? atoi(argv[2]) : 2000;
    int mode = argc > 3 ? atoi(argv[3]) : 1;

    float *base = aligned_alloc(64, (size_t)N * D * sizeof(float));
    float *query = aligned_alloc(64, (size_t)Q * D * sizeof(float));
    if (!base || !query) { fprintf(stderr, "alloc fail\n"); return 1; }
    rng_state = 0xabcdef01u;
    for (size_t i = 0; i < (size_t)N * D; ++i) base[i] = rand_f();
    rng_state = 0x13579bdfu;
    for (size_t i = 0; i < (size_t)Q * D; ++i) query[i] = rand_f();

    volatile float sink = 0.0f;
    double t0 = now_sec();
    double flops = 2.0 * (double)Q * N * D;
    if (mode == 0) {
        for (int q = 0; q < Q; ++q) {
            float acc = 0.0f;
            for (int n = 0; n < N; ++n) acc += dot_scalar(query + (size_t)q*D, base + (size_t)n*D);
            sink += acc;
        }
    } else {
#if defined(__ARM_NEON__)
        for (int q = 0; q < Q; ++q) {
            float acc = 0.0f;
            const float *qv = query + (size_t)q*D;
            for (int n = 0; n < N; ++n) acc += dot_neon(qv, base + (size_t)n*D);
            sink += acc;
        }
#else
        for (int q = 0; q < Q; ++q) {
            float acc = 0.0f;
            for (int n = 0; n < N; ++n) acc += dot_scalar(query + (size_t)q*D, base + (size_t)n*D);
            sink += acc;
        }
#endif
    }
    double t1 = now_sec();
    double dt = t1 - t0;
    printf("N=%d Q=%d mode=%d time=%.3fs  %.1f GFLOP/s  extrap_full_Q100k=%.1fs sink=%g\n",
           N, Q, mode, dt, flops / dt / 1e9, dt * 100000.0 / Q, (double)sink);
    free(base); free(query);
    return 0;
}
