#include <Accelerate/Accelerate.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#define RECALL_HAS_NEON 1
#else
#define RECALL_HAS_NEON 0
#endif

#define RECALL_EXPORT __attribute__((visibility("default")))

static __thread char recall_error[320];

static int set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(recall_error, sizeof(recall_error), fmt, ap);
    va_end(ap);
    return -2;
}

RECALL_EXPORT
const char *recall_last_error(void) {
    return recall_error;
}

typedef struct {
    double score;
    int64_t index;
} Candidate;

static int compare_cosine(const void *pa, const void *pb) {
    const Candidate *a = (const Candidate *)pa;
    const Candidate *b = (const Candidate *)pb;
    if (a->score > b->score) return -1;
    if (a->score < b->score) return 1;
    if (a->index < b->index) return -1;
    if (a->index > b->index) return 1;
    return 0;
}

static int compare_distance(const void *pa, const void *pb) {
    const Candidate *a = (const Candidate *)pa;
    const Candidate *b = (const Candidate *)pb;
    if (a->score < b->score) return -1;
    if (a->score > b->score) return 1;
    if (a->index < b->index) return -1;
    if (a->index > b->index) return 1;
    return 0;
}

static inline int candidate_better(
        double a_score, int64_t a_index,
        double b_score, int64_t b_index,
        int ascending) {
    if (ascending) {
        if (a_score < b_score) return 1;
        if (a_score > b_score) return 0;
    } else {
        if (a_score > b_score) return 1;
        if (a_score < b_score) return 0;
    }
    return a_index < b_index;
}

static inline void insert_candidate(
        float *keys, int64_t *indices, int *count, int capacity,
        float score, int64_t index, int ascending) {
    int n = *count;
    int lo = 0;
    int hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (candidate_better((double)score, index, (double)keys[mid],
                             indices[mid], ascending)) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    if (lo >= capacity) return;
    if (n < capacity) {
        if (lo < n) {
            memmove(keys + lo + 1, keys + lo, (size_t)(n - lo) * sizeof(float));
            memmove(indices + lo + 1, indices + lo,
                    (size_t)(n - lo) * sizeof(int64_t));
        }
        keys[lo] = score;
        indices[lo] = index;
        *count = n + 1;
    } else {
        if (lo < capacity - 1) {
            int move_count = capacity - lo - 1;
            memmove(keys + lo + 1, keys + lo, (size_t)move_count * sizeof(float));
            memmove(indices + lo + 1, indices + lo,
                    (size_t)move_count * sizeof(int64_t));
        }
        keys[lo] = score;
        indices[lo] = index;
    }
}

static int validate_vectors_and_inverse_norms(
        const float *matrix, int64_t rows, int dim, double *inverse_norms,
        const char *name) {
    for (int64_t r = 0; r < rows; ++r) {
        const float *row = matrix + r * (int64_t)dim;
        double sum = 0.0;
        for (int c = 0; c < dim; ++c) {
            float value = row[c];
            if (!isfinite(value)) {
                return set_error("%s contains a non-finite value at row %lld, column %d",
                                 name, (long long)r, c);
            }
            double d = (double)value;
            sum += d * d;
        }
        if (!(sum > 0.0) || !isfinite(sum)) {
            return set_error("%s row %lld has zero norm", name, (long long)r);
        }
        if (inverse_norms != NULL) {
            inverse_norms[r] = 1.0 / sqrt(sum);
        }
    }
    return 0;
}

static int check_nonzero_vectors(
        const float *matrix, int64_t rows, int dim, const char *name) {
    return validate_vectors_and_inverse_norms(matrix, rows, dim, NULL, name);
}

static int allocate_checked(size_t count, size_t width, void **out) {
    if (width != 0 && count > SIZE_MAX / width) return -1;
    void *p = calloc(count, width);
    if (p == NULL && count != 0) return -1;
    *out = p;
    return 0;
}

static void normalize_rows(
        const float *source, int64_t rows, int dim,
        const double *inverse_norms, float *destination) {
    for (int64_t r = 0; r < rows; ++r) {
        const float *src = source + r * (int64_t)dim;
        float *dst = destination + r * (int64_t)dim;
        double inv = inverse_norms[r];
        for (int c = 0; c < dim; ++c) {
            dst[c] = (float)((double)src[c] * inv);
        }
    }
}

static int choose_blocks(
        int64_t nbase, int64_t nqueries,
        int *base_block, int *query_block) {
    const size_t max_score_elements = (size_t)16 * 1024 * 1024;
    int bb = (nbase > 16384) ? 16384 : (int)nbase;
    int qb = (nqueries > 1024) ? 1024 : (int)nqueries;
    if (bb < 1) bb = 1;
    if (qb < 1) qb = 1;
    while ((size_t)bb * (size_t)qb > max_score_elements) {
        if (qb > 1 && qb >= bb) {
            qb = (qb + 1) / 2;
        } else if (bb > 1) {
            bb = (bb + 1) / 2;
        } else {
            break;
        }
    }
    *base_block = bb;
    *query_block = qb;
    return 0;
}

static void score_cosine_rows(
        const float *scores, int64_t actual_queries, int64_t actual_base,
        int64_t base_offset, int capacity,
        float *top_scores, int64_t *top_indices, int *top_counts,
        int64_t max_base_index) {
    for (int64_t qi = 0; qi < actual_queries; ++qi) {
        float *keys = top_scores + qi * (int64_t)capacity;
        int64_t *ids = top_indices + qi * (int64_t)capacity;
        int count = top_counts[qi];
        const float *row = scores + qi * actual_base;
        int64_t j = 0;

        while (j < actual_base && count < capacity) {
            insert_candidate(keys, ids, &count, capacity,
                             row[j], base_offset + j, 0);
            ++j;
        }

        if (count == capacity && j < actual_base) {
            float threshold = keys[capacity - 1];
#if RECALL_HAS_NEON
            for (; j + 16 <= actual_base; j += 16) {
                float32x4_t s0 = vld1q_f32(row + j);
                float32x4_t s1 = vld1q_f32(row + j + 4);
                float32x4_t s2 = vld1q_f32(row + j + 8);
                float32x4_t s3 = vld1q_f32(row + j + 12);
                float32x4_t m01 = vmaxq_f32(s0, s1);
                float32x4_t m23 = vmaxq_f32(s2, s3);
                float32x4_t m = vmaxq_f32(m01, m23);
                if (vmaxvq_f32(m) >= threshold) {
                    for (int k = 0; k < 16; ++k) {
                        float score = row[j + k];
                        if (score >= threshold) {
                            insert_candidate(keys, ids, &count, capacity,
                                             score, base_offset + j + k, 0);
                            threshold = keys[capacity - 1];
                        }
                    }
                }
            }
#endif
            for (; j < actual_base; ++j) {
                float score = row[j];
                if (score >= threshold) {
                    int64_t index = base_offset + j;
                    if (index <= max_base_index) {
                        insert_candidate(keys, ids, &count, capacity,
                                         score, index, 0);
                        threshold = keys[capacity - 1];
                    }
                }
            }
        } else if (j < actual_base) {
            for (; j < actual_base; ++j) {
                insert_candidate(keys, ids, &count, capacity,
                                 row[j], base_offset + j, 0);
            }
        }
        top_counts[qi] = count;
    }
}

static void score_distance_rows(
        const float *scores, const double *query_quadratic,
        const double *base_quadratic, int64_t actual_queries,
        int64_t actual_base, int64_t base_offset, int capacity,
        float *top_scores, int64_t *top_indices, int *top_counts,
        int *nonfinite_score) {
    for (int64_t qi = 0; qi < actual_queries; ++qi) {
        float *keys = top_scores + qi * (int64_t)capacity;
        int64_t *ids = top_indices + qi * (int64_t)capacity;
        int count = top_counts[qi];
        const float *row = scores + qi * actual_base;
        double qq = query_quadratic[qi];
        int64_t j = 0;

        while (j < actual_base && count < capacity) {
            double distance = qq + base_quadratic[j] - 2.0 * (double)row[j];
            if (!isfinite(distance)) {
                *nonfinite_score = 1;
                return;
            }
            if (distance < 0.0) distance = 0.0;
            insert_candidate(keys, ids, &count, capacity,
                             (float)distance, base_offset + j, 1);
            ++j;
        }

        if (count == capacity && j < actual_base) {
            float threshold = keys[capacity - 1];
#if RECALL_HAS_NEON
            for (; j + 16 <= actual_base; j += 16) {
                float32x4_t s0 = vld1q_f32(row + j);
                float32x4_t s1 = vld1q_f32(row + j + 4);
                float32x4_t s2 = vld1q_f32(row + j + 8);
                float32x4_t s3 = vld1q_f32(row + j + 12);
                float32x4_t m01 = vminq_f32(s0, s1);
                float32x4_t m23 = vminq_f32(s2, s3);
                float32x4_t m = vminq_f32(m01, m23);
                if (vminvq_f32(m) <= threshold) {
                    for (int k = 0; k < 16; ++k) {
                        double distance =
                            qq + base_quadratic[j + k] - 2.0 * (double)row[j + k];
                        if (!isfinite(distance)) {
                            *nonfinite_score = 1;
                            return;
                        }
                        if (distance < 0.0) distance = 0.0;
                        if ((float)distance <= threshold) {
                            insert_candidate(keys, ids, &count, capacity,
                                             (float)distance,
                                             base_offset + j + k, 1);
                            threshold = keys[capacity - 1];
                        }
                    }
                }
            }
#endif
            for (; j < actual_base; ++j) {
                double distance = qq + base_quadratic[j] - 2.0 * (double)row[j];
                if (!isfinite(distance)) {
                    *nonfinite_score = 1;
                    return;
                }
                if (distance < 0.0) distance = 0.0;
                if ((float)distance <= threshold) {
                    insert_candidate(keys, ids, &count, capacity,
                                     (float)distance, base_offset + j, 1);
                    threshold = keys[capacity - 1];
                }
            }
        } else if (j < actual_base) {
            for (; j < actual_base; ++j) {
                double distance = qq + base_quadratic[j] - 2.0 * (double)row[j];
                if (!isfinite(distance)) {
                    *nonfinite_score = 1;
                    return;
                }
                if (distance < 0.0) distance = 0.0;
                insert_candidate(keys, ids, &count, capacity,
                                 (float)distance, base_offset + j, 1);
            }
        }
        top_counts[qi] = count;
    }
}

RECALL_EXPORT
int recall_cosine_topk(
        const float *base, int64_t nbase, int dim,
        const float *queries, int64_t nqueries, int k,
        int64_t *out_indices, double *out_scores) {
    int status = 0;
    if (base == NULL || queries == NULL || out_indices == NULL ||
        out_scores == NULL || nbase <= 0 || nqueries <= 0 ||
        dim <= 0 || k <= 0 || k > nbase) {
        return set_error("invalid native cosine arguments");
    }
    if ((size_t)nbase > SIZE_MAX / (size_t)dim ||
        (size_t)nqueries > SIZE_MAX / (size_t)dim) {
        return set_error("input dimensions are too large");
    }

    double *base_inverse = NULL;
    double *query_inverse = NULL;
    float *normalized_queries = NULL;
    float *normalized_base_block = NULL;
    float *scores = NULL;
    float *top_scores = NULL;
    int64_t *top_indices = NULL;
    int *top_counts = NULL;
    Candidate *candidates = NULL;

    int capacity = k;
    if ((int64_t)capacity < nbase) {
        int64_t extra = (k < 64) ? 64 : (int64_t)k * 2;
        int64_t wanted = (int64_t)k + extra;
        capacity = (wanted < nbase) ? (int)wanted : (int)nbase;
    }

    if (allocate_checked((size_t)nbase, sizeof(double),
                         (void **)&base_inverse) != 0) {
        status = -1; goto cleanup;
    }
    status = validate_vectors_and_inverse_norms(
        base, nbase, dim, base_inverse, "base vectors");
    if (status != 0) goto cleanup;

    if (allocate_checked((size_t)nqueries, sizeof(double),
                         (void **)&query_inverse) != 0) {
        status = -1; goto cleanup;
    }
    status = validate_vectors_and_inverse_norms(
        queries, nqueries, dim, query_inverse, "query vectors");
    if (status != 0) goto cleanup;

    if (allocate_checked((size_t)nqueries * (size_t)dim, sizeof(float),
                         (void **)&normalized_queries) != 0) {
        status = -1; goto cleanup;
    }
    normalize_rows(queries, nqueries, dim, query_inverse, normalized_queries);

    int bb, qb;
    choose_blocks(nbase, nqueries, &bb, &qb);
    if (allocate_checked((size_t)bb * (size_t)dim, sizeof(float),
                         (void **)&normalized_base_block) != 0 ||
        allocate_checked((size_t)bb * (size_t)qb, sizeof(float),
                         (void **)&scores) != 0 ||
        allocate_checked((size_t)nqueries * (size_t)capacity, sizeof(float),
                         (void **)&top_scores) != 0 ||
        allocate_checked((size_t)nqueries * (size_t)capacity, sizeof(int64_t),
                         (void **)&top_indices) != 0 ||
        allocate_checked((size_t)nqueries, sizeof(int),
                         (void **)&top_counts) != 0 ||
        allocate_checked((size_t)capacity, sizeof(Candidate),
                         (void **)&candidates) != 0) {
        status = -1; goto cleanup;
    }

    for (int64_t b0 = 0; b0 < nbase; b0 += bb) {
        int bn = (nbase - b0 < bb) ? (int)(nbase - b0) : bb;
        normalize_rows(base + b0 * (int64_t)dim, bn, dim,
                       base_inverse + b0, normalized_base_block);
        for (int64_t q0 = 0; q0 < nqueries; q0 += qb) {
            int qn = (nqueries - q0 < qb) ? (int)(nqueries - q0) : qb;
            cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                        qn, bn, dim, 1.0f,
                        normalized_queries + q0 * (int64_t)dim, dim,
                        normalized_base_block, dim,
                        0.0f, scores, bn);
            score_cosine_rows(scores, qn, bn, b0, capacity,
                              top_scores + q0 * (int64_t)capacity,
                              top_indices + q0 * (int64_t)capacity,
                              top_counts + q0, nbase - 1);
        }
    }

    for (int64_t q = 0; q < nqueries; ++q) {
        int count = top_counts[q];
        float *keys = top_scores + q * (int64_t)capacity;
        int64_t *ids = top_indices + q * (int64_t)capacity;
        const float *qrow = queries + q * (int64_t)dim;
        for (int c = 0; c < count; ++c) {
            int64_t b = ids[c];
            const float *brow = base + b * (int64_t)dim;
            double dot = 0.0;
            for (int j = 0; j < dim; ++j) {
                dot += (double)brow[j] * (double)qrow[j];
            }
            double value = dot * base_inverse[b] * query_inverse[q];
            if (value > 1.0) value = 1.0;
            if (value < -1.0) value = -1.0;
            if (value == 0.0) value = 0.0;
            candidates[c].score = value;
            candidates[c].index = b;
        }
        qsort(candidates, (size_t)count, sizeof(Candidate), compare_cosine);
        for (int c = 0; c < k; ++c) {
            out_indices[q * (int64_t)k + c] = candidates[c].index;
            out_scores[q * (int64_t)k + c] = candidates[c].score;
        }
    }

cleanup:
    free(base_inverse);
    free(query_inverse);
    free(normalized_queries);
    free(normalized_base_block);
    free(scores);
    free(top_scores);
    free(top_indices);
    free(top_counts);
    free(candidates);
    if (status == -1) {
        return set_error("native memory allocation failed");
    }
    return status;
}

RECALL_EXPORT
int recall_mahalanobis_topk(
        const float *base, int64_t nbase, int dim,
        const float *queries, int64_t nqueries, int k,
        const double *metric, const float *cholesky_lower,
        int64_t *out_indices, double *out_scores) {
    int status = 0;
    int nonfinite_score = 0;
    if (base == NULL || queries == NULL || metric == NULL ||
        cholesky_lower == NULL || out_indices == NULL || out_scores == NULL ||
        nbase <= 0 || nqueries <= 0 || dim <= 0 || k <= 0 || k > nbase) {
        return set_error("invalid native Mahalanobis arguments");
    }
    if ((size_t)nbase > SIZE_MAX / (size_t)dim ||
        (size_t)nqueries > SIZE_MAX / (size_t)dim ||
        (size_t)dim > SIZE_MAX / (size_t)dim) {
        return set_error("input dimensions are too large");
    }

    float *transformed_queries = NULL;
    float *transformed_base_block = NULL;
    float *scores = NULL;
    float *top_scores = NULL;
    int64_t *top_indices = NULL;
    int *top_counts = NULL;
    double *query_quadratic = NULL;
    double *base_quadratic = NULL;
    Candidate *candidates = NULL;

    int capacity = k;
    if ((int64_t)capacity < nbase) {
        int64_t wanted = (int64_t)k + 32;
        if (wanted > (int64_t)k * 2) wanted = (int64_t)k * 2;
        capacity = (wanted < nbase) ? (int)wanted : (int)nbase;
    }

    status = check_nonzero_vectors(base, nbase, dim, "base vectors");
    if (status != 0) goto cleanup;
    status = check_nonzero_vectors(queries, nqueries, dim, "query vectors");
    if (status != 0) goto cleanup;

    if (allocate_checked((size_t)nqueries * (size_t)dim, sizeof(float),
                         (void **)&transformed_queries) != 0 ||
        allocate_checked((size_t)nqueries, sizeof(double),
                         (void **)&query_quadratic) != 0) {
        status = -1; goto cleanup;
    }
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                (int)nqueries, dim, dim, 1.0f,
                queries, dim, cholesky_lower, dim,
                0.0f, transformed_queries, dim);
    for (int64_t q = 0; q < nqueries; ++q) {
        double sum = 0.0;
        const float *row = transformed_queries + q * (int64_t)dim;
        for (int j = 0; j < dim; ++j) {
            double value = (double)row[j];
            if (!isfinite(value)) {
                status = -3;
                set_error("Mahalanobis query transform overflowed float32");
                goto cleanup;
            }
            sum += value * value;
        }
        if (!isfinite(sum)) {
            status = -3;
            set_error("Mahalanobis query quadratic overflowed");
            goto cleanup;
        }
        query_quadratic[q] = sum;
    }

    int bb, qb;
    choose_blocks(nbase, nqueries, &bb, &qb);
    if (allocate_checked((size_t)bb * (size_t)dim, sizeof(float),
                         (void **)&transformed_base_block) != 0 ||
        allocate_checked((size_t)bb * (size_t)qb, sizeof(float),
                         (void **)&scores) != 0 ||
        allocate_checked((size_t)nqueries * (size_t)capacity, sizeof(float),
                         (void **)&top_scores) != 0 ||
        allocate_checked((size_t)nqueries * (size_t)capacity, sizeof(int64_t),
                         (void **)&top_indices) != 0 ||
        allocate_checked((size_t)nqueries, sizeof(int),
                         (void **)&top_counts) != 0 ||
        allocate_checked((size_t)bb, sizeof(double),
                         (void **)&base_quadratic) != 0 ||
        allocate_checked((size_t)capacity, sizeof(Candidate),
                         (void **)&candidates) != 0) {
        status = -1; goto cleanup;
    }

    for (int64_t b0 = 0; b0 < nbase; b0 += bb) {
        int bn = (nbase - b0 < bb) ? (int)(nbase - b0) : bb;
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                    bn, dim, dim, 1.0f,
                    base + b0 * (int64_t)dim, dim,
                    cholesky_lower, dim,
                    0.0f, transformed_base_block, dim);
        for (int b = 0; b < bn; ++b) {
            double sum = 0.0;
            const float *row = transformed_base_block + (int64_t)b * dim;
            for (int j = 0; j < dim; ++j) {
                double value = (double)row[j];
                if (!isfinite(value)) {
                    status = -3;
                    set_error("Mahalanobis base transform overflowed float32");
                    goto cleanup;
                }
                sum += value * value;
            }
            if (!isfinite(sum)) {
                status = -3;
                set_error("Mahalanobis base quadratic overflowed");
                goto cleanup;
            }
            base_quadratic[b] = sum;
        }
        for (int64_t q0 = 0; q0 < nqueries; q0 += qb) {
            int qn = (nqueries - q0 < qb) ? (int)(nqueries - q0) : qb;
            cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                        qn, bn, dim, 1.0f,
                        transformed_queries + q0 * (int64_t)dim, dim,
                        transformed_base_block, dim,
                        0.0f, scores, bn);
            score_distance_rows(scores, query_quadratic + q0, base_quadratic,
                                qn, bn, b0, capacity,
                                top_scores + q0 * (int64_t)capacity,
                                top_indices + q0 * (int64_t)capacity,
                                top_counts + q0, &nonfinite_score);
            if (nonfinite_score) {
                status = -3;
                set_error("Mahalanobis score overflowed float32");
                goto cleanup;
            }
        }
    }

    for (int64_t q = 0; q < nqueries; ++q) {
        int count = top_counts[q];
        int64_t *ids = top_indices + q * (int64_t)capacity;
        const float *qrow = queries + q * (int64_t)dim;
        for (int c = 0; c < count; ++c) {
            int64_t b = ids[c];
            const float *brow = base + b * (int64_t)dim;
            double value = 0.0;
            for (int i = 0; i < dim; ++i) {
                double diff = (double)brow[i] - (double)qrow[i];
                double transformed = 0.0;
                const double *mrow = metric + (int64_t)i * dim;
                for (int j = 0; j < dim; ++j) {
                    transformed += mrow[j] *
                        ((double)brow[j] - (double)qrow[j]);
                }
                value += diff * transformed;
            }
            if (!isfinite(value)) {
                status = -3;
                set_error("Mahalanobis double-precision rescore overflowed");
                goto cleanup;
            }
            if (value < 0.0) value = 0.0;
            if (value == 0.0) value = 0.0;
            candidates[c].score = value;
            candidates[c].index = b;
        }
        qsort(candidates, (size_t)count, sizeof(Candidate), compare_distance);
        for (int c = 0; c < k; ++c) {
            out_indices[q * (int64_t)k + c] = candidates[c].index;
            out_scores[q * (int64_t)k + c] = candidates[c].score;
        }
    }

cleanup:
    free(transformed_queries);
    free(transformed_base_block);
    free(scores);
    free(top_scores);
    free(top_indices);
    free(top_counts);
    free(query_quadratic);
    free(base_quadratic);
    free(candidates);
    if (status == -1) {
        return set_error("native memory allocation failed");
    }
    return status;
}
