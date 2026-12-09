#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>

struct DSU {
    std::vector<int> p, sz;
    explicit DSU(int n) : p(n), sz(n, 0) {
        for (int i = 0; i < n; ++i) p[i] = i;
    }
    int find(int x) {
        while (p[x] != x) {
            p[x] = p[p[x]];
            x = p[x];
        }
        return x;
    }
    void unite(int a, int b) {
        a = find(a); b = find(b);
        if (a == b) return;
        if (sz[a] < sz[b]) std::swap(a, b);
        p[b] = a;
        sz[a] += sz[b] + 1;
    }
};

static double gap_compute(
    int R, int C,
    const std::vector<double>& y,
    const std::vector<double>& w,
    const std::vector<double>& lh,
    const std::vector<double>& lv,
    const std::vector<double>& x,
    const std::vector<double>& ph,
    const std::vector<double>& pv
) {
    double prim = 0, dual = 0;
    for (int i = 0; i < R*C; ++i) {
        double d = x[i] - y[i];
        prim += 0.5 * w[i] * d * d;
        // divergence of p
        double div = 0;
        int r = i / C, c = i % C;
        if (c + 1 < C) div += ph[r*(C-1)+c];
        if (c > 0) div -= ph[r*(C-1)+c-1];
        if (r + 1 < R) div += pv[r*C+c];
        if (r > 0) div -= pv[(r-1)*C+c];
        dual -= 0.5 * div * div / w[i];
        // p^T D y
        if (c + 1 < C) dual += ph[r*(C-1)+c] * (y[i] - y[i+1]);
        if (r + 1 < R) dual += pv[r*C+c] * (y[i] - y[i+C]);
        if (c + 1 < C) prim += lh[r*(C-1)+c] * std::abs(x[i]-x[i+1]);
        if (r + 1 < R) prim += lv[r*C+c] * std::abs(x[i]-x[i+C]);
    }
    // dual objective as printed: p^T D y - .5 ||D^Tp||^2_W
    // above dual initialized with negatives, but added p*Dy. yes.
    double den = std::max(1.0, std::abs(prim) + std::abs(dual));
    return (prim - dual) / den;
}

static int solve_active(
    int R, int C,
    const std::vector<double>& y,
    const std::vector<double>& w,
    const std::vector<double>& lh,
    const std::vector<double>& lv,
    std::vector<double>& x,
    std::vector<double>& ph,
    std::vector<double>& pv
) {
    const int N = R*C;
    const int EH = R*(C-1);
    const int EV = (R-1)*C;
    std::vector<char> freeH(EH, 0), freeV(EV, 0);
    std::vector<signed char> sH(EH, 0), sV(EV, 0);
    for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
        int e=r*(C-1)+c; int i=r*C+c;
        double d=y[i]-y[i+1];
        if (lh[e]==0) { }
        else if (d==0) freeH[e]=1;
        else sH[e]=(d>0?1:-1);
    }
    for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
        int e=r*C+c; int i=r*C+c;
        double d=y[i]-y[i+C];
        if (lv[e]==0) { }
        else if (d==0) freeV[e]=1;
        else sV[e]=(d>0?1:-1);
    }
    std::vector<int> head(N,-1), nxt(2*(EH+EV)), to(2*(EH+EV)), eid(2*(EH+EV)), coef(2*(EH+EV));
    std::vector<int> par(N,-1), parE(N,-1), parC(N,0), ord, depth(N,0);
    std::vector<double> sumwy(N,0), sumw(N,0), flux(N,0), b(N,0), divA(N,0), sub(N,0);
    std::vector<int> dsuidx(N);
    int it=0;
    for (;it<10000;++it) {
        DSU dsu(N);
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (freeH[r*(C-1)+c]) dsu.unite(r*C+c,r*C+c+1);
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (freeV[r*C+c]) dsu.unite(r*C+c,(r+1)*C+c);
        for (int i=0;i<N;++i) dsuidx[i]=dsu.find(i);
        std::fill(sumwy.begin(),sumwy.end(),0.0);
        std::fill(sumw.begin(),sumw.end(),0.0);
        std::fill(flux.begin(),flux.end(),0.0);
        for (int i=0;i<N;++i) {
            sumwy[dsuidx[i]] += w[i]*y[i];
            sumw[dsuidx[i]] += w[i];
        }
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (!freeH[r*(C-1)+c]) {
            int e=r*(C-1)+c, u=r*C+c, v=u+1;
            double q=sH[e]*lh[e];
            flux[dsuidx[u]] -= q;
            flux[dsuidx[v]] += q;
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (!freeV[r*C+c]) {
            int e=r*C+c, u=e, v=u+C;
            double q=sV[e]*lv[e];
            flux[dsuidx[u]] -= q;
            flux[dsuidx[v]] += q;
        }
        for (int i=0;i<N;++i) {
            int q=dsuidx[i];
            if (sumw[q]) x[i]=(sumwy[q]+flux[q])/sumw[q];
            else x[i]=0;
        }
        int released=0;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (!freeH[r*(C-1)+c]) {
            int e=r*(C-1)+c, u=r*C+c, v=u+1;
            if (lh[e]==0) continue;
            double d=x[u]-x[v];
            if ((d>0 && sH[e]<0) || (d<0 && sH[e]>0)) { freeH[e]=1; dsu.unite(u,v); ++released; }
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (!freeV[r*C+c]) {
            int e=r*C+c, u=e, v=u+C;
            if (lv[e]==0) continue;
            double d=x[u]-x[v];
            if ((d>0 && sV[e]<0) || (d<0 && sV[e]>0)) { freeV[e]=1; dsu.unite(u,v); ++released; }
        }
        if (it<10 || released) printf("  it %d released %d\n",it,released);
        if (released) continue;

        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c;
            ph[e]=freeH[e]?0.0:sH[e]*lh[e];
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c;
            pv[e]=freeV[e]?0.0:sV[e]*lv[e];
        }
        std::fill(divA.begin(),divA.end(),0.0);
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (!freeH[r*(C-1)+c]) {
            int e=r*(C-1)+c, u=r*C+c, v=u+1;
            divA[u]+=ph[e]; divA[v]-=ph[e];
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (!freeV[r*C+c]) {
            int e=r*C+c, u=e, v=u+C;
            divA[u]+=pv[e]; divA[v]-=pv[e];
        }
        for (int i=0;i<N;++i) b[i]=w[i]*(y[i]-x[i])-divA[i];

        std::fill(head.begin(),head.end(),-1);
        int ne=0;
        auto add=[&](int u,int v,int e,int isH) {
            nxt[ne]=head[u];head[u]=ne;to[ne]=v;eid[ne]=(e<<1)|isH;coef[ne]=1;++ne;
            nxt[ne]=head[v];head[v]=ne;to[ne]=u;eid[ne]=(e<<1)|isH;coef[ne]=-1;++ne;
        };
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (freeH[r*(C-1)+c]) add(r*C+c,r*C+c+1,r*(C-1)+c,1);
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (freeV[r*C+c]) add(r*C+c,(r+1)*C+c,r*C+c,0);
        std::fill(par.begin(),par.end(),-1);
        std::fill(depth.begin(),depth.end(),0);
        ord.clear();
        for (int s=0;s<N;++s) if (par[s]==-1) {
            par[s]=s;
            ord.push_back(s);
            for (size_t k=ord.size()-1;k<ord.size();++k) {
                int u=ord[k];
                for (int q=head[u];q!=-1;q=nxt[q]) if (par[to[q]]==-1) {
                    par[to[q]]=u; parE[to[q]]=eid[q]; parC[to[q]]=coef[q]; ord.push_back(to[q]);
                    depth[to[q]]=depth[u]+1;
                }
            }
        }
        sub=b;
        for (auto qit=ord.rbegin();qit!=ord.rend();++qit) {
            int v=*qit; if (par[v]==v) continue;
            int u=par[v]; double f=sub[v];
            int code=parE[v];
            int e=code>>1; bool isH=code&1;
            double pp=-f/parC[v];
            if (isH) ph[e]=pp; else pv[e]=pp;
            sub[u]+=f;
        }

        // Mark edges that belong to the spanning forest.
        std::vector<char> treeH(EH,0), treeV(EV,0);
        for (int v=0;v<N;++v) if (par[v]!=v) {
            int code=parE[v]; int e=code>>1;
            if (code&1) treeH[e]=1; else treeV[e]=1;
        }
        std::vector<int> ntCode;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (freeH[r*(C-1)+c] && !treeH[r*(C-1)+c]) ntCode.push_back((r*(C-1)+c)<<1|1);
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (freeV[r*C+c] && !treeV[r*C+c]) ntCode.push_back(r*C+c<<1);

        auto flow_of=[&](int code)->double& {
            int e=code>>1;
            return (code&1)?ph[e]:pv[e];
        };
        auto cap_of=[&](int code)->double {
            int e=code>>1;
            return (code&1)?lh[e]:lv[e];
        };
        auto orient=[&](int code,int x,int y)->int {
            int e=code>>1;
            if (code&1) {
                int u=(e/(C-1))*C + e%(C-1), v=u+1;
                return (x==u && y==v)?1:-1;
            } else {
                int u=e, v=e+C;
                return (x==u && y==v)?1:-1;
            }
        };
        auto in_subtree=[&](int x,int child)->bool {
            while (true) {
                if (x==child) return true;
                if (par[x]==x) return false;
                x=par[x];
            }
        };

        int split=0;
        // Bridges with unsatisfied flow cannot be repaired by a circulation.
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (freeH[r*(C-1)+c]) {
            int e=r*(C-1)+c, code=e<<1|1;
            if (std::abs(ph[e])<=lh[e]) continue;
            int child=-1;
            for (int v=0;v<N;++v) if (par[v]!=v && parE[v]==code) { child=v; break; }
            if (child<0) continue;
            bool crossing=false;
            for (int nc:ntCode) {
                int ne=nc>>1; int x,y;
                if (nc&1) { x=(ne/(C-1))*C+ne%(C-1); y=x+1; } else { x=ne; y=x+C; }
                if (in_subtree(x,child)!=in_subtree(y,child)) { crossing=true; break; }
            }
            if (!crossing) { freeH[e]=0; sH[e]=(ph[e]>0?1:-1); split=1; }
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (freeV[r*C+c]) {
            int e=r*C+c, code=e<<1;
            if (std::abs(pv[e])<=lv[e]) continue;
            int child=-1;
            for (int v=0;v<N;++v) if (par[v]!=v && parE[v]==code) { child=v; break; }
            if (child<0) continue;
            bool crossing=false;
            for (int nc:ntCode) {
                int ne=nc>>1; int x,y;
                if (nc&1) { x=(ne/(C-1))*C+ne%(C-1); y=x+1; } else { x=ne; y=x+C; }
                if (in_subtree(x,child)!=in_subtree(y,child)) { crossing=true; break; }
            }
            if (!crossing) { freeV[e]=0; sV[e]=(pv[e]>0?1:-1); split=1; }
        }
        if (split) { if (it<10) printf("  it %d bridge-split\n",it); continue; }

        int pass=0;
        for (; pass<4*(EH+EV); ++pass) {
            int badCode=-1; double badVal=0, badCap=0;
            for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) if (freeH[r*(C-1)+c]) {
                int e=r*(C-1)+c; double f=ph[e], cap=lh[e];
                if (std::abs(f)>cap && std::abs(f)-cap > badVal) { badVal=std::abs(f)-cap; badCap=cap; badCode=e<<1|1; }
            }
            for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) if (freeV[r*C+c]) {
                int e=r*C+c; double f=pv[e], cap=lv[e];
                if (std::abs(f)>cap && std::abs(f)-cap > badVal) { badVal=std::abs(f)-cap; badCap=cap; badCode=e<<1; }
            }
            if (badCode<0) break;
            int be=badCode>>1; bool bH=badCode&1;
            int a,b;
            if (bH) { a=(be/(C-1))*C + be%(C-1); b=a+1; }
            else { a=be; b=a+C; }
            int cycleCode=-1;
            if ((bH && !treeH[be]) || (!bH && !treeV[be])) {
                cycleCode=badCode;
            } else {
                for (int code:ntCode) {
                    int e=code>>1;
                    int x,y;
                    if (code&1) { x=(e/(C-1))*C + e%(C-1); y=x+1; }
                    else { x=e; y=x+C; }
                    // child side contains one endpoint and not the other
                    int child=-1;
                    for (int v=0;v<N;++v) if (par[v]!=v && parE[v]==badCode) { child=v; break; }
                    bool ix=in_subtree(x,child), iy=in_subtree(y,child);
                    if (ix!=iy) { cycleCode=code; break; }
                }
                if (cycleCode<0) {
                    // This is a bridge with unsatisfied demand; activate it and split.
                    double f=flow_of(badCode);
                    if (it<10) printf("     no cycle for code H%d e%d f%.12g cap%.12g\n",bH,be,f,badCap);
                    if (bH) { freeH[be]=0; sH[be]=(f>0?1:-1); }
                    else { freeV[be]=0; sV[be]=(f>0?1:-1); }
                    split=1;
                    break;
                }
            }
            // Build the cycle edge list: tree path between endpoints plus cycle edge.
            int ce=cycleCode>>1; bool cH=cycleCode&1;
            int u,v;
            if (cH) { u=(ce/(C-1))*C + ce%(C-1); v=u+1; }
            else { u=ce; v=u+C; }
            std::vector<std::pair<int,int>> path;
            int x=u, y=v;
            while (depth[x]>depth[y]) { path.push_back({parE[x],parC[x]}); x=par[x]; }
            while (depth[y]>depth[x]) { path.push_back({parE[y],parC[y]}); y=par[y]; }
            while (x!=y) {
                path.push_back({parE[x],parC[x]}); x=par[x];
                path.push_back({parE[y],parC[y]}); y=par[y];
            }
            int coefCycle = orient(cycleCode,v,u) * -1; // cycle traverses v->u, orient returns +1 if v->u aligns stored
            coefCycle = orient(cycleCode,v,u);
            // Desired change for bad edge.
            double fbad=flow_of(badCode), cbad=cap_of(badCode);
            double excess=std::abs(fbad)-cbad;
            double dtarget=(fbad>0?-excess:excess);
            // Find coefficient of bad edge in the cycle.
            int coefBad=0;
            for (auto [code,co]:path) if (code==badCode) { coefBad=co; break; }
            if (!coefBad) {
                // bad edge is the non-tree cycle edge; cycle traverses v->u
                if (cycleCode==badCode) coefBad=coefCycle;
            }
            if (!coefBad) { split=1; break; }
            double delta0=dtarget/coefBad;
            double lo=-std::numeric_limits<double>::infinity(), hi=std::numeric_limits<double>::infinity();
            auto add_interval=[&](int code,int coef) {
                double f=flow_of(code), cap=cap_of(code);
                if (coef==1) { lo=std::max(lo,-cap-f); hi=std::min(hi,cap-f); }
                else { lo=std::max(lo,f-cap); hi=std::min(hi,f+cap); }
            };
            for (auto [code,co]:path) add_interval(code,co);
            add_interval(cycleCode,coefCycle);
            if (lo>hi) { if (it<10) printf("     empty interval\n"); split=1; break; }
            double delta=std::clamp(delta0,lo,hi);
            for (auto [code,co]:path) flow_of(code)+=co*delta;
            flow_of(cycleCode)+=coefCycle*delta;
        }
        if (split) {
            if (it<10) printf("  it %d split\n",it);
            continue;
        }
        if (pass>=4*(EH+EV)) printf("repair did not finish\n");
        break;
    }
    return it;
}

int main() {
    int R=32,C=32,N=R*C;
    std::vector<double> y(N),w(N),lh(R*(C-1)),lv((R-1)*C),x(N),ph(R*(C-1)),pv((R-1)*C);
    std::mt19937_64 gen(1);
    std::uniform_real_distribution<double> U(-1,1);
    for (int i=0;i<N;++i) y[i]=U(gen);
    for (int i=0;i<N;++i) w[i]=1.0;
    double lam=0.1;
    for (auto& v:lh) v=lam;
    for (auto& v:lv) v=lam;
    int it=solve_active(R,C,y,w,lh,lv,x,ph,pv);
    printf("it=%d gap=%.17g\n",it,gap_compute(R,C,y,w,lh,lv,x,ph,pv));
    // compare with coordinate descent dual
    std::vector<double> ph2(R*(C-1)), pv2((R-1)*C), x2(N);
    for (int sweep=0;sweep<200000;++sweep) {
        // update ph sequential and keep x2 updated? simulate divergence direct
        // x2 = y - div(p)/w
        auto rebuild=[&](){
            for (int i=0;i<N;++i) x2[i]=y[i];
            for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
                int i=r*C+c; x2[i]-=ph2[r*(C-1)+c]/w[i]; x2[i+1]+=ph2[r*(C-1)+c]/w[i+1];
            }
            for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
                int i=r*C+c; x2[i]-=pv2[r*C+c]/w[i]; x2[i+C]+=pv2[r*C+c]/w[i+C];
            }
        };
        // coordinate updates: p += Dx/H, H=1/wu+1/wv
        // need D x after each update; easiest rebuild each sweep and then sequential update x locally
        rebuild();
        int cnt=0;
        for (int r=0;r<R;++r) for (int c=0;c+1<C;++c) {
            int e=r*(C-1)+c,u=r*C+c,v=u+1;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(ph2[e]+(x2[u]-x2[v])/H, -lh[e], lh[e]);
            double dp=np-ph2[e]; ph2[e]=np;
            x2[u]-=dp/w[u]; x2[v]+=dp/w[v]; ++cnt;
        }
        for (int r=0;r+1<R;++r) for (int c=0;c<C;++c) {
            int e=r*C+c,u=e,v=u+C;
            double H=1.0/w[u]+1.0/w[v];
            double np=std::clamp(pv2[e]+(x2[u]-x2[v])/H, -lv[e], lv[e]);
            double dp=np-pv2[e]; pv2[e]=np;
            x2[u]-=dp/w[u]; x2[v]+=dp/w[v]; ++cnt;
        }
        if (sweep%1000==0) {
            double g=gap_compute(R,C,y,w,lh,lv,x2,ph2,pv2);
            printf("cd sweep %d gap %.17g\n",sweep,g);
            if (g<1e-12) break;
        }
    }
    printf("final cd gap %.17g\n",gap_compute(R,C,y,w,lh,lv,x2,ph2,pv2));
    double md=0; for (int i=0;i<N;++i) md=std::max(md,std::abs(x[i]-x2[i]));
    printf("max x diff %.17g\n",md);
    for (int i=0;i<N;++i) printf("i %2d y %.6g x %.6g x2 %.6g p %.6g p2 %.6g\n",i,y[i],x[i],x2[i],ph[i],ph2[i]);
    return 0;
}
