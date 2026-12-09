#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

static void run(const char *label, int B, int n, int m, double reg,
                int mode, double tau, double scale, int max_iter, double tol)
{
    double *c = malloc((size_t)B * n * m * sizeof(double));
    double *a = malloc((size_t)B * n * sizeof(double));
    double *b = malloc((size_t)B * m * sizeof(double));
    double *p = malloc((size_t)B * n * m * sizeof(double));
    double *f = malloc((size_t)B * n * sizeof(double));
    double *g = malloc((size_t)B * m * sizeof(double));
    double *r = malloc((size_t)B * n * sizeof(double));
    double *s = malloc((size_t)B * m * sizeof(double));
    int *it = malloc((size_t)B * sizeof(int));
    double *er = malloc((size_t)B * sizeof(double));
    double *tc = malloc((size_t)B * sizeof(double));
    for (int ib = 0; ib < B; ++ib) {
        double sa = 0.0, sb = 0.0;
        srand(77 + ib);
        for (int i = 0; i < n; ++i) {
            a[ib * n + i] = (double)(rand() % 17 + 1);
            sa += a[ib * n + i];
        }
        for (int j = 0; j < m; ++j) {
            b[ib * m + j] = (double)(rand() % 17 + 1);
            sb += b[ib * m + j];
        }
        for (int i = 0; i < n; ++i)
            a[ib * n + i] /= sa;
        for (int j = 0; j < m; ++j)
            b[ib * m + j] /= sb;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < m; ++j) {
                double v = (double)(rand() % 1000000) / 1000000.0;
                if (ib == 0 && i == 0 && j > m / 2)
                    v = INFINITY;
                c[(size_t)ib * n * m + i * m + j] = v * scale;
            }
        if (ib == 0) {
            a[0] = 0.0;
            double mass = 0.0;
            for (int i = 0; i < n; ++i)
                mass += a[ib * n + i];
            for (int i = 1; i < n; ++i)
                a[ib * n + i] /= mass;
        }
    }
    double t0 = now();
    int st = eot_solve_batch(
        B, n, m, c, n * m, m, 1,
        a, n, 1, b, m, 1,
        reg, mode, tau, tau, max_iter, tol,
        p, n * m, m, 1, f, n, 1, g, m, 1,
        r, n, 1, s, m, 1, it, er, tc, 4);
    double t1 = now();
    printf("%-24s st=%d t=%.4fs", label, st, t1 - t0);
    for (int ib = 0; ib < B; ++ib)
        printf(" [%d:%d:%.2e]", ib, it[ib], er[ib]);
    printf("\n");
    free(c); free(a); free(b); free(p); free(f); free(g);
    free(r); free(s); free(it); free(er); free(tc);
}

int main(void)
{
    run("small-reg", 2, 128, 128, 0.001, 0, INFINITY, 1.0, 100000, 1e-7);
    run("extreme-mix", 2, 128, 128, 0.001, 0, INFINITY, 1e6, 200000, 1e-7);
    run("unbalanced", 2, 128, 128, 0.01, 1, 1.0, 10.0, 20000, 1e-9);
    return 0;
}

