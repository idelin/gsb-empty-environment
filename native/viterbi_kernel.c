#include "viterbi_kernel.h"
#include <math.h>
#include <string.h>

void vit_frame_argmax_neon(const double *restrict score,
                           const double *restrict trans_t,
                           double *restrict colbest,
                           int32_t *restrict argidx,
                           size_t k);
void vit_add_emission_neon(const double *restrict emit_row,
                           const double *restrict colbest,
                           double *restrict out,
                           size_t k);
void vit_sparse_argmax_neon(const double *restrict score,
                            const double *restrict data,
                            const int32_t *restrict indices,
                            int32_t start,
                            int32_t end,
                            double *best_out,
                            int32_t *idx_out);

__attribute__((noinline))
static int contains_nan(const double *buf, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (isnan(buf[i])) return 1;
  }
  return 0;
}

/* Strict smallest-index argmax over contiguous arrays. Strict ">" means:
 * ties keep the lowest index, NaN never wins, all -inf rows return index 0. */
static double strict_argmax_dense(const double *score, const double *row,
                                  size_t k, int32_t *best_from) {
  /* Mirror the reference: seed at -inf so NaN (which is never > -inf)
   * cannot become the incumbent; retain index 0 when nothing is reachable. */
  double best = -INFINITY;
  int32_t idx = 0;
  for (size_t i = 0; i < k; i++) {
    double candidate = score[i] + row[i];
    if (candidate > best) {
      best = candidate;
      idx = (int32_t)i;
    }
  }
  *best_from = idx;
  return best;
}

static double strict_argmax_sparse(const double *score, const double *data,
                                   const int32_t *indices, int32_t start,
                                   int32_t end, int32_t *best_from) {
  if (start == end) {
    *best_from = 0;
    return -INFINITY;
  }
  double best = -INFINITY;
  int32_t idx = 0;
  for (int32_t p = start; p < end; p++) {
    int32_t from = indices[p];
    double candidate = score[from] + data[p];
    if (candidate > best) {
      best = candidate;
      idx = from;
    }
  }
  *best_from = idx;
  return best;
}

int vit_run(const vit_job *job,
            double *score_buf,
            double *next_buf,
            double *colbest_buf,
            int32_t *backptr_buf) {
  const size_t K = job->K;
  const size_t T = job->T;
  const double *emission = job->emission;
  const double *initial = job->initial;

  for (size_t s = 0; s < K; s++) {
    score_buf[s] = initial[s] + emission[s];
  }

  int trans_has_nan;
  if (!job->sparse) {
    trans_has_nan = contains_nan(job->trans_data, K * K);
  } else {
    trans_has_nan = contains_nan(job->trans_data,
                                 (size_t)job->trans_indptr[K]);
  }

  for (size_t t = 1; t < T; t++) {
    const double *emit_row = emission + t * K;
    int32_t *bp_row = backptr_buf + (t - 1) * K;
    const int score_has_nan = contains_nan(score_buf, K);
    const int emit_has_nan = contains_nan(emit_row, K);
    const int strict_frame = score_has_nan || emit_has_nan || trans_has_nan;

    if (!job->sparse) {
      const double *trans = job->trans_data; /* transposed [to*K + from] */
      if (!strict_frame) {
        vit_frame_argmax_neon(score_buf, trans, colbest_buf, bp_row, K);
        vit_add_emission_neon(emit_row, colbest_buf, next_buf, K);
      } else {
        /* NaN-bearing frame: strict scalar path everywhere. The reference
         * implementation seeds each reduction with its first candidate
         * (which may itself be NaN) and uses strict ">", so reproducing it
         * exactly requires the same scalar evaluation order. */
        for (size_t to = 0; to < K; to++) {
          const double *row = trans + to * K;
          int32_t best_from;
          double best_score = strict_argmax_dense(score_buf, row, K, &best_from);
          next_buf[to] = emit_row[to] + best_score;
          bp_row[to] = best_from;
        }
      }
    } else {
      const double *data = job->trans_data;
      const int32_t *indices = job->trans_indices;
      const int32_t *indptr = job->trans_indptr;
      if (!strict_frame) {
        for (size_t to = 0; to < K; to++) {
          int32_t start = indptr[to];
          int32_t end = indptr[to + 1];
          double best_score;
          int32_t best_from;
          vit_sparse_argmax_neon(score_buf, data, indices, start, end,
                                 &best_score, &best_from);
          next_buf[to] = emit_row[to] + best_score;
          bp_row[to] = best_from;
        }
      } else {
        for (size_t to = 0; to < K; to++) {
          int32_t start = indptr[to];
          int32_t end = indptr[to + 1];
          int32_t best_from;
          double best_score = strict_argmax_sparse(score_buf, data, indices,
                                                   start, end, &best_from);
          next_buf[to] = emit_row[to] + best_score;
          bp_row[to] = best_from;
        }
      }
    }

    /* swap buffers instead of copying; the next frame reads score_buf */
    double *tmp = score_buf;
    score_buf = next_buf;
    next_buf = tmp;
  }

  double best_final = score_buf[0];
  size_t best_state = 0;
  for (size_t s = 1; s < K; s++) {
    if (score_buf[s] > best_final) {
      best_final = score_buf[s];
      best_state = s;
    }
  }

  job->path[T - 1] = (int32_t)best_state;
  for (size_t t = T - 1; t >= 1; t--) {
    job->path[t - 1] = backptr_buf[(t - 1) * K + job->path[t]];
  }
  *job->score_out = best_final;
  return VIT_OK;
}
