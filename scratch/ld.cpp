#include <cstdio>
#include <cfloat>
int main(){printf("sizeof long double=%zu digits=%d\\n",sizeof(long double),LDBL_MANT_DIG); unsigned long long x=18446744073709551615ULL; long double y=(long double)x; printf("%.0Lf %d\\n",y,(int)(y==(long double)x));}
