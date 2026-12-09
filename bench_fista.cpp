#include <algorithm>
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
    long double prim = 0, dual = 0;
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
    for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (lh[r*(C-1)+c]>0) feas=std::max(feas,std::abs(ph[r*(C-1)+c])/lh[r*(C-1)+c]);
    for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (lv[r*C+c]>0) feas=std::max(feas,std::abs(pv[r*C+c])/lv[r*C+c]);
    return (double)((prim-dual)/den);
}

int main(int argc,char**argv) {
    int R=1024,C=1024,N=R*C;
    int scene=argc>1?atoi(argv[1]):0;
    double base=argc>2?atof(argv[2]):0.1;
    int mode=argc>3?atoi(argv[3]):0; // 0 pg, 1 fista unconstrained momentum, 2 fista restart
    std::vector<double> y(N),w(N),lh(R*(C-1)),lv((R-1)*C),x(N),ph(R*(C-1)),pv((R-1)*C);
    std::vector<double> zh(R*(C-1)),zv((R-1)*C),xh(N);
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
    // x(z) = y - W^-1 D^T z
    auto compute_x=[&](const std::vector<double>& phh,const std::vector<double>& pvv,std::vector<double>& xx) {
        for (int i=0;i<N;++i) xx[i]=y[i];
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c,u=r*C+c,v=u+1;
            double p=phh[e]; xx[u]-=p/w[u]; xx[v]+=p/w[v];
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c,u=e,v=u+C;
            double p=pvv[e]; xx[u]-=p/w[u]; xx[v]+=p/w[v];
        }
    };
    auto gradient_norm2=[&](const std::vector<double>& xx) {
        long double s=0;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) { double d=xx[r*C+c]-xx[r*C+c+1]; s+=(long double)d*d; }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) { double d=xx[r*C+c]-xx[(r+1)*C+c]; s+=(long double)d*d; }
        return (double)s;
    };
    auto t0=std::chrono::steady_clock::now();
    double prev_g=1e300;
    int k=0;
    std::vector<double> oldh, oldv, prevh(ph.size(),0), prevv(pv.size(),0);
    for (k=1;k<=1000;++k) {
        // z = p + beta (p-old)
        double beta=0;
        if (mode==1) beta=(k-1.0)/(k+2.0);
        if (mode==2) beta=(k-1.0)/(k+2.0);
        bool restart=false;
        if (mode==2 && k>1) {
            // restart if gradient inner product indicates overshoot
            compute_x(ph,pv,x);
            compute_x(prevh,prevv,xh);
            long double ip=0, nold=0;
            for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
                int e=r*(C-1)+c;
                ip+=(long double)(ph[e]-oldh[e])*(x[r*C+c]-x[r*C+c+1]-(xh[r*C+c]-xh[r*C+c+1]));
                nold+=(long double)(ph[e]-oldh[e])*(ph[e]-oldh[e]);
            }
            for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
                int e=r*C+c;
                ip+=(long double)(pv[e]-oldv[e])*(x[r*C+c]-x[(r+1)*C+c]-(xh[r*C+c]-xh[(r+1)*C+c]));
                nold+=(long double)(pv[e]-oldv[e])*(pv[e]-oldv[e]);
            }
            if (ip<0) restart=true;
        }
        if (restart) beta=0;
        oldh=ph; oldv=pv;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c; zh[e]=ph[e]+beta*(ph[e]-prevh[e]);
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c; zv[e]=pv[e]+beta*(pv[e]-prevv[e]);
        }
        compute_x(zh,zv,x);
        double step=0.5;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c,u=r*C+c,v=u+1;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(zh[e]+step*(x[u]-x[v])/H,-lh[e],lh[e]);
            ph[e]=np;
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c,u=e,v=u+C;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(zv[e]+step*(x[u]-x[v])/H,-lv[e],lv[e]);
            pv[e]=np;
        }
        prevh=oldh; prevv=oldv;
        if ((k&15)==0) {
            compute_x(ph,pv,x);
            double feas=0;
            double g=gap_and_feas(R,C,y,w,lh,lv,x,ph,pv,feas);
            double gn=gradient_norm2(x);
            double pmax=0, xmax=0;
            for (auto v:ph) pmax=std::max(pmax,std::abs(v));
            for (auto v:pv) pmax=std::max(pmax,std::abs(v));
            for (auto v:x) xmax=std::max(xmax,std::abs(v));
            auto t1=std::chrono::steady_clock::now();
            double ms=std::chrono::duration<double,std::milli>(t1-t0).count();
            printf("mode %d scene %d base %.3g iter %d gap %.4g gnorm %.4g pmax %.4g xmax %.4g ms %.1f\n",mode,scene,base,k,g,gn,pmax,xmax,ms);
            if (g<1e-11) break;
            if (mode==2 && g>prev_g) { /* function restart handled next */ }
            prev_g=g;
        }
    }
    compute_x(ph,pv,x);
    double feas=0;
    double g=gap_and_feas(R,C,y,w,lh,lv,x,ph,pv,feas);
    auto t1=std::chrono::steady_clock::now();
    printf("FINAL mode %d iter %d gap %.6g feas %.6g ms %.1f\n",mode,k,g,feas,std::chrono::duration<double,std::milli>(t1-t0).count());
}
