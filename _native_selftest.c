#include <Accelerate/Accelerate.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int recall_cosine_topk(
    const float *, int64_t, int, const float *, int64_t, int,
    int64_t *, double *);
extern int recall_mahalanobis_topk(
    const float *, int64_t, int, const float *, int64_t, int,
    const double *, const float *, int64_t *, double *);
extern const char *recall_last_error(void);

typedef struct {
    double score;
    int64_t index;
} Candidate;

static uint32_t rng_state = 0x12345678u;
static float frand(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return ((float)(rng_state & 0x00ffffffu) / 8388608.0f) - 1.0f;
}

static int cmp_cos(const void *pa, const void *pb) {
    const Candidate *a = pa, *b = pb;
    if (a->score > b->score) return -1;
    if (a->score < b->score) return 1;
    return (a->index > b->index) - (a->index < b->index);
}

static int cmp_dist(const void *pa, const void *pb) {
    const Candidate *a = pa, *b = pb;
    if (a->score < b->score) return -1;
    if (a->score > b->score) return 1;
    return (a->index > b->index) - (a->index < b->index);
}

static void reference_cosine(
        const float *base, int64_t n, int d, const float *q,
        int k, int64_t *indices, double *values) {
    Candidate *c = malloc((size_t)n * sizeof(Candidate));
    double qnorm = 0.0;
    for (int j = 0; j < d; ++j) qnorm += (double)q[j] * q[j];
    qnorm = sqrt(qnorm);
    for (int64_t i = 0; i < n; ++i) {
        double dot = 0.0, bn = 0.0;
        for (int j = 0; j < d; ++j) {
            dot += (double)base[i * d + j] * q[j];
            bn += (double)base[i * d + j] * base[i * d + j];
        }
        double s = dot / (sqrt(bn) * qnorm);
        if (s > 1.0) s = 1.0;
        if (s < -1.0) s = -1.0;
        c[i].score = s;
        c[i].index = i;
    }
    qsort(c, (size_t)n, sizeof(Candidate), cmp_cos);
    for (int j = 0; j < k; ++j) {
        indices[j] = c[j].index;
        values[j] = c[j].score;
    }
    free(c);
}

static void reference_mahalanobis(
        const float *base, int64_t n, int d, const float *q,
        const double *m, int k, int64_t *indices, double *values) {
    Candidate *c = malloc((size_t)n * sizeof(Candidate));
    double *diff = malloc((size_t)d * sizeof(double));
    double *temp = malloc((size_t)d * sizeof(double));
    for (int64_t i = 0; i < n; ++i) {
        for (int j = 0; j < d; ++j) diff[j] = (double)base[i * d + j] - q[j];
        for (int j = 0; j < d; ++j) {
            temp[j] = 0.0;
            for (int l = 0; l < d; ++l) temp[j] += m[j * d + l] * diff[l];
        }
        double s = 0.0;
        for (int j = 0; j < d; ++j) s += diff[j] * temp[j];
        if (s < 0.0) s = 0.0;
        c[i].score = s;
        c[i].index = i;
    }
    qsort(c, (size_t)n, sizeof(Candidate), cmp_dist);
    for (int j = 0; j < k; ++j) {
        indices[j] = c[j].index;
        values[j] = c[j].score;
    }
    free(diff);
    free(temp);
    free(c);
}

static int cholesky(double *a, int n) {
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double s = a[i * n + j];
            for (int k = 0; k < j; ++k) s -= a[i * n + k] * a[j * n + k];
            if (i == j) {
                if (s <= 0.0) {
                    fprintf(stderr, "cholesky pivot %d = %.17g\n", i, s);
                    return 0;
                }
                a[i * n + j] = sqrt(s);
            } else {
                a[i * n + j] = s / a[j * n + j];
            }
        }
        for (int j = i + 1; j < n; ++j) a[i * n + j] = 0.0;
    }
    return 1;
}

int main(void) {
    const int64_t n = 20000;
    const int d = 96;
    const int nq = 40;
    const int k = 32;
    float *base = malloc((size_t)n * d * sizeof(float));
    float *queries = malloc((size_t)nq * d * sizeof(float));
    double *metric = calloc((size_t)d * d, sizeof(double));
    double *factor = calloc((size_t)d * d, sizeof(double));
    double *lower_d = calloc((size_t)d * d, sizeof(double));
    float *lower = malloc((size_t)d * d * sizeof(float));
    int64_t *idx = malloc((size_t)nq * k * sizeof(int64_t));
    double *vals = malloc((size_t)nq * k * sizeof(double));

    for (int64_t i = 0; i < n; ++i) {
        for (int j = 0; j < d; ++j) base[i * d + j] = frand();
    }
    for (int i = 0; i < nq; ++i) {
        for (int j = 0; j < d; ++j) queries[i * d + j] = frand();
    }
    for (int j = 0; j < d; ++j) base[d + j] = base[j];

    for (int i = 0; i < d; ++i) {
        for (int j = 0; j < d; ++j) {
            double s = 0.0;
            for (int l = 0; l < d; ++l) s += (double)frand() * frand();
            factor[i * d + j] = s / sqrt((double)d);
        }
        factor[i * d + i] += 1.0;
    }
    for (int i = 0; i < d; ++i) {
        for (int j = 0; j < d; ++j) {
            double s = 0.0;
            for (int l = 0; l < d; ++l) s += factor[l * d + i] * factor[l * d + j];
            metric[i * d + j] = s;
            lower_d[i * d + j] = s;
        }
    }
    if (!cholesky(lower_d, d)) {
        fprintf(stderr, "self-test metric cholesky failed\n");
        return 2;
    }
    for (int i = 0; i < d * d; ++i) lower[i] = (float)lower_d[i];

    int rc = recall_cosine_topk(base, n, d, queries, nq, k, idx, vals);
    if (rc != 0) {
        fprintf(stderr, "cosine rc=%d: %s\n", rc, recall_last_error());
        return 3;
    }
    for (int i = 0; i < nq; ++i) {
        int64_t ri[k];
        double rv[k];
        reference_cosine(base, n, d, queries + i * d, k, ri, rv);
        for (int j = 0; j < k; ++j) {
            if (idx[i * k + j] != ri[j] || fabs(vals[i * k + j] - rv[j]) > 1e-12) {
                fprintf(stderr, "cosine mismatch q=%d j=%d got=(%lld,%.17g) want=(%lld,%.17g)\n",
                        i, j, (long long)idx[i * k + j], vals[i * k + j],
                        (long long)ri[j], rv[j]);
                return 4;
            }
        }
    }

    rc = recall_mahalanobis_topk(base, n, d, queries, nq, k,
                                 metric, lower, idx, vals);
    if (rc != 0) {
        fprintf(stderr, "maha rc=%d: %s\n", rc, recall_last_error());
        return 5;
    }
    for (int i = 0; i < nq; ++i) {
        int64_t ri[k];
        double rv[k];
        reference_mahalanobis(base, n, d, queries + i * d, metric, k, ri, rv);
        for (int j = 0; j < k; ++j) {
            if (idx[i * k + j] != ri[j] || fabs(vals[i * k + j] - rv[j]) >
                                         1e-11 * (1.0 + fabs(rv[j]))) {
                fprintf(stderr, "maha mismatch q=%d j=%d got=(%lld,%.17g) want=(%lld,%.17g)\n",
                        i, j, (long long)idx[i * k + j], vals[i * k + j],
                        (long long)ri[j], rv[j]);
                return 6;
            }
        }
    }

    fprintf(stdout, "native self-test passed\n");

    for (int j = 0; j < d; ++j) base[j] = 0.0f;
    rc = recall_cosine_topk(base, n, d, queries, 1, k, idx, vals);
    if (rc != -2) {
        fprintf(stderr, "zero-norm validation did not fail: rc=%d %s\n",
                rc, recall_last_error());
        return 7;
    }
    for (int j = 0; j < d; ++j) base[j] = frand();
    queries[0] = NAN;
    rc = recall_cosine_topk(base, n, d, queries, 1, k, idx, vals);
    if (rc != -2) {
        fprintf(stderr, "non-finite validation did not fail: rc=%d %s\n",
                rc, recall_last_error());
        return 8;
    }
    queries[0] = frand();
    rc = recall_cosine_topk(base, n, d, queries, 1, 0, idx, vals);
    if (rc != -2) {
        fprintf(stderr, "invalid-k validation did not fail: rc=%d %s\n",
                rc, recall_last_error());
        return 9;
    }

    free(base);
    free(queries);
    free(metric);
    free(factor);
    free(lower_d);
    free(lower);
    free(idx);
    free(vals);
    return 0;
}
