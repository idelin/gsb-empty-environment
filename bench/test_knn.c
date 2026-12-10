#include "knn_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <sys/resource.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint32_t rng_state = 0x12345678u;
static float rand_f(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x;
    return (int32_t)(x >> 1) / (float)0x7fffffff;
}

static void * xalloc(size_t bytes) {
    void *p = NULL;
    if (posix_memalign(&p, 64, (bytes + 63) & ~(size_t)63) != 0) return NULL;
    return p;
}

static float scalar_dot(const float *q, const float *b, int d) {
    float acc = 0.0f;
    for (int i = 0; i < d; ++i) acc += q[i] * b[i];
    return acc;
}
static float scalar_l2(const float *q, const float *b, int d) {
    float acc = 0.0f;
    for (int i = 0; i < d; ++i) { float df = q[i]-b[i]; acc += df*df; }
    return acc;
}

typedef struct { float val; int32_t idx; } pair_t;
static int cmp_ip(const void *a, const void *b) {
    const pair_t *x=a,*y=b;
    if (x->val != y->val) return x->val < y->val ? 1 : -1;
    return x->idx < y->idx ? -1 : (x->idx > y->idx ? 1 : 0);
}
static int cmp_l2(const void *a, const void *b) {
    const pair_t *x=a,*y=b;
    if (x->val != y->val) return x->val > y->val ? 1 : -1;
    return x->idx < y->idx ? -1 : (x->idx > y->idx ? 1 : 0);
}

/* Brute force reference with float32 scalar scores and exact tie rule.
 * Hard criterion: the returned Top-K SET must match. Positional swaps caused
 * by 1-2 ULP reduction-order differences are reported but not failures. */
static int brute_check(const float *base, int n, int d, const float *q, int k,
                       int metric, const int64_t *got_idx, const float *got_val,
                       int verbose) {
    int ke = k < n ? k : n;
    pair_t *all = malloc((size_t)n * sizeof(pair_t));
    for (int i = 0; i < n; ++i) {
        all[i].idx = i;
        all[i].val = (metric == KNN_METRIC_IP)
                         ? scalar_dot(q, base + (size_t)i*d, d)
                         : scalar_l2(q, base + (size_t)i*d, d);
    }
    qsort(all, (size_t)n, sizeof(pair_t), metric == KNN_METRIC_IP ? cmp_ip : cmp_l2);
    int fail = 0;
    /* Set equality (recall@K == 1). */
    for (int j = 0; j < ke; ++j) {
        int found = 0;
        for (int t = 0; t < ke; ++t)
            if (got_idx[j] == (int64_t)all[t].idx) { found = 1; break; }
        if (!found) {
            if (verbose) printf("  SET MISSING idx %lld (pos %d)\n", (long long)got_idx[j], j);
            fail = 1;
        }
    }
    /* Ordered disagreement is informational (ULP reduction order). */
    int order_mm = 0;
    for (int j = 0; j < ke; ++j)
        if (got_idx[j] != (int64_t)all[j].idx) order_mm++;
    if (order_mm && verbose)
        printf("  note: %d/%d positional order differences (ULP-level, set matches)\n", order_mm, ke);
    if (got_val) {
        for (int j = 0; j < ke; ++j) {
            float gv = got_val[j];
            float ev = all[j].val;
            float tol = 1e-3f * fmaxf(1.0f, fabsf(ev));
            if (!isfinite(gv) || fabsf(gv - ev) > tol) {
                if (verbose) printf("  VAL mismatch pos %d idx %lld: got %.8g ref %.8g\n",
                                    j, (long long)got_idx[j], gv, ev);
                fail = 1;
            }
        }
    }
    free(all);
    return fail;
}

static int run_case(const char *name, int n, int d, int m, int k, int metric, int seed) {
    rng_state = (uint32_t)seed;
    float *base = xalloc((size_t)n*d*sizeof(float));
    float *query = xalloc((size_t)m*d*sizeof(float));
    int64_t *oi = malloc((size_t)m*(k<n?k:n)*sizeof(int64_t));
    float *ov = malloc((size_t)m*(k<n?k:n)*sizeof(float));
    for (size_t i=0;i<(size_t)n*d;i++) base[i]=rand_f();
    for (size_t i=0;i<(size_t)m*d;i++) query[i]=rand_f();
    int ke = k<n?k:n;
    int rc = knn_batch_search_f32(base,n,d,query,m,k,metric,oi,ov);
    int fails = 0;
    if (rc != KNN_OK) { printf("[%s] engine rc=%d FAIL\n", name, rc); return 1; }
    for (int q=0;q<m;q++)
        fails += brute_check(base,n,d,query+(size_t)q*d,k,metric,oi+(size_t)q*ke,ov+(size_t)q*ke,1);
    printf("[%s] n=%d d=%d m=%d k=%d metric=%s -> %s (%d queries checked)\n",
           name,n,d,m,k,metric==KNN_METRIC_IP?"ip":"l2", fails?"FAIL":"OK", m);
    free(base); free(query); free(oi); free(ov);
    return fails;
}

/* Crafted edge cases with explicit duplicates / zeros / ties. */
static int crafted_cases(void) {
    int fails = 0;
    const int D = 128, N = 24, K = 6;
    float *base = xalloc((size_t)N*D*4);
    float *q = xalloc((size_t)D*4);
    int64_t oi[64]; float ov[64];

    /* 1) all-zero base, query arbitrary: every score ties at 0 -> indices 0..K-1 */
    memset(base, 0, (size_t)N*D*4);
    rng_state = 7;
    for (int i=0;i<D;i++) q[i]=rand_f();
    knn_batch_search_f32(base,N,D,q,1,K,KNN_METRIC_IP,oi,ov);
    for (int j=0;j<K;j++) if (oi[j]!=j) { printf("[zero-ip] pos%d got %d expected %d\n",j,oi[j],j); fails++; }
    knn_batch_search_f32(base,N,D,q,1,K,KNN_METRIC_L2,oi,ov);
    for (int j=0;j<K;j++) if (oi[j]!=j) { printf("[zero-l2] pos%d got %d expected %d\n",j,oi[j],j); fails++; }

    /* 2) duplicate groups. A = all-ones at indices 0,5,10 (best for q=ones);
          B = vector with first 64 dims 1 at indices 1,6; others random-ish. */
    memset(base, 0, (size_t)N*D*4);
    for (int d=0;d<D;d++) q[d]=1.0f;
    for (int d=0;d<D;d++) base[0*D+d]=1.0f;
    for (int d=0;d<D;d++) base[5*D+d]=1.0f;
    for (int d=0;d<D;d++) base[10*D+d]=1.0f;
    for (int d=0;d<64;d++){ base[1*D+d]=1.0f; base[6*D+d]=1.0f; }
    /* remaining rows: small distinct values so they rank below */
    rng_state = 99;
    for (int i=0;i<N;i++) if (i!=0&&i!=5&&i!=10&&i!=1&&i!=6)
        for (int d=0;d<D;d++) base[i*D+d]=rand_f()*0.01f;
    knn_batch_search_f32(base,N,D,q,1,K,KNN_METRIC_IP,oi,ov);
    /* expected order: 0,5,10 (score 128), then 1,6 (score 64), then best rest */
    int expect_first[5] = {0,5,10,1,6};
    for (int j=0;j<5;j++) if (oi[j]!=expect_first[j]) {
        printf("[dup-ip] pos%d got %d (%.6g) expected %d\n", j, oi[j], ov[j], expect_first[j]); fails++;
    }
    /* L2 with q=ones: A rows distance 0 -> same tie order */
    knn_batch_search_f32(base,N,D,q,1,K,KNN_METRIC_L2,oi,ov);
    for (int j=0;j<5;j++) if (oi[j]!=expect_first[j]) {
        printf("[dup-l2] pos%d got %d (%.6g) expected %d\n", j, oi[j], ov[j], expect_first[j]); fails++;
    }

    /* 3) exact cross-group tie for IP: q = all ones; b7 and b8 have equal sum. */
    memset(base, 0, (size_t)N*D*4);
    for (int d=0;d<D;d++) q[d]=1.0f;
    base[7*D+0]=2.0f; base[7*D+1]=3.0f;            /* sum contribution 5 */
    base[8*D+0]=1.0f; base[8*D+1]=4.0f;            /* equal sum 5 */
    base[2*D+0]=100.0f;                             /* clear winner idx2 */
    knn_batch_search_f32(base,N,D,q,1,3,KNN_METRIC_IP,oi,ov);
    if (oi[0]!=2) { printf("[tie-ip] first got %d expected 2\n", oi[0]); fails++; }
    if (oi[1]!=7 || oi[2]!=8) { printf("[tie-ip] tie order got %d,%d expected 7,8\n", oi[1],oi[2]); fails++; }

    /* 4) K > N */
    int smallN=3, kbig=100;
    float *sb = xalloc((size_t)smallN*D*4);
    memcpy(sb, base, (size_t)smallN*D*4);
    int64_t *oi2 = malloc((size_t)kbig*sizeof(int64_t));
    int rc = knn_batch_search_f32(sb,smallN,D,q,1,kbig,KNN_METRIC_IP,oi2,NULL);
    if (rc!=KNN_OK) { printf("[k>N] rc=%d\n",rc); fails++; }
    else {
        /* engine clamps k to n and returns n ordered indices */
        pair_t ref[3];
        for (int i=0;i<3;i++){ ref[i].idx=i; ref[i].val=scalar_dot(q,sb+(size_t)i*D,D); }
        qsort(ref,3,sizeof(pair_t),cmp_ip);
        for (int j=0;j<3;j++) if (oi2[j]!=ref[j].idx){ printf("[k>N] pos%d got %d exp %d\n",j,oi2[j],ref[j].idx); fails++; }
    }
    free(sb); free(oi2);
    free(base); free(q);
    return fails;
}

int main(int argc, char **argv) {
    int do_bench = argc > 1 ? atoi(argv[1]) : 0;
    int Q = argc > 2 ? atoi(argv[2]) : 2000;
    int K = argc > 3 ? atoi(argv[3]) : 100;

    int fails = 0;
    fails += crafted_cases();
    fails += run_case("rand128-ip", 5000, 128, 37, 10, KNN_METRIC_IP, 1);
    fails += run_case("rand128-l2", 5000, 128, 37, 10, KNN_METRIC_L2, 2);
    fails += run_case("rand128-k100", 20000, 128, 64, 100, KNN_METRIC_IP, 3);
    fails += run_case("rand7-ip", 3000, 7, 16, 10, KNN_METRIC_IP, 4);
    fails += run_case("rand7-l2", 3000, 7, 16, 10, KNN_METRIC_L2, 5);
    fails += run_case("dupheavy", 10000, 128, 32, 50, KNN_METRIC_L2, 6);
    printf("CORRECTNESS: %s (%d failures)\n", fails ? "FAILED" : "ALL PASS", fails);

    if (do_bench) {
        int N = 1000000, D = 128;
        float *base = xalloc((size_t)N*D*4);
        float *query = xalloc((size_t)Q*D*4);
        int64_t *oi = malloc((size_t)Q*K*sizeof(int64_t));
        float *ov = malloc((size_t)Q*K*sizeof(float));
        if (!base||!query||!oi||!ov) { fprintf(stderr,"alloc fail\n"); return 2; }
        rng_state = 0xabcdef01u;
        for (size_t i=0;i<(size_t)N*D;i++) base[i]=rand_f();
        rng_state = 0x13579bdfu;
        for (size_t i=0;i<(size_t)Q*D;i++) query[i]=rand_f();
        /* warmup + correctness spot check on first 64 queries */
        knn_batch_search_f32(base,N,D,query,64,K,KNN_METRIC_IP,oi,ov);
        int cf = 0;
        for (int q=0;q<64;q++)
            cf += brute_check(base,N,D,query+(size_t)q*D,K,KNN_METRIC_IP,oi+(size_t)q*K,ov+(size_t)q*K,0);
        printf("bench spot correctness (64q vs scalar f32): %s\n", cf? "MISMATCH":"OK");

        struct rusage ru0, ru1;
        getrusage(RUSAGE_SELF, &ru0);
        double t0 = now_sec();
        int rc = knn_batch_search_f32(base,N,D,query,Q,K,KNN_METRIC_IP,oi,ov);
        double dt = now_sec()-t0;
        getrusage(RUSAGE_SELF, &ru1);
        double flops = 2.0*(double)Q*N*D;
        printf("BENCH ip N=%d Q=%d K=%d rc=%d time=%.3fs %.1f GFLOP/s extrap_Q100k=%.1fs maxrss=%ldMB\n",
               N,Q,K,rc,dt,flops/dt/1e9,dt*100000.0/Q, ru1.ru_maxrss/1024);
        /* L2 bench on smaller Q to save time */
        int Q2 = Q > 2000 ? 2000 : Q;
        double t20 = now_sec();
        knn_batch_search_f32(base,N,D,query,Q2,K,KNN_METRIC_L2,oi,ov);
        double dt2 = now_sec()-t20;
        printf("BENCH l2 N=%d Q=%d K=%d time=%.3fs %.1f GFLOP/s extrap_Q100k=%.1fs\n",
               N,Q2,K,dt2,2.0*(double)Q2*N*D/dt2/1e9, dt2*100000.0/Q2);
        free(base); free(query); free(oi); free(ov);
    }
    return fails ? 1 : 0;
}
