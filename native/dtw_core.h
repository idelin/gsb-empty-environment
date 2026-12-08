/*
 * mc_dtw - native multichannel banded DTW kernel (C11, no external deps).
 *
 * This header is the pure-C numeric core shared by the CPython extension
 * glue (_mc_dtw_native.c) and the standalone C verification harness.
 * It has no Python dependency and operates on row-major float buffers
 * with shape (length, channels).
 */
#ifndef MC_DTW_CORE_H
#define MC_DTW_CORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MC_DTW_OK = 0,
    MC_DTW_ERR_INVALID_ARG = 1,
    MC_DTW_ERR_ZERO_LENGTH = 2,
    MC_DTW_ERR_WINDOW_UNREACHABLE = 3,
    MC_DTW_ERR_CHANNELS = 4,
    MC_DTW_ERR_NOMEM = 5
};

/*
 * Compute one symmetric Sakoe-Chiba banded DTW alignment.
 *
 * a, b       : row-major sequences, a has na frames, b has nb frames,
 *              both with `channels` interleaved channels per frame.
 * window     : symmetric offset cap w; a cell (i, j) (0-based frame
 *              indices) is admissible iff |i - j| <= w.  Pass a value
 *              >= max(na, nb) - 1 for the unconstrained full grid.
 * cutoff     : accumulated-cost truncation threshold.  Non-NaN cell
 *              costs greater than cutoff are pruned to +infinity and a
 *              row with no finite/NaN cell triggers early abandon.
 *              Pass +INFINITY (or a huge value) to disable truncation.
 * want_path  : nonzero reconstructs the fixed-priority alignment path.
 * path_i/j   : caller-owned arrays of capacity >= na + nb (only used when
 *              want_path != 0 and the result is a finite exact cost).
 * path_len   : receives the number of path vertices (0 when unavailable).
 * truncated  : receives 1 when cutoff early-abandonment produced an
 *              infinite sentinel cost, else 0.
 * cost       : receives the minimum alignment cost (IEEE double; NaN and
 *              +/-Inf propagate per the contract).
 *
 * Returns MC_DTW_OK on success (including truncated/non-finite results),
 * or an MC_DTW_ERR_* validation/allocation code.
 */
int mcdtw_pair_f64(const double *a, const double *b,
                   int na, int nb, int channels,
                   int window, double cutoff,
                   int want_path,
                   int *path_i, int *path_j, int path_cap,
                   int *path_len, int *truncated, double *cost);

int mcdtw_pair_f32(const float *a, const float *b,
                   int na, int nb, int channels,
                   int window, double cutoff,
                   int want_path,
                   int *path_i, int *path_j, int path_cap,
                   int *path_len, int *truncated, double *cost);

/* Human-readable message for an MC_DTW_ERR_* code. */
const char *mcdtw_strerror(int code);

#ifdef __cplusplus
}
#endif

#endif /* MC_DTW_CORE_H */
