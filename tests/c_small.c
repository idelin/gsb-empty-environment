#include <math.h>
#include <stdio.h>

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

int main(void)
{
    const int n = 3, m = 3;
    double c[9] = {
        0.1, 0.7, 0.4,
        0.9, 0.2, 0.8,
        0.5, 0.6, 0.3
    };
    double a[3] = {0.2, 0.5, 0.3};
    double b[3] = {0.4, 0.3, 0.3};
    double p[9], f[3], g[3], r[3], s[3], err, cost;
    int it;
    int st = eot_solve_batch(
        1, n, m, c, n * m, m, 1, a, 1, 1, b, 1, 1,
        0.2, 0, INFINITY, INFINITY, 5000, 1e-12,
        p, n * m, m, 1, f, 1, 1, g, 1, 1,
        r, 1, 1, s, 1, 1, &it, &err, &cost, 1);
    printf("st %d it %d err %.17g cost %.17g\n", st, it, err, cost);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < m; ++j)
            printf("%.17g%c", p[i * m + j], j == m - 1 ? '\n' : ' ');
    }
    printf("f"); for (int i = 0; i < n; ++i) printf(" %.17g", f[i]); printf("\n");
    printf("g"); for (int i = 0; i < m; ++i) printf(" %.17g", g[i]); printf("\n");
    printf("r"); for (int i = 0; i < n; ++i) printf(" %.17g", r[i]); printf("\n");
    printf("s"); for (int i = 0; i < m; ++i) printf(" %.17g", s[i]); printf("\n");
    return 0;
}

