#include "knn_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

static uint32_t st=0x12345678u;
static float rf(void){ uint32_t x=st; x^=x<<13; x^=x>>17; x^=x<<5; st=x; return (int32_t)(x>>1)/(float)0x7fffffff; }

typedef struct { float fv; double dv; int32_t idx; } P;
static int cmp_f32_ip(const void*a,const void*b){ const P*x=a,*y=b; if(x->fv!=y->fv) return x->fv<y->fv?1:-1; return x->idx<y->idx?-1:(x->idx>y->idx?1:0); }
static int cmp_f32_l2(const void*a,const void*b){ const P*x=a,*y=b; if(x->fv!=y->fv) return x->fv>y->fv?1:-1; return x->idx<y->idx?-1:(x->idx>y->idx?1:0); }
static int cmp_f64_ip(const void*a,const void*b){ const P*x=a,*y=b; if(x->dv!=y->dv) return x->dv<y->dv?1:-1; return x->idx<y->idx?-1:(x->idx>y->idx?1:0); }
static int cmp_f64_l2(const void*a,const void*b){ const P*x=a,*y=b; if(x->dv!=y->dv) return x->dv>y->dv?1:-1; return x->idx<y->idx?-1:(x->idx>y->idx?1:0); }

int main(int argc,char**argv){
    int N = argc>1?atoi(argv[1]):200000;
    int Q = argc>2?atoi(argv[2]):2;
    int K = argc>3?atoi(argv[3]):100;
    int metric = argc>4?atoi(argv[4]):0;
    float* base=NULL; posix_memalign((void**)&base,64,(size_t)N*128*4+64);
    float* q=NULL; posix_memalign((void**)&q,64,(size_t)Q*128*4+64);
    int64_t* oi=malloc((size_t)Q*K*sizeof(int64_t)); float* ov=malloc((size_t)Q*K*4);
    st=0xabcdef01u; for(size_t i=0;i<(size_t)N*128;i++) base[i]=rf();
    st=0x13579bdfu; for(size_t i=0;i<(size_t)Q*128;i++) q[i]=rf();
    int rc=knn_batch_search_f32(base,N,128,q,Q,K,metric,oi,ov);
    printf("rc=%d backend=%s metric=%s\n",rc, getenv("FASTKNN_BACKEND")?getenv("FASTKNN_BACKEND"):"auto", metric?"l2":"ip");
    P* all=malloc((size_t)N*sizeof(P));
    for(int qq=0;qq<Q;qq++){
        const float* qp=q+(size_t)qq*128;
        for(int i=0;i<N;i++){
            const float* bp=base+(size_t)i*128;
            float acc=0; double acc64=0;
            for(int d=0;d<128;d++){
                if(metric==0){ acc+=qp[d]*bp[d]; acc64+=(double)qp[d]*(double)bp[d]; }
                else { float df=qp[d]-bp[d]; acc+=df*df; acc64+=(double)df*df; }
            }
            all[i].idx=i; all[i].fv=acc; all[i].dv=acc64;
        }
        qsort(all,N,sizeof(P), metric?cmp_f32_l2:cmp_f32_ip);
        int mm32=0;
        for(int j=0;j<K;j++) if(oi[(size_t)qq*K+j]!=all[j].idx){
            if(mm32<8)
                printf("q%d f32pos%d got idx %lld ourval %.9g | ref idx %d refval %.9g gap %.3g\n",
                    qq,j,(long long)oi[qq*K+j],ov[qq*K+j],all[j].idx,all[j].fv,
                    fabsf(ov[qq*K+j]-all[j].fv));
            mm32++;
        }
        qsort(all,N,sizeof(P), metric?cmp_f64_l2:cmp_f64_ip);
        int mm64=0, setmiss=0;
        int32_t* ref64=malloc((size_t)K*4);
        for(int j=0;j<K;j++) ref64[j]=all[j].idx;
        for(int j=0;j<K;j++){
            int found=0; for(int t=0;t<K;t++) if(oi[qq*K+j]==(int64_t)ref64[t]){found=1;break;}
            if(!found) setmiss++;
        }
        for(int j=0;j<K;j++) if(oi[qq*K+j]!=(int64_t)ref64[j]){ if(mm64<4) printf("q%d f64pos%d got %lld (%.9g) ref64 %d (%.12g)\n",qq,j,(long long)oi[qq*K+j],ov[qq*K+j],ref64[j],all[j].dv); mm64++; }
        printf("q%d: order_mismatch_vs_f32=%d order_mismatch_vs_f64=%d set_missing_vs_f64=%d\n",qq,mm32,mm64,setmiss);
        free(ref64);
    }
    return 0;
}
