#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef int (*fn_t)(const double *, int64_t, int64_t, int64_t,
                    double *, int64_t *);

int main(int argc, char **argv) {
    (void)argc;
    void *handle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!handle) { printf("dlopen failed: %s\n", dlerror()); return 2; }
    fn_t mp = (fn_t)dlsym(handle, "vrmp_matrix_profile");
    if (!mp) { printf("symbol missing\n"); return 3; }
    int64_t n = 500, m = 32, w = n - m + 1;
    double *x = malloc(sizeof(double) * n);
    double *d = malloc(sizeof(double) * w);
    int64_t *idx = malloc(sizeof(int64_t) * w);
    uint64_t s = 11;
    for (int64_t i = 0; i < n; ++i) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        x[i] = (double)(s >> 11) / (double)(1ULL << 53);
    }
    int rc = mp(x, n, m, m / 2, d, idx);
    int ok = rc == 0 && isfinite(d[0]) && idx[0] >= 0;
    if (ok)
        printf("DLOPEN PASS d[0]=%.6f idx=%lld\n", d[0], (long long)idx[0]);
    else
        printf("DLOPEN FAIL rc=%d\n", rc);
    dlclose(handle);
    free(x); free(d); free(idx);
    return ok ? 0 : 1;
}
