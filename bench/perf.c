#include "knn_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <sys/resource.h>

static double now_sec(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec+ts.tv_nsec*1e-9; }
static uint32_t st=0x12345678u;
static float rf(void){ uint32_t x=st; x^=x<<13; x^=x>>17; x^=x<<5; st=x; return (int32_t)(x>>1)/(float)0x7fffffff; }

int main(int argc,char**argv){
    int N = argc>1?atoi(argv[1]):1000000;
    int Q = argc>2?atoi(argv[2]):10000;
    int K = argc>3?atoi(argv[3]):100;
    int metric = argc>4?atoi(argv[4]):0;
    float *base=NULL,*query=NULL;
    posix_memalign((void**)&base,64,(size_t)N*128*4+64);
    posix_memalign((void**)&query,64,(size_t)Q*128*4+64);
    int64_t* oi=malloc((size_t)Q*K*sizeof(int64_t));
    float* ov=malloc((size_t)Q*K*4);
    if(!base||!query||!oi||!ov){ fprintf(stderr,"alloc fail\n"); return 2; }
    st=0xabcdef01u; for(size_t i=0;i<(size_t)N*128;i++) base[i]=rf();
    st=0x13579bdfu; for(size_t i=0;i<(size_t)Q*128;i++) query[i]=rf();
    const char* backend=getenv("FASTKNN_BACKEND")?getenv("FASTKNN_BACKEND"):"auto";
    const char* threads=getenv("VECLIB_MAXIMUM_THREADS")?getenv("VECLIB_MAXIMUM_THREADS"):"default";
    /* warmup small */
    int Qw = Q<64?Q:64;
    knn_batch_search_f32(base,N,128,query,Qw,K,metric,oi,ov);
    struct rusage ru; getrusage(RUSAGE_SELF,&ru);
    double t0=now_sec();
    int rc=knn_batch_search_f32(base,N,128,query,Q,K,metric,oi,ov);
    double dt=now_sec()-t0;
    getrusage(RUSAGE_SELF,&ru);
    double flops=2.0*(double)Q*N*128;
    volatile int64_t sink=oi[0]; (void)sink;
    printf("PERF backend=%s threads=%s metric=%s N=%d Q=%d K=%d rc=%d time=%.3fs %.1f GFLOP/s extrap_Q100k=%.2fs maxrss=%ldMB\n",
           backend,threads,metric?"l2":"ip",N,Q,K,rc,dt,flops/dt/1e9, dt*100000.0/Q, ru.ru_maxrss/1024);
    return rc?1:0;
}
