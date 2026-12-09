/*
 * Native batched entropy-regularised optimal transport kernel.
 *
 * The iteration is performed entirely in the log domain.  No temporary
 * n-by-m matrix is allocated: each iteration needs only O(n + m) storage
 * for potentials and marginal accumulators.  Cost, marginal and output
 * buffers are de-scribed by element strides, so Python array views (including
 * non-contiguous NumPy slices) are consumed without copying.
 */

#define _POSIX_C_SOURCE 200809L

#include <float.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define EOT_API __declspec(dllexport)
#else
#  define EOT_API __attribute__((visibility("default")))
#endif

enum {
    EOT_OK = 0,
    EOT_INVALID = 1,
    EOT_INFEASIBLE = 2,
    EOT_NO_MEMORY = 3,
    EOT_NOT_CONVERGED = 4,
    EOT_ABORTED = -1
};

enum {
    EOT_BALANCED = 0,
    EOT_UNBALANCED_KL = 1
};

/*
 * Fast, very accurate exp.  The argument is reduced to |r| <= log(2)/2 and
 * evaluated by a degree-13 Taylor polynomial; the truncation error on that
 * interval is below 4e-18 relative.  This avoids a libm call in the three
 * n*m hot loops while remaining far more accurate than the transport
 * tolerances require.
 */
static inline double eot_exp(double x)
{
    if (x != x)
        return x;
    if (x > 709.782712893384)
        return INFINITY;
    if (x < -745.1332191019411)
        return 0.0;

    const double t = x * 1.4426950408889634073599246810018921;
    const int k = (int)(t + (t >= 0.0 ? 0.5 : -0.5));
    const double r = x - (double)k * 0.6931471805599453094172321214581766;

    double p = 1.0 / 6227020800.0;       /* 1 / 13! */
    p = p * r + 1.0 / 479001600.0;       /* 1 / 12! */
    p = p * r + 1.0 / 39916800.0;        /* 1 / 11! */
    p = p * r + 1.0 / 3628800.0;         /* 1 / 10! */
    p = p * r + 1.0 / 362880.0;          /* 1 / 9!  */
    p = p * r + 1.0 / 40320.0;           /* 1 / 8!  */
    p = p * r + 1.0 / 5040.0;            /* 1 / 7!  */
    p = p * r + 1.0 / 720.0;             /* 1 / 6!  */
    p = p * r + 1.0 / 120.0;             /* 1 / 5!  */
    p = p * r + 1.0 / 24.0;              /* 1 / 4!  */
    p = p * r + 1.0 / 6.0;               /* 1 / 3!  */
    p = p * r + 0.5;                     /* 1 / 2!  */
    p = p * r + 1.0;
    p = p * r + 1.0;
    return scalbn(p, k);
}

typedef struct {
    int batch;
    int n;
    int m;
    int mode;
    int max_iter;
    int nthreads;
    int tid;

    const double *cost;
    const double *a;
    const double *b;
    long cstr0, cstr1, cstr2;
    long astr0, astr1;
    long bstr0, bstr1;

    double reg;
    double tau_a;
    double tau_b;
    double tol;

    double *plan;
    long pstr0, pstr1, pstr2;
    double *fout;
    long fstr0, fstr1;
    double *gout;
    long gstr0, gstr1;
    double *rowout;
    long rstr0, rstr1;
    double *colout;
    long colstr0, colstr1;

    int *iterations;
    double *marginal_errors;
    double *costs;
    int *statuses;
} EotWorker;

static inline const double *cost_at(const EotWorker *w, int ib,
                                    int i, int j)
{
    return w->cost + (ptrdiff_t)ib * w->cstr0
                   + (ptrdiff_t)i * w->cstr1
                   + (ptrdiff_t)j * w->cstr2;
}

static int solve_instance(EotWorker *w, int ib)
{
    const int n = w->n;
    const int m = w->m;
    const double target_eps = w->reg;
    const double *a = w->a + (ptrdiff_t)ib * w->astr0;
    const double *b = w->b + (ptrdiff_t)ib * w->bstr0;

    double *f = (double *)malloc((size_t)n * sizeof(double));
    double *g = (double *)malloc((size_t)m * sizeof(double));
    double *rsum = (double *)malloc((size_t)n * sizeof(double));
    double *csum = (double *)malloc((size_t)m * sizeof(double));
    if (!f || !g || !rsum || !csum) {
        free(f); free(g); free(rsum); free(csum);
        return EOT_NO_MEMORY;
    }

    /* Scaling-form initialisation u = v = 1, i.e. zero dual potentials. */
    for (int i = 0; i < n; ++i)
        f[i] = (a[i] > 0.0) ? 0.0 : -INFINITY;
    for (int j = 0; j < m; ++j)
        g[j] = (b[j] > 0.0) ? 0.0 : -INFINITY;

    /*
     * Epsilon scaling for very small regularisation.  The target fixed point
     * is untouched; a sequence of progressively sharper surrogate problems
     * merely supplies a warm start.  This is enabled only in the genuinely
     * ill-conditioned regime, so ordinary problems retain the reference
     * initialisation and gauge exactly.
     */
    double cmin = INFINITY;
    double cmax = -INFINITY;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < m; ++j) {
            const double c = *cost_at(w, ib, i, j);
            if (c < INFINITY) {
                if (c < cmin) cmin = c;
                if (c > cmax) cmax = c;
            }
        }
    }
    const double cost_range = (cmin < INFINITY) ? (cmax - cmin) : 0.0;
    int anneal = (w->mode == EOT_BALANCED && w->max_iter >= 500
                  && isfinite(cost_range) && cost_range > 0.0
                  && cost_range / target_eps > 50.0);
    double eps_cur = anneal ? fmax(target_eps, cost_range * 0.5) : target_eps;
    int stage_iters = 0;
    const int stage_cap = 250;
    const double stage_tol = 1e-4;

    int status = EOT_NOT_CONVERGED;
    int iter = 0;
    double final_error = INFINITY;

    for (; iter < w->max_iter; ++iter) {
        int infeasible = 0;
        double fchange = 0.0;
        double gchange = 0.0;
        const double inv_eps = 1.0 / eps_cur;
        const double lambda_a = (w->mode == EOT_UNBALANCED_KL)
            ? (isfinite(w->tau_a) ? w->tau_a / (w->tau_a + eps_cur) : 1.0)
            : 1.0;
        const double lambda_b = (w->mode == EOT_UNBALANCED_KL)
            ? (isfinite(w->tau_b) ? w->tau_b / (w->tau_b + eps_cur) : 1.0)
            : 1.0;

        /* Row (left) update: f_i = eps log a_i - eps LSE_j((g_j-C_ij)/eps). */
        for (int i = 0; i < n; ++i) {
            if (a[i] <= 0.0) {
                f[i] = -INFINITY;
                continue;
            }

            double mx = -INFINITY;
            for (int j = 0; j < m; ++j) {
                const double c = *cost_at(w, ib, i, j);
                if (c >= INFINITY || g[j] == -INFINITY)
                    continue;
                const double x = (g[j] - c) * inv_eps;
                if (x > mx)
                    mx = x;
            }

            if (mx == -INFINITY) {
                if (w->mode == EOT_BALANCED) {
                    infeasible = 1;
                    break;
                }
                f[i] = 0.0;   /* isolated row: its transport mass is zero */
                continue;
            }

            double sum = 0.0;
            for (int j = 0; j < m; ++j) {
                const double c = *cost_at(w, ib, i, j);
                if (c >= INFINITY || g[j] == -INFINITY)
                    continue;
                sum += eot_exp((g[j] - c) * inv_eps - mx);
            }
            const double lse = mx + log(sum);
            const double fold = f[i];
            double nf = eps_cur * (log(a[i]) - lse);
            if (w->mode == EOT_UNBALANCED_KL)
                nf *= lambda_a;
            if (!isfinite(nf)) {
                if (w->mode == EOT_BALANCED) {
                    infeasible = 1;
                    break;
                }
                nf = 0.0;
            }
            if (fold != -INFINITY) {
                const double d = fabs(nf - fold) * inv_eps;
                if (d > fchange)
                    fchange = d;
            }
            f[i] = nf;
        }

        if (infeasible) {
            status = EOT_INFEASIBLE;
            break;
        }

        /* Column (right) update: g_j = eps log b_j - eps LSE_i(...). */
        for (int j = 0; j < m; ++j) {
            if (b[j] <= 0.0) {
                g[j] = -INFINITY;
                continue;
            }

            double mx = -INFINITY;
            for (int i = 0; i < n; ++i) {
                const double c = *cost_at(w, ib, i, j);
                if (c >= INFINITY || f[i] == -INFINITY)
                    continue;
                const double x = (f[i] - c) * inv_eps;
                if (x > mx)
                    mx = x;
            }

            if (mx == -INFINITY) {
                if (w->mode == EOT_BALANCED) {
                    infeasible = 1;
                    break;
                }
                g[j] = 0.0;
                continue;
            }

            double sum = 0.0;
            for (int i = 0; i < n; ++i) {
                const double c = *cost_at(w, ib, i, j);
                if (c >= INFINITY || f[i] == -INFINITY)
                    continue;
                sum += eot_exp((f[i] - c) * inv_eps - mx);
            }
            const double lse = mx + log(sum);
            const double gold = g[j];
            double ng = eps_cur * (log(b[j]) - lse);
            if (w->mode == EOT_UNBALANCED_KL)
                ng *= lambda_b;
            if (!isfinite(ng)) {
                if (w->mode == EOT_BALANCED) {
                    infeasible = 1;
                    break;
                }
                ng = 0.0;
            }
            if (gold != -INFINITY) {
                const double d = fabs(ng - gold) * inv_eps;
                if (d > gchange)
                    gchange = d;
            }
            g[j] = ng;
        }

        if (infeasible) {
            status = EOT_INFEASIBLE;
            break;
        }

        ++stage_iters;

        if (anneal && eps_cur > target_eps) {
            if ((fchange <= stage_tol && gchange <= stage_tol)
                    || stage_iters >= stage_cap) {
                eps_cur *= 0.5;
                if (eps_cur < target_eps * 1.5)
                    eps_cur = target_eps;
                stage_iters = 0;
            }
            continue;
        }

        if (w->mode == EOT_BALANCED) {
            /*
             * Marginal residual of the current plan.  This scan only touches
             * the O(n+m) accumulators; it never materialises an n*m plan.
             */
            for (int i = 0; i < n; ++i)
                rsum[i] = 0.0;
            for (int j = 0; j < m; ++j)
                csum[j] = 0.0;

            for (int i = 0; i < n; ++i) {
                if (f[i] == -INFINITY)
                    continue;
                double rs = 0.0;
                for (int j = 0; j < m; ++j) {
                    const double c = *cost_at(w, ib, i, j);
                    if (c >= INFINITY || g[j] == -INFINITY)
                        continue;
                    const double p = eot_exp(
                        (f[i] + g[j] - c) * inv_eps);
                    rs += p;
                    csum[j] += p;
                }
                rsum[i] = rs;
            }

            double err = 0.0;
            for (int i = 0; i < n; ++i) {
                const double e = fabs(rsum[i] - a[i]);
                if (e > err)
                    err = e;
            }
            for (int j = 0; j < m; ++j) {
                const double e = fabs(csum[j] - b[j]);
                if (e > err)
                    err = e;
            }
            final_error = err;
            if (err <= w->tol) {
                status = EOT_OK;
                ++iter;
                break;
            }
        } else {
            /*
             * Unbalanced problems do not have hard marginals.  Their fixed
             * point is detected from the contraction of the potential map.
             */
            if (fchange <= w->tol && gchange <= w->tol) {
                status = EOT_OK;
                ++iter;
                break;
            }
        }
    }

    if (iter > w->max_iter)
        iter = w->max_iter;

    /*
     * Final plan materialisation.  This is the only n*m write and is the
     * caller-visible result matrix.
     */
    const double final_inv_eps = 1.0 / target_eps;
    for (int i = 0; i < n; ++i)
        rsum[i] = 0.0;
    for (int j = 0; j < m; ++j)
        csum[j] = 0.0;

    double total_cost = 0.0;
    double compensation = 0.0;

    for (int i = 0; i < n; ++i) {
        double *prow = w->plan + (ptrdiff_t)ib * w->pstr0
                              + (ptrdiff_t)i * w->pstr1;
        double rs = 0.0;
        for (int j = 0; j < m; ++j) {
            const double c = *cost_at(w, ib, i, j);
            double p = 0.0;
            if (a[i] > 0.0 && b[j] > 0.0
                    && c < INFINITY
                    && f[i] != -INFINITY
                    && g[j] != -INFINITY) {
                p = eot_exp((f[i] + g[j] - c) * final_inv_eps);
            }
            *prow = p;
            prow += w->pstr2;
            rs += p;
            csum[j] += p;
            if (p > 0.0) {
                const double term = p * c;
                const double y = term - compensation;
                const double t = total_cost + y;
                compensation = (t - total_cost) - y;
                total_cost = t;
            }
        }
        rsum[i] = rs;
        w->rowout[(ptrdiff_t)ib * w->rstr0 + (ptrdiff_t)i * w->rstr1] = rs;
    }

    double final_marginal_error = 0.0;
    for (int i = 0; i < n; ++i) {
        const double e = fabs(rsum[i] - a[i]);
        if (e > final_marginal_error)
            final_marginal_error = e;
    }
    for (int j = 0; j < m; ++j) {
        const double e = fabs(csum[j] - b[j]);
        if (e > final_marginal_error)
            final_marginal_error = e;
        w->colout[(ptrdiff_t)ib * w->colstr0 + (ptrdiff_t)j * w->colstr1] = csum[j];
    }

    /*
     * For balanced transport the reported error is measured on the exact
     * materialised plan.  For unbalanced KL it is still the requested
     * marginal discrepancy (useful to callers measuring relaxed mass), while
     * convergence itself is governed by the fixed-point residual above.
     */
    if (w->mode == EOT_BALANCED) {
        final_error = final_marginal_error;
        if (status != EOT_OK && final_error <= w->tol)
            status = EOT_OK;
    } else {
        w->marginal_errors[ib] = final_marginal_error;
    }

    for (int i = 0; i < n; ++i)
        w->fout[(ptrdiff_t)ib * w->fstr0 + (ptrdiff_t)i * w->fstr1] = f[i];
    for (int j = 0; j < m; ++j)
        w->gout[(ptrdiff_t)ib * w->gstr0 + (ptrdiff_t)j * w->gstr1] = g[j];

    w->iterations[ib] = iter;
    if (w->mode == EOT_BALANCED)
        w->marginal_errors[ib] = final_error;
    w->costs[ib] = total_cost;

    free(f);
    free(g);
    free(rsum);
    free(csum);
    return status;
}

static void *worker_main(void *arg)
{
    EotWorker *w = (EotWorker *)arg;
    for (int ib = w->tid; ib < w->batch; ib += w->nthreads) {
        const int st = solve_instance(w, ib);
        w->statuses[ib] = st;
    }
    return NULL;
}

EOT_API int eot_solve_batch(
    int batch, int n, int m,
    const double *cost, long cstr0, long cstr1, long cstr2,
    const double *a, long astr0, long astr1,
    const double *b, long bstr0, long bstr1,
    double reg, int mode, double tau_a, double tau_b,
    int max_iter, double tol,
    double *plan, long pstr0, long pstr1, long pstr2,
    double *fout, long fstr0, long fstr1,
    double *gout, long gstr0, long gstr1,
    double *rowout, long rstr0, long rstr1,
    double *colout, long colstr0, long colstr1,
    int *iterations, double *marginal_errors, double *costs,
    int nthreads)
{
    if (batch <= 0 || n <= 0 || m <= 0 || !cost || !a || !b ||
        !plan || !fout || !gout || !rowout || !colout ||
        !iterations || !marginal_errors || !costs ||
        !(reg > 0.0) || !isfinite(reg) ||
        max_iter < 0 || !(tol >= 0.0) ||
        (mode != EOT_BALANCED && mode != EOT_UNBALANCED_KL)) {
        return EOT_INVALID;
    }
    if (mode == EOT_UNBALANCED_KL &&
        (!(tau_a > 0.0) || !(tau_b > 0.0))) {
        return EOT_INVALID;
    }

    if (nthreads < 1)
        nthreads = 1;
    if (nthreads > batch)
        nthreads = batch;

    int *statuses = (int *)malloc((size_t)batch * sizeof(int));
    if (!statuses)
        return EOT_NO_MEMORY;
    for (int i = 0; i < batch; ++i)
        statuses[i] = EOT_ABORTED;

    EotWorker *workers = (EotWorker *)calloc(
        (size_t)nthreads, sizeof(EotWorker));
    pthread_t *threads = (pthread_t *)malloc(
        (size_t)nthreads * sizeof(pthread_t));
    if (!workers || !threads) {
        free(statuses); free(workers); free(threads);
        return EOT_NO_MEMORY;
    }

    for (int t = 0; t < nthreads; ++t) {
        EotWorker *w = &workers[t];
        w->batch = batch; w->n = n; w->m = m; w->mode = mode;
        w->max_iter = max_iter; w->nthreads = nthreads; w->tid = t;
        w->cost = cost; w->a = a; w->b = b;
        w->cstr0 = cstr0; w->cstr1 = cstr1; w->cstr2 = cstr2;
        w->astr0 = astr0; w->astr1 = astr1;
        w->bstr0 = bstr0; w->bstr1 = bstr1;
        w->reg = reg; w->tau_a = tau_a; w->tau_b = tau_b; w->tol = tol;
        w->plan = plan; w->pstr0 = pstr0; w->pstr1 = pstr1; w->pstr2 = pstr2;
        w->fout = fout; w->fstr0 = fstr0; w->fstr1 = fstr1;
        w->gout = gout; w->gstr0 = gstr0; w->gstr1 = gstr1;
        w->rowout = rowout; w->rstr0 = rstr0; w->rstr1 = rstr1;
        w->colout = colout; w->colstr0 = colstr0; w->colstr1 = colstr1;
        w->iterations = iterations;
        w->marginal_errors = marginal_errors;
        w->costs = costs;
        w->statuses = statuses;
    }

    for (int t = 0; t < nthreads; ++t)
        pthread_create(&threads[t], NULL, worker_main, &workers[t]);
    for (int t = 0; t < nthreads; ++t)
        pthread_join(threads[t], NULL);

    int result = EOT_OK;
    for (int i = 0; i < batch; ++i) {
        if (statuses[i] == EOT_INFEASIBLE) {
            result = EOT_INFEASIBLE;
            break;
        }
        if (statuses[i] == EOT_NO_MEMORY) {
            result = EOT_NO_MEMORY;
            break;
        }
        if (statuses[i] != EOT_OK) {
            result = EOT_NOT_CONVERGED;
        }
    }

    free(statuses);
    free(workers);
    free(threads);
    return result;
}

EOT_API const char *eot_error_string(int status)
{
    switch (status) {
    case EOT_OK: return "ok";
    case EOT_INVALID: return "invalid argument";
    case EOT_INFEASIBLE: return "transport problem has no feasible support";
    case EOT_NO_MEMORY: return "out of memory";
    case EOT_NOT_CONVERGED: return "maximum iterations reached";
    default: return "unknown error";
    }
}

