#include "../w09_fd12e65c49/csinkhorn.c"
#include <stdio.h>

int main(void)
{
    const double vals[] = {-2.978, -10.0, -100.0, 0.0, 1.0, -700.0, -735.0};
    for (unsigned k = 0; k < sizeof(vals) / sizeof(vals[0]); ++k)
        printf("%.17g -> %.17g (libm %.17g)\n",
               vals[k], eot_exp(vals[k]), exp(vals[k]));
    return 0;
}
