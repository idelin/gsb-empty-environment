#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>

typedef int (*knn_fn)(const float*, int, int, const float*, int, int, int, int64_t*, float*);
typedef const char* (*ver_fn)(void);

static uint32_t st=42;
static float rf(void){ uint32_t x=st; x^=x<<13; x^=x>>17; x^=x<<5; st=x; return (int32_t)(x>>1)/(float)0x7fffffff; }

typedef struct { float v; int i; } P;
static int cmp_ip(const void*a,const void*b){ const P*x=a,*y=b; if(x->v!=y->v) return x->v<y->v?1:-1; return x->i<y->i?-1:(x->i>y->i?1:0); }

int main(void){
    void* h = dlopen("fastknn/_libfastknn.dylib", RTLD_NOW);
    if(!h){ printf("dlopen failed: %s\n", dlerror()); return 2; }
    knn_fn knn = (knn_fn)dlsym(h, "knn_batch_search_f32");
    ver_fn ver = (ver_fn)dlsym(h, "knn_version_string");
    if(!knn){ printf("dlsym failed\n"); return 2; }
    printf("loaded %s\n", ver?ver():"?");

    const int N=3000,D=128,M=8,K=20;
    float *base=NULL,*q=NULL;
    posix_memalign((void**)&base,64,(size_t)N*D*4+64);
    posix_memalign((void**)&q,64,(size_t)M*D*4+64);
    int64_t* oi=malloc((size_t)M*K*8); float* ov=malloc((size_t)M*K*4);
    for(size_t i=0;i<(size_t)N*D;i++) base[i]=rf();
    for(size_t i=0;i<(size_t)M*D;i++) q[i]=rf();
    int rc=knn(base,N,D,q,M,K,0,oi,ov);
    if(rc!=0){ printf("rc=%d\n",rc); return 1; }
    int fails=0;
    for(int qq=0;qq<M;qq++){
        /* brute f32 */
        P* all=malloc((size_t)N*sizeof(P));
        for(int i=0;i<N;i++){ float a=0; for(int d=0;d<D;d++) a+=q[(size_t)qq*D+d]*base[(size_t)i*D+d]; all[i]=(P){a,i}; }
        qsort(all,N,sizeof(P),cmp_ip);
        for(int j=0;j<K;j++) if(oi[(size_t)qq*K+j]!=all[j].i){ printf("q%d pos%d got %lld exp %d\n",qq,j,(long long)oi[qq*K+j],all[j].i); fails++; if(fails>5) return 1; }
        free(all);
    }
    /* zero vector tie check through ABI */
    memset(base,0,(size_t)N*D*4);
    memset(q,0,(size_t)D*4);
    knn(base,N,D,q,1,K,1,oi,ov);
    for(int j=0;j<K;j++) if(oi[j]!=j){ printf("zero-l2 pos%d got %lld exp %d\n",j,(long long)oi[j],j); fails++; }
    printf("ABI TEST: %s (%d failures)\n", fails?"FAIL":"PASS", fails);
    return fails?1:0;
}
