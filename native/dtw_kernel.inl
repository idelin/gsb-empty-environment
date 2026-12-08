/*
 * Templated banded DTW kernel. Included twice by dtw_core.c with
 * MCDTW_ELEM and MCDTW_NAME defined (double/float).
 *
 * Semantics (must stay line-for-line equivalent to mc_dtw/reference.py):
 *  - Frame distance: sum over channels of |a[i,c] - b[j,c]]| accumulated
 *    in IEEE double in channel order.
 *  - Recurrence D[i,j] = d(i,j) + min(D[i-1,j-1], D[i-1,j], D[i,j-1]).
 *  - Tie priority (strict "<" replacement in this scan order):
 *      0 = diagonal (i-1,j-1) first,
 *      1 = up       (i-1,j)   second (advance sequence A),
 *      2 = left     (i,j-1)   third  (advance sequence B).
 *  - Non-finite handling follows ordinary IEEE comparisons: NaN candidates
 *    never replace a finite incumbent under strict "<", while a NaN
 *    incumbent (first candidate) is retained; NaN frame costs propagate.
 *  - Cutoff pruning turns every non-NaN cell value strictly greater than
 *    cutoff into +Inf. A finished row containing neither a finite value
 *    nor NaN means every frontier cell is pruned/unreachable -> early
 *    abandon with sentinel cost +Inf and truncated=1 (only meaningful
 *    with a finite cutoff; the caller passes +Inf when disabled).
 *  - Workspace: two rolling rows (O(nb) doubles); the compact direction
 *    store used for path reconstruction is O(number of band cells) bytes
 *    and is only allocated when a path is requested.
 */

#ifndef MCDTW_ELEM
#error "MCDTW_ELEM must be defined before including dtw_kernel.inl"
#endif
#ifndef MCDTW_NAME
#error "MCDTW_NAME must be defined before including dtw_kernel.inl"
#endif
#ifndef MCDTW_FRAME_DIST
#error "MCDTW_FRAME_DIST must be defined before including dtw_kernel.inl"
#endif

static int MCDTW_NAME(const MCDTW_ELEM *a, const MCDTW_ELEM *b,
                      int na, int nb, int channels,
                      int window, double cutoff,
                      int want_path,
                      int *path_i, int *path_j, int path_cap,
                      int *path_len_out, int *truncated_out, double *cost_out)
{
    if (a == NULL || b == NULL || cost_out == NULL ||
        path_len_out == NULL || truncated_out == NULL) {
        return MC_DTW_ERR_INVALID_ARG;
    }
    if (na <= 0 || nb <= 0) {
        return MC_DTW_ERR_ZERO_LENGTH;
    }
    if (channels <= 0) {
        return MC_DTW_ERR_CHANNELS;
    }
    if (window < 0) {
        return MC_DTW_ERR_INVALID_ARG;
    }
    if (want_path && (path_i == NULL || path_j == NULL || path_cap < na + nb)) {
        return MC_DTW_ERR_INVALID_ARG;
    }
    *path_len_out = 0;
    /* Structural reachability of the endpoints inside the symmetric band. */
    int length_gap = na - nb;
    if (length_gap < 0) {
        length_gap = -length_gap;
    }
    if (window < length_gap) {
        return MC_DTW_ERR_WINDOW_UNREACHABLE;
    }

    double *prev = (double *)malloc((size_t)(nb + 1) * sizeof(double));
    double *cur = (double *)malloc((size_t)(nb + 1) * sizeof(double));
    int *row_off = NULL;
    unsigned char *dir = NULL;
    if (prev == NULL || cur == NULL) {
        free(prev);
        free(cur);
        return MC_DTW_ERR_NOMEM;
    }

    size_t dir_total = 0;
    if (want_path) {
        row_off = (int *)calloc((size_t)(na + 1), sizeof(int));
        if (row_off == NULL) {
            free(prev);
            free(cur);
            return MC_DTW_ERR_NOMEM;
        }
        size_t off = 0;
        for (int i = 1; i <= na; ++i) {
            int jlo = i - window;
            if (jlo < 1) {
                jlo = 1;
            }
            int jhi = i + window;
            if (jhi > nb) {
                jhi = nb;
            }
            row_off[i] = (int)off;
            off += (size_t)(jhi - jlo + 1);
        }
        dir_total = off;
        dir = (unsigned char *)malloc(dir_total > 0 ? dir_total : 1);
        if (dir == NULL) {
            free(row_off);
            free(prev);
            free(cur);
            return MC_DTW_ERR_NOMEM;
        }
    }

    /* Virtual row i=0: D[0][0] = 0, D[0][j>0] = +Inf. */
    for (int j = 0; j <= nb; ++j) {
        prev[j] = INFINITY;
    }
    prev[0] = 0.0;

    int truncated = 0;
    double final_cost = NAN;

    for (int i = 1; i <= na; ++i) {
        int jlo = i - window;
        if (jlo < 1) {
            jlo = 1;
        }
        int jhi = i + window;
        if (jhi > nb) {
            jhi = nb;
        }

        int prev_lo = (i - 1) - window;
        if (prev_lo < 1) {
            prev_lo = 1;
        }
        int prev_hi = (i - 1) + window;
        if (prev_hi > nb) {
            prev_hi = nb;
        }
        if (i == 1) {
            /* Predecessor is the virtual row 0: only D[0][0] = 0 at col 0. */
            prev_lo = 0;
            prev_hi = 0;
        }

        cur[0] = INFINITY; /* D[i][0] is unreachable for i >= 1. */
        int row_has_finite = 0;
        int row_has_nan = 0;

        const MCDTW_ELEM *a_frame = a + (size_t)(i - 1) * (size_t)channels;

        for (int j = jlo; j <= jhi; ++j) {
            const MCDTW_ELEM *b_frame = b + (size_t)(j - 1) * (size_t)channels;
            double frame_dist = 0.0;
            MCDTW_FRAME_DIST(a_frame, b_frame, channels, frame_dist);

            double diag = (j - 1 >= prev_lo && j - 1 <= prev_hi)
                              ? prev[j - 1]
                              : INFINITY;
            double up = (j >= prev_lo && j <= prev_hi) ? prev[j] : INFINITY;
            double left = (j - 1 >= jlo && j - 1 <= jhi) ? cur[j - 1]
                                                            : INFINITY;

            /* Fixed-priority minimum scan: diag, up, left. */
            double best = diag;
            unsigned char code = 0;
            if (up < best) {
                best = up;
                code = 1;
            }
            if (left < best) {
                best = left;
                code = 2;
            }

            double value = frame_dist + best;
            if (want_path) {
                dir[(size_t)row_off[i] + (size_t)(j - jlo)] = code;
            }

            double stored = value;
            if (!isnan(value) && value > cutoff) {
                stored = INFINITY;
            }
            cur[j] = stored;

            if (isnan(stored)) {
                row_has_nan = 1;
            } else if (!isinf(stored)) {
                row_has_finite = 1;
            }
        }

        double *swap_tmp = prev;
        prev = cur;
        cur = swap_tmp;

        if (!row_has_finite && !row_has_nan) {
            /* Every admissible frontier cell is pruned/unreachable. */
            truncated = 1;
            final_cost = INFINITY;
            goto mcdtw_done;
        }
    }

    /* After the final swap `prev` is row na and prev[nb] is D[na][nb]. */
    final_cost = prev[nb];
    if (isinf(final_cost) && !isnan(final_cost) && cutoff != INFINITY) {
        truncated = 1;
        final_cost = INFINITY;
    }

    if (want_path && !truncated && !isnan(final_cost)) {
        int pi = na;
        int pj = nb;
        int len = 0;
        while (pi >= 1 && pj >= 1) {
            path_i[len] = pi - 1;
            path_j[len] = pj - 1;
            ++len;

            int row_jlo = pi - window;
            if (row_jlo < 1) {
                row_jlo = 1;
            }
            unsigned char code =
                dir[(size_t)row_off[pi] + (size_t)(pj - row_jlo)];
            if (code == 0) {
                --pi;
                --pj;
            } else if (code == 1) {
                --pi;
            } else {
                --pj;
            }
        }
        for (int k = 0; k < len / 2; ++k) {
            int tmp_i = path_i[k];
            path_i[k] = path_i[len - 1 - k];
            path_i[len - 1 - k] = tmp_i;
            int tmp_j = path_j[k];
            path_j[k] = path_j[len - 1 - k];
            path_j[len - 1 - k] = tmp_j;
        }
        *path_len_out = len;
    } else {
        *path_len_out = 0;
    }

mcdtw_done:
    free(prev);
    free(cur);
    free(dir);
    free(row_off);
    *truncated_out = truncated;
    *cost_out = final_cost;
    return MC_DTW_OK;
}
