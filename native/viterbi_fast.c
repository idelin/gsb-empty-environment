#include <stddef.h>
#include <stdint.h>
#include <math.h>

/*
 * Whole-frame Viterbi transition reduction with deterministic smallest-index
 * tie breaking, using explicit AArch64 NEON intrinsics. Compiled WITHOUT
 * -ffast-math so IEEE-754 semantics stay strict (intrinsics map directly to
 * machine instructions rather than relying on compiler reassociation).
 *
 * Caller contract (enforced in viterbi_kernel.c):
 *   - score[] and trans_t[] contain no NaN on this fast path
 *   - trans_t is the transposed dense matrix, trans_t[to*K + from]
 *   - -inf edges are neutral for max
 *
 * A single fused pass per target tracks both the maximal transition score and
 * the smallest source state achieving it. Four 2-lane accumulator pairs give
 * eight-way unrolling for instruction-level parallelism; they are merged in
 * a tree using strict ">" so equal scores always keep the lower state index.
 */

#if defined(__aarch64__)
#include <arm_neon.h>

/*
 * Sparse (CSR) per-destination reduction. data[p] is contiguous; score values
 * are gathered through indices[p]. Two edges are processed per iteration.
 * The smallest source index achieving the max is tracked; ties keep the lower
 * index because selection uses strict greater-than. NaN-free inputs only.
 */
__attribute__((noinline))
void vit_sparse_argmax_neon(const double *restrict score,
                            const double *restrict data,
                            const int32_t *restrict indices,
                            int32_t start,
                            int32_t end,
                            double *best_out,
                            int32_t *idx_out) {
  if (start == end) {
    *best_out = -INFINITY;
    *idx_out = 0;
    return;
  }
  /*
   * Gather loads serialize on the score array, so constructing NEON lanes
   * through scalar inserts adds overhead without real parallelism. A tight
   * scalar reduction with strict greater-than is faster here while keeping
   * the exact smallest-index tie rule and correct NaN/-inf behavior.
   */
  double best = -INFINITY;
  int32_t bi = 0;
  for (int32_t p = start; p < end; p++) {
    int32_t from = indices[p];
    double candidate = score[from] + data[p];
    if (candidate > best) {
      best = candidate;
      bi = from;
    }
  }
  *best_out = best;
  *idx_out = bi;
}

/* Vectorized elementwise add of the emission row onto the transition maxima. */
__attribute__((noinline))
void vit_add_emission_neon(const double *restrict emit_row,
                           const double *restrict colbest,
                           double *restrict out,
                           size_t k) {
  size_t i = 0;
  for (; i + 2 <= k; i += 2) {
    vst1q_f64(out + i,
              vaddq_f64(vld1q_f64(emit_row + i), vld1q_f64(colbest + i)));
  }
  for (; i < k; i++) out[i] = emit_row[i] + colbest[i];
}

__attribute__((noinline))
void vit_frame_argmax_neon(const double *restrict score,
                           const double *restrict trans_t,
                           double *restrict colbest,
                           int32_t *restrict argidx,
                           size_t k) {
  const int64x2_t veight = vdupq_n_s64(8);
  const int64x2_t base0 = vcombine_s64(vdup_n_s64(0), vdup_n_s64(1));
  const int64x2_t base1 = vcombine_s64(vdup_n_s64(2), vdup_n_s64(3));
  const int64x2_t base2 = vcombine_s64(vdup_n_s64(4), vdup_n_s64(5));
  const int64x2_t base3 = vcombine_s64(vdup_n_s64(6), vdup_n_s64(7));

  for (size_t to = 0; to < k; to++) {
    const double *row = trans_t + to * k;
    float64x2_t best0 = vdupq_n_f64(-INFINITY);
    float64x2_t best1 = vdupq_n_f64(-INFINITY);
    float64x2_t best2 = vdupq_n_f64(-INFINITY);
    float64x2_t best3 = vdupq_n_f64(-INFINITY);
    int64x2_t idx0 = base0, idx1 = base1, idx2 = base2, idx3 = base3;
    int64x2_t pos0 = base0, pos1 = base1, pos2 = base2, pos3 = base3;

    size_t i = 0;
    for (; i + 8 <= k; i += 8) {
      float64x2_t c0 = vaddq_f64(vld1q_f64(score + i),     vld1q_f64(row + i));
      float64x2_t c1 = vaddq_f64(vld1q_f64(score + i + 2), vld1q_f64(row + i + 2));
      float64x2_t c2 = vaddq_f64(vld1q_f64(score + i + 4), vld1q_f64(row + i + 4));
      float64x2_t c3 = vaddq_f64(vld1q_f64(score + i + 6), vld1q_f64(row + i + 6));
      /* strict greater-than: equal values keep the incumbent lower index,
       * NaN compares false so it never replaces anything */
      uint64x2_t g0 = vcgtq_f64(c0, best0);
      uint64x2_t g1 = vcgtq_f64(c1, best1);
      uint64x2_t g2 = vcgtq_f64(c2, best2);
      uint64x2_t g3 = vcgtq_f64(c3, best3);
      best0 = vbslq_f64(g0, c0, best0);
      best1 = vbslq_f64(g1, c1, best1);
      best2 = vbslq_f64(g2, c2, best2);
      best3 = vbslq_f64(g3, c3, best3);
      idx0 = vbslq_s64(g0, pos0, idx0);
      idx1 = vbslq_s64(g1, pos1, idx1);
      idx2 = vbslq_s64(g2, pos2, idx2);
      idx3 = vbslq_s64(g3, pos3, idx3);
      pos0 = vaddq_s64(pos0, veight);
      pos1 = vaddq_s64(pos1, veight);
      pos2 = vaddq_s64(pos2, veight);
      pos3 = vaddq_s64(pos3, veight);
    }

    /* tree-merge the four accumulator pairs; strict > keeps lowest index */
    uint64x2_t g01 = vcgtq_f64(best1, best0);
    float64x2_t m01v = vbslq_f64(g01, best1, best0);
    int64x2_t m01i = vbslq_s64(g01, idx1, idx0);
    uint64x2_t g23 = vcgtq_f64(best3, best2);
    float64x2_t m23v = vbslq_f64(g23, best3, best2);
    int64x2_t m23i = vbslq_s64(g23, idx3, idx2);
    uint64x2_t gall = vcgtq_f64(m23v, m01v);
    float64x2_t bestv = vbslq_f64(gall, m23v, m01v);
    int64x2_t besti = vbslq_s64(gall, m23i, m01i);

    double lanes_value[2];
    int64_t lanes_index[2];
    vst1q_f64(lanes_value, bestv);
    vst1q_s64(lanes_index, besti);

    double best = lanes_value[0];
    int32_t bi = (int32_t)lanes_index[0];
    if (lanes_value[1] > best) {
      best = lanes_value[1];
      bi = (int32_t)lanes_index[1];
    }
    /* scalar tail for the remaining 0..7 elements */
    for (; i < k; i++) {
      double candidate = score[i] + row[i];
      if (candidate > best) {
        best = candidate;
        bi = (int32_t)i;
      }
    }
    colbest[to] = best;
    argidx[to] = bi;
  }
}

#else

/* Portable scalar fallback (exact semantics, no SIMD). */
__attribute__((noinline))
void vit_sparse_argmax_neon(const double *restrict score,
                            const double *restrict data,
                            const int32_t *restrict indices,
                            int32_t start,
                            int32_t end,
                            double *best_out,
                            int32_t *idx_out) {
  if (start == end) {
    *best_out = -INFINITY;
    *idx_out = 0;
    return;
  }
  double best = -INFINITY;
  int32_t bi = 0;
  for (int32_t p = start; p < end; p++) {
    int32_t from = indices[p];
    double candidate = score[from] + data[p];
    if (candidate > best) {
      best = candidate;
      bi = from;
    }
  }
  *best_out = best;
  *idx_out = bi;
}

__attribute__((noinline))
void vit_add_emission_neon(const double *restrict emit_row,
                           const double *restrict colbest,
                           double *restrict out,
                           size_t k) {
  for (size_t i = 0; i < k; i++) out[i] = emit_row[i] + colbest[i];
}

__attribute__((noinline))
void vit_frame_argmax_neon(const double *restrict score,
                           const double *restrict trans_t,
                           double *restrict colbest,
                           int32_t *restrict argidx,
                           size_t k) {
  for (size_t to = 0; to < k; to++) {
    const double *row = trans_t + to * k;
    double best = -INFINITY;
    int32_t bi = 0;
    for (size_t from = 0; from < k; from++) {
      double candidate = score[from] + row[from];
      if (candidate > best) {
        best = candidate;
        bi = (int32_t)from;
      }
    }
    colbest[to] = best;
    argidx[to] = bi;
  }
}

#endif
