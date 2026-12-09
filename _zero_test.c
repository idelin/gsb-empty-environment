#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern int recall_cosine_topk(
    const float *, int64_t, int, const float *, int64_t, int,
    int64_t *, double *);
extern const char *recall_last_error(void);

int main(void) {
    const int64_t n = 20000;
    const int d = 96;
    float *base = malloc((size_t)n * d * sizeof(float));
    for (int64_t i = 0; i < n * d; ++i) base[i] = 1.0f;
    base[0] = 0.0f;
    float query[96];
    for (int i = 0; i < d; ++i) query[i] = 1.0f;
    int64_t index[1] = {0};
    double score[1] = {0.0};
    int rc = recall_cosine_topk(base, n, d, query, 1, 1, index, score);
    printf("base0=%f rc=%d err=%s\n", base[0], rc, recall_last_error());
    free(base);
    return 0;
}
