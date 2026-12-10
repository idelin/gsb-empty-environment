/* ABI smoke test: load the shipped dylib exactly like cosjoin/_abi.py does
 * via ctypes and exercise a tiny case with a zero row and an exact duplicate.
 */
#include "cosjoin.h"

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef int (*cj_run_fn)(const void *, int, const void *, int, const void *, int,
                         int64_t, int64_t, double, cj_result *);
typedef void (*cj_free_fn)(cj_result *);
typedef const char *(*cj_version_fn)(void);

int main(int argc, char **argv) {
    const char *lib_path = argc > 1 ? argv[1] : "cosjoin/_lib/libcosjoin.dylib";
    void *handle = dlopen(lib_path, RTLD_NOW);
    if (!handle) {
        printf("dlopen failed: %s\n", dlerror());
        return 2;
    }
    cj_run_fn run = (cj_run_fn)dlsym(handle, "cj_run_csr");
    cj_free_fn free_res = (cj_free_fn)dlsym(handle, "cj_free_result");
    cj_version_fn version = (cj_version_fn)dlsym(handle, "cj_version");
    if (!run || !free_res || !version) {
        printf("missing symbols\n");
        return 3;
    }
    printf("version: %s; sizeof(cj_edge)=%zu sizeof(cj_result)=%zu\n",
           version(), sizeof(cj_edge), sizeof(cj_result));

    /* rows: 0 = (d0=0.6,d1=0.8) unit; 1 = identical; 2 = close variant;
       3 = zero vector */
    int32_t indptr[5] = {0, 2, 4, 7, 7};
    int32_t indices[7] = {0, 1, 0, 1, 0, 1, 2};
    double data[7] = {0.6, 0.8, 0.6, 0.8, 0.5, 0.5, 0.7071067811865476};

    cj_result res;
    memset(&res, 0, sizeof(res));
    int rc = run(indptr, CJ_DTYPE_INT32, indices, CJ_DTYPE_INT32, data,
                 CJ_DTYPE_FLOAT64, 4, 3, 0.85, &res);
    printf("rc=%d error_code=%d msg=%s count=%lld\n", rc, res.error_code,
           res.error_message, (long long)res.count);
    int found_dup = 0;
    for (int64_t k = 0; k < res.count; ++k) {
        printf("  edge %d-%d score=%.15f\n", res.edges[k].i, res.edges[k].j,
               res.edges[k].score);
        if (res.edges[k].i == 0 && res.edges[k].j == 1 &&
            fabs(res.edges[k].score - 1.0) < 1e-12)
            found_dup = 1;
    }
    free_res(&res);
    dlclose(handle);
    if (rc != 0 || res.error_code != 0 || !found_dup) {
        printf("ABI CHECK FAILED\n");
        return 1;
    }
    printf("ABI CHECK PASSED\n");
    return 0;
}
