#include <Accelerate/Accelerate.h>
#include <stdio.h>

int main(void) {
    float a[4] = {1, 2, 3, 4};
    float b[4] = {1, 0, 0, 1};
    float c[4] = {0, 0, 0, 0};
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                2, 2, 2, 1.0f, a, 2, b, 2, 0.0f, c, 2);
    printf("%f %f %f %f\n", c[0], c[1], c[2], c[3]);
    return 0;
}
