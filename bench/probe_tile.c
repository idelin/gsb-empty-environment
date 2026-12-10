#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <Accelerate/Accelerate.h>

static double now_sec(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec+ts.tv_nsec*1e-9; }
static uint32_t st=1; static float rf(void){ uint32_t x=st; x^=x<<13; x^=x>>17; x^=x<<5; st=x; return (int32_t)(x>>1)/(float)0x7fffffff; }

int main(int argc,char**argv){
    int N=1000000,D=128,Q=1000;
    int QB=argc>1?atoi(argv[1]):64;
    int NB=argc>2?atoi(argv[2]):8192;
    int dooffer=argc>3?atoi(argv[3]):1;
    float* base=NULL,*q=NULL; posix_memalign((void**)&base,64,(size_t)N*D*4+64);
    posix_memalign((void**)&q,64,(size_t)Q*D*4+64);
    for(size_t i=0;i<(size_t)N*D;i++) base[i]=rf();
    for(size_t i=0;i<(size_t)Q*D;i++) q[i]=rf();
    float* tile=malloc((size_t)QB*NB*4);
    /* dummy heaps */
    float hv[256*100]; int32_t hi[256*100];
    for(int i=0;i<256*100;i++){ hv[i]=-INFINITY; hi[i]=-1; }
    double t0=now_sec();
    volatile float sink=0;
    for(int q0=0;q0<Q;q0+=QB){
        int qb=Q-q0; if(qb>QB)qb=QB;
        for(int n0=0;n0<N;n0+=NB){
            int nb=N-n0; if(nb>NB)nb=NB;
            cblas_sgemm(CblasRowMajor,CblasNoTrans,CblasTrans,qb,nb,D,1.0f,
                        q+(size_t)q0*D,D,base+(size_t)n0*D,D,0.0f,tile,nb);
            if(dooffer){
                for(int qq=0;qq<qb;qq++){
                    float* hvq=hv+(size_t)qq*100; int32_t* hiq=hi+(size_t)qq*100;
                    const float* row=tile+(size_t)qq*nb;
                    for(int nn=0;nn<nb;nn++){
                        float v=row[nn]; int32_t idx=n0+nn;
                        if(v>hvq[0] || (v==hvq[0] && idx<hiq[0])){
                            hvq[0]=v; hiq[0]=idx;
                            /* crude sift */
                            int pos=0,k=100;
                            for(;;){ int l=pos*2+1,r=l+1,w=pos;
                                if(l<k && (hvq[l]<hvq[w] || (hvq[l]==hvq[w] && hiq[l]>hiq[w]))) w=l;
                                if(r<k && (hvq[r]<hvq[w] || (hvq[r]==hvq[w] && hiq[r]>hiq[w]))) w=r;
                                if(w==pos)break;
                                float tv=hvq[pos];hvq[pos]=hvq[w];hvq[w]=tv;
                                int ti=hiq[pos];hiq[pos]=hiq[w];hiq[w]=ti; pos=w; }
                        }
                    }
                }
            } else {
                sink += tile[0];
            }
        }
    }
    double dt=now_sec()-t0;
    double flops=2.0*(double)Q*N*D;
    printf("QB=%d NB=%d offer=%d time=%.3fs %.1f GFLOP/s extrapQ100k=%.1fs sink=%g\n",
           QB,NB,dooffer,dt,flops/dt/1e9,dt*100000.0/Q,(double)sink);
    return 0;
}
