#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern int eot_solve_batch(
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
    int nthreads);

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void fill_instance(double *c, double *a, double *b, int n, int m,
                          int seed)
{
    srand(seed);
    double sa = 0.0, sb = 0.0;
    for (int i = 0; i < n; ++i) {
        a[i] = (double)(rand() % 9 + 1);
        sa += a[i];
    }
    for (int j = 0; j < m; ++j) {
        b[j] = (double)(rand() % 9 + 1);
        sb += b[j];
    }
    for (int i = 0; i < n; ++i)
        a[i] /= sa;
    for (int j = 0; j < m; ++j)
        b[j] /= sb;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j)
            c[i * m + j] = (double)(rand() % 1000) / 1000.0;
}

#ifndef BATCH
#define BATCH 8
#endif

int main(void)
{
    const int B = BATCH, n = 256, m = 256;
    const int N = B * n * m;
    double *cost = malloc((size_t)N * sizeof(double));
    double *a = malloc((size_t)B * n * sizeof(double));
    double *b = malloc((size_t)B * m * sizeof(double));
    double *plan = malloc((size_t)N * sizeof(double));
    double *f = malloc((size_t)B * n * sizeof(double));
    double *g = malloc((size_t)B * m * sizeof(double));
    double *rs = malloc((size_t)B * n * sizeof(double));
    double *cs = malloc((size_t)B * m * sizeof(double));
    int *it = malloc((size_t)B * sizeof(int));
    double *err = malloc((size_t)B * sizeof(double));
    double *tc = malloc((size_t)B * sizeof(double));

    for (int ib = 0; ib < B; ++ib) {
        fill_instance(cost + ib * n * m, a + ib * n, b + ib * m,
                      n, m, 1234 + ib);
        /* Every fifth instance has a disabled, high-cost block and zero
         * mass entries. */
        if (ib % 5 == 0) {
            for (int i = 0; i < n / 8; ++i)
                a[ib * n + i] = 0.0;
            /* Keep total mass equal to b. */
            double mass = 0.0;
            for (int i = 0; i < n; ++i)
                mass += a[ib * n + i];
            for (int i = n / 8; i < n; ++i)
                a[ib * n + i] /= mass;
            for (int i = 0; i < n / 8; ++i)
                for (int j = m / 2; j < m; ++j)
                    cost[ib * n * m + i * m + j] = INFINITY;
        }
    }

    double t0 = now();
    int status = eot_solve_batch(
        B, n, m,
        cost, n * m, m, 1,
        a, n, 1,
        b, m, 1,
        0.05, 0, INFINITY, INFINITY,
        3000, 1e-9,
        plan, n * m, m, 1,
        f, n, 1,
        g, m, 1,
        rs, n, 1,
        cs, m, 1,
        it, err, tc, 8);
    double t1 = now();

    printf("status=%d time=%.4fs\n", status, t1 - t0);
    double worst = 0.0;
    double worst_cost = 0.0;
    for (int ib = 0; ib < B; ++ib) {
        if (err[ib] > worst)
            worst = err[ib];
        double s = 0.0;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < m; ++j) {
                const double c = cost[ib * n * m + i * m + j];
                const double p = plan[ib * n * m + i * m + j];
                if (p > 0.0 && isfinite(c))
                    s += p * c;
            }
        worst_cost += s;
        printf("  b=%d iter=%d err=%.3e cost=%.12g\n",
               ib, it[ib], err[ib], tc[ib]);
    }
    printf("worst err %.3e total cost %.12g check %.12g\n",
           worst, tc[0] + tc[1] + tc[2] + tc[3] + tc[4] + tc[5] + tc[6] + tc[7],
           worst_cost);

    /* Non-contiguous view: every second column of a 256x512 buffer. */
    {
        const int m2 = 512;
        double *big = malloc((size_t)n * m2 * sizeof(double));
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < m2; ++j)
                big[i * m2 + j] = (double)((i * 17 + j * 3) % 1000) / 1000.0;
        double *p2 = malloc((size_t)n * m * sizeof(double));
        double *f2 = malloc((size_t)n * sizeof(double));
        double *g2 = malloc((size_t)m * sizeof(double));
        double *r2 = malloc((size_t)n * sizeof(double));
        double *c2 = malloc((size_t)m * sizeof(double));
        int i2;
        double e2;
        double cost2;
        int st2 = eot_solve_batch(
            1, n, m, big, m2, 2, 1,
            a, n, 1, b, m, 1,
            0.05, 0, INFINITY, INFINITY, 3000, 1e-9,
            p2, m, 1, 1, f2, n, 1, g2, m, 1,
            r2, n, 1, c2, m, 1, &i2, &e2, &cost2, 1);
        printf("strided status=%d iter=%d err=%.3e cost=%.12g\n",
               st2, i2, e2, cost2);
        free(big); free(p2); free(f2); free(g2); free(r2); free(c2);
    }

    free(cost); free(a); free(b); free(plan);
    free(f); free(g); free(rs); free(cs);
    free(it); free(err); free(tc);
    return 0;
}

