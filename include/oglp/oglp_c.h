/*
 * oglp_c.h — Stable C ABI for the zero-dependency overlapping group-lasso
 * proximal operator and dual certificates.  C++20 implementation behind it.
 *
 * Layout contract (CSR, group-major):
 *   group_offset has G+1 entries; group g uses indices
 *     group_indices[group_offset[g] .. group_offset[g+1])
 *   M = group_offset[G] is the total number of group occurrences.
 *   lambda_out has M doubles; lambda_out[group_offset[g]+j] is the local dual
 *   coordinate paired with group_indices[group_offset[g]+j].
 */
#ifndef OGLP_C_H
#define OGLP_C_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(OGLP_BUILD_SHARED)
#define OGLP_API __declspec(dllexport)
#else
#define OGLP_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum oglp_status {
    OGLP_OK = 0,
    OGLP_NOT_CONFIGURED = 1,
    OGLP_NULL_POINTER = 2,
    OGLP_INVALID_N = 3,
    OGLP_INVALID_GROUP_COUNT = 4,
    OGLP_BAD_OFFSET = 5,
    OGLP_INDEX_OUT_OF_RANGE = 6,
    OGLP_NON_FINITE_INPUT = 7,
    OGLP_NEGATIVE_WEIGHT = 8,
    OGLP_SIZE_MISMATCH = 9,
    OGLP_SOLVER_BUDGET = 10,
    OGLP_INTERNAL_ERROR = 11
};

typedef struct oglp_options {
    int max_sweeps;          /* default 600 */
    double gap_tol;          /* default 1e-12 */
    double group_tol;        /* default 1e-10 */
    int metric_interval;     /* default 4 */
    int shuffled;            /* 0 = CSR order, non-zero = deterministic shuffle */
    uint64_t seed;           /* shuffle seed; 0 uses a fixed default */
    double clamp_margin;     /* default 1e-13 */
    int reserved[4];
} oglp_options;

typedef struct oglp_report {
    double rel_gap;          /* normalized primal-dual gap */
    double acc_rel;          /* dual accumulation vs y - x relative error */
    double norm_violation;   /* max relative dual-ball overshoot */
    double max_group_res;    /* max active-group alignment/bound residual */
    double abs_gap;
    double primal_obj;
    double dual_obj;
    int finite;
    int sweeps;
    int reserved[4];
} oglp_report;

typedef struct oglp_workspace oglp_workspace;

OGLP_API const char* oglp_status_message(int status);
OGLP_API void oglp_options_default(oglp_options* opt);
OGLP_API void oglp_report_zero(oglp_report* rep);

/* Creates and configures a reusable workspace.  Returns NULL on allocation
 * failure; *status receives an oglp_status code (may be NULL). */
OGLP_API oglp_workspace* oglp_create(int n, int group_count,
                                    const int* group_offset,
                                    const int* group_indices, int* status);
OGLP_API void oglp_destroy(oglp_workspace* ws);
OGLP_API int oglp_n(const oglp_workspace* ws);
OGLP_API int oglp_groups(const oglp_workspace* ws);
OGLP_API int oglp_memberships(const oglp_workspace* ws);

/* Solves one observation/weight pair reusing all workspace buffers.
 * x_out must hold n doubles; lambda_out must hold M doubles (may be NULL
 * only when M == 0).  opt may be NULL for defaults; rep may be NULL.
 * Steady-state calls perform no heap allocation inside the solver. */
OGLP_API int oglp_solve(oglp_workspace* ws, const double* y,
                        const double* weights, double* x_out,
                        double* lambda_out, const oglp_options* opt,
                        oglp_report* rep);

/* One-shot convenience (creates/destroys a workspace internally). */
OGLP_API int oglp_solve_once(int n, int group_count,
                             const int* group_offset,
                             const int* group_indices, const double* y,
                             const double* weights, double* x_out,
                             double* lambda_out, const oglp_options* opt,
                             oglp_report* rep);

/* Independently recomputes the certificate metrics for a proposed (x,lambda). */
OGLP_API int oglp_verify(int n, int group_count, const int* group_offset,
                         const int* group_indices, const double* weights,
                         const double* y, const double* x,
                         const double* lambda, oglp_report* rep);

#ifdef __cplusplus
}
#endif

#endif /* OGLP_C_H */
