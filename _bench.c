#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern int recall_cosine_topk(
    const float *, int64_t, int, const float *, int64_t, int,
    int64_t *, double *);
extern int recall_mahalanobis_topk(
    const float *, int64_t, int, const float *, int64_t, int,
    const double *, const float *, int64_t *, double *);
extern const char *recall_last_error(void);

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
    const int64_t nqueries = 20000;
    const int k = 32;
    float *base = malloc((size_t)nbase * dim * sizeof(float));
    float *queries = malloc((size_t)nqueries * dim * sizeof(float));
    double *metric = malloc((size_t)dim * dim * sizeof(double));
    float *factor = malloc((size_t)dim * dim * sizeof(float));
    int64_t *indices = malloc((size_t)nqueries * k * sizeof(int64_t));
    double *scores = malloc((size_t)nqueries * k * sizeof(double));
    if (!base || !queries || !metric || !factor || !indices || !scores) {
        return 2;
    }
    for (int64_t i = 0; i < nbase * dim; ++i) base[i] = random_float();
    for (int64_t i = 0; i < nqueries * dim; ++i) queries[i] = random_float();
    for (int i = 0; i < dim; ++i) {
        for (int j = 0; j < dim; ++j) {
            metric[i * dim + j] = (i == j) ? 1.0 : 0.0;
            factor[i * dim + j] = (i == j) ? 1.0f : 0.0f;
        }
    }

    double t0 = now();
    int rc = recall_cosine_topk(base, nbase, dim, queries, nqueries, k,
                                indices, scores);
    double cosine_seconds = now() - t0;
    if (rc != 0) {
        fprintf(stderr, "cosine rc=%d: %s\n", rc, recall_last_error());
        return 3;
    }
    double cosine_min = 1.0, cosine_max = -1.0, cosine_sum = 0.0;
    for (int64_t i = 0; i < nqueries * k; ++i) {
        if (scores[i] < cosine_min) cosine_min = scores[i];
        if (scores[i] > cosine_max) cosine_max = scores[i];
        cosine_sum += scores[i];
    }

    t0 = now();
    rc = recall_mahalanobis_topk(base, nbase, dim, queries, nqueries, k,
                                 metric, factor, indices, scores);
    double maha_seconds = now() - t0;
    if (rc != 0) {
        fprintf(stderr, "maha rc=%d: %s\n", rc, recall_last_error());
        return 4;
    }
    double maha_min = INFINITY, maha_max = 0.0, maha_sum = 0.0;
    for (int64_t i = 0; i < nqueries * k; ++i) {
        if (scores[i] < maha_min) maha_min = scores[i];
        if (scores[i] > maha_max) maha_max = scores[i];
        maha_sum += scores[i];
    }
    printf("cosine %.3f s range=[%.15g, %.15g] mean=%.15g\n",
           cosine_seconds, cosine_min, cosine_max,
           cosine_sum / (double)(nqueries * k));
    printf("maha   %.3f s range=[%.15g, %.15g] mean=%.15g\n",
           maha_seconds, maha_min, maha_max,
           maha_sum / (double)(nqueries * k));
    free(base);
    free(queries);
    free(metric);
    free(factor);
    free(indices);
    free(scores);
    return 0;
}
