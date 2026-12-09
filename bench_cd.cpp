#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

static double gap_and_feas(
    int R, int C,
    const std::vector<double>& y,
    const std::vector<double>& w,
    const std::vector<double>& lh,
    const std::vector<double>& lv,
    const std::vector<double>& x,
    const std::vector<double>& ph,
    const std::vector<double>& pv,
    double& feas
) {
    long double prim = 0, dual = 0, maxv = 0;
    for (int r=0;r<R;++r) for (int c=0;c<C;++c) {
        int i=r*C+c;
        long double d=(long double)x[i]-y[i];
        prim += 0.5L*(long double)w[i]*d*d;
        long double div=0;
        if (c+1<C) { div += ph[r*(C-1)+c]; prim += (long double)lh[r*(C-1)+c]*std::abs((long double)x[i]-x[i+1]); }
        if (c>0) div -= ph[r*(C-1)+c-1];
        if (r+1<R) { div += pv[r*C+c]; prim += (long double)lv[r*C+c]*std::abs((long double)x[i]-x[i+C]); }
        if (r>0) div -= pv[(r-1)*C+c];
        dual -= 0.5L*div*div/(long double)w[i];
        if (c+1<C) dual += (long double)ph[r*(C-1)+c]*((long double)y[i]-y[i+1]);
        if (r+1<R) dual += (long double)pv[r*C+c]*((long double)y[i]-y[i+C]);
    }
    long double den=std::max(1.0L,std::abs(prim)+std::abs(dual));
    feas=0;
    for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) feas=std::max(feas,std::abs(ph[r*(C-1)+c])/(double)lh[r*(C-1)+c]);
    for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) feas=std::max(feas,std::abs(pv[r*C+c])/(double)lv[r*C+c]);
    return (double)((prim-dual)/den);
}

int main(int argc,char**argv) {
    int R=1024,C=1024,N=R*C;
    int scene=argc>1?atoi(argv[1]):0;
    double base=argc>2?atof(argv[2]):0.1;
    std::vector<double> y(N),w(N),lh(R*(C-1)),lv((R-1)*C),x(N),ph(R*(C-1)),pv((R-1)*C);
    std::mt19937_64 gen(123);
    std::uniform_real_distribution<double> U(-1,1), U01(0,1);
    for (int r=0;r<R;++r) for (int c=0;c<C;++c) {
        int i=r*C+c;
        if (scene==0) y[i]=U(gen);
        else if (scene==1) y[i]=((r/8)&1)*0.5 + ((c/8)&1)*0.5 + 0.05*U(gen);
        else if (scene==2) y[i]=(r<512?0.2:-0.2)+(c<512?0.3:-0.3)+0.1*U(gen);
        else y[i]=std::sin(r*0.1)*std::cos(c*0.1)+0.2*U(gen);
        w[i]=(scene==0)?1.0:std::pow(10.0,-3.0+6.0*U01(gen));
    }
    for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
        int e=r*(C-1)+c;
        lh[e]=base*(scene==0?1.0:std::pow(10.0,-1.0+2.0*U01(gen)));
        if (scene==1 && ((r/8 + c/8)&3)==0) lh[e]=0;
    }
    for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
        int e=r*C+c;
        lv[e]=base*(scene==0?1.0:std::pow(10.0,-1.0+2.0*U01(gen)));
        if (scene==1 && ((r/8 + c/8)&3)==0) lv[e]=0;
    }
    // coordinate descent
    for (int i=0;i<N;++i) x[i]=y[i];
    double feas=0;
    int sweeps=0;
    double prev=1e300;
    auto t0=std::chrono::steady_clock::now();
    for (sweeps=1;sweeps<=2000;++sweeps) {
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c,u=r*C+c,v=u+1;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(ph[e]+(x[u]-x[v])/H, -lh[e], lh[e]);
            double dp=np-ph[e]; ph[e]=np;
            x[u]-=dp/w[u]; x[v]+=dp/w[v];
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c,u=e,v=u+C;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(pv[e]+(x[u]-x[v])/H, -lv[e], lv[e]);
            double dp=np-pv[e]; pv[e]=np;
            x[u]-=dp/w[u]; x[v]+=dp/w[v];
        }
        if ((sweeps&63)==0) {
            double g=gap_and_feas(R,C,y,w,lh,lv,x,ph,pv,feas);
            auto t1=std::chrono::steady_clock::now();
            double ms=std::chrono::duration<double,std::milli>(t1-t0).count();
            printf("scene %d base %.3g sweep %d gap %.3g feas %.3g ms %.1f\n",scene,base,sweeps,g,feas,ms);
            if (g<1e-11) break;
            prev=g;
        }
    }
    auto t1=std::chrono::steady_clock::now();
    double g=gap_and_feas(R,C,y,w,lh,lv,x,ph,pv,feas);
    printf("FINAL sweep %d gap %.6g feas %.6g ms %.1f\n",sweeps,g,feas,std::chrono::duration<double,std::milli>(t1-t0).count());
}
