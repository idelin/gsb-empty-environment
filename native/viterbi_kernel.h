#ifndef VITERBI_KERNEL_H
#define VITERBI_KERNEL_H

#include <stdint.h>
#include <stddef.h>

#define VIT_OK 0
#define VIT_ERR_MEMORY 1
#define VIT_ERR_INVALID 2

typedef struct {
  const double *emission;   /* T*K row-major, emission[t*K + state] */
  size_t T;
  size_t K;
  const double *initial;    /* K entries */
  /* dense: trans[from*K + to]; sparse CSR: column index per destination */
  int sparse;
  const double *trans_data;
  const int32_t *trans_indices;
  const int32_t *trans_indptr;
  int32_t *path;            /* T entries, caller-allocated */
  double *score_out;        /* one entry */
} vit_job;

/*
 * Exact Viterbi for one sequence.
 * Scratch buffers (score/next of length K, backpointers of length T*K)
 * are caller-provided so repeated jobs never reallocate on the hot path.
 */
int vit_run(const vit_job *job,
            double *score_buf,
            double *next_buf,
            double *colbest_buf,
            int32_t *backptr_buf);

#endif
