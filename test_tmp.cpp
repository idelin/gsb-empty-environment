#include "pgsb/exact_delaunay.hpp"
#include <cstdio>
#include <cmath>
#include <random>
#include <map>
#include <utility>
#include <vector>
#include <cstdint>
#include <bit>

int main() {
    std::vector<pgsb::Point2> p;
    for (int i = 0; i < 360; ++i) {
        double a = static_cast<double>(i) * 0.017453292519943295;
        p.push_back({std::cos(a), std::sin(a)});
    }
    pgsb::DelaunayTriangulation d;
    d.build(p);
    if (FILE* fp = std::fopen("points_dump.txt", "w")) {
        for (auto& q : p) {
            std::fprintf(fp, "%llu %llu\n",
                         (unsigned long long)std::bit_cast<std::uint64_t>(q.x),
                         (unsigned long long)std::bit_cast<std::uint64_t>(q.y));
        }
        std::fclose(fp);
    }
    double hash = 0.0;
    for (auto &q : p) hash += q.x * 0.13 + q.y * 0.37;
    std::printf("hash %.17g\n", hash);
    std::printf("st=%d T=%zu H=%zu\n", (int)d.status(), d.triangle_count(), d.hull().size());
    for (std::size_t ti = 0; ti < d.triangle_count(); ++ti) {
        auto t = d.triangles()[ti];
        for (std::uint32_t q = 0; q < p.size(); ++q) {
            if (p[q].x == p[t.a].x && p[q].y == p[t.a].y) continue;
            if (p[q].x == p[t.b].x && p[q].y == p[t.b].y) continue;
            if (p[q].x == p[t.c].x && p[q].y == p[t.c].y) continue;
            int c = pgsb::detail::incircle_sign(p[t.a].x,p[t.a].y,p[t.b].x,p[t.b].y,p[t.c].x,p[t.c].y,p[q].x,p[q].y);
            if (c > 0) {
                double v = (p[t.a].x-p[q].x)*(p[t.a].x-p[q].x)+(p[t.a].y-p[q].y)*(p[t.a].y-p[q].y);
                auto det=[&](auto A,int off){ double adx=A[0].x-p[q].x,ady=A[0].y-p[q].y,bdx=A[1].x-p[q].x,bdy=A[1].y-p[q].y,cdx=A[2].x-p[q].x,cdy=A[2].y-p[q].y;return (adx*adx+ady*ady)*(bdx*cdy-bdy*cdx)+(bdx*bdx+bdy*bdy)*(cdx*ady-cdy*adx)+(cdx*cdx+cdy*cdy)*(adx*bdy-ady*bdx);};
                std::array<pgsb::Point2,3> A{p[t.a],p[t.b],p[t.c]};
                std::printf("violation tri=%zu (%u,%u,%u) q=%u c=%d det=%g p=(%.17g,%.17g)\n",ti,t.a,t.b,t.c,q,c,det(A,0),p[q].x,p[q].y);
                goto done;
            }
        }
    }
done:
    int badadj = 0;
    for (std::uint32_t ti = 0; ti < d.triangle_count(); ++ti) {
        auto t = d.triangles()[ti];
        int ori = pgsb::detail::orient2d_sign(p[t.a].x,p[t.a].y,p[t.b].x,p[t.b].y,p[t.c].x,p[t.c].y);
        if (ori <= 0) { std::printf("bad orient t=%u %d\n", ti, ori); if (++badadj > 5) break; }
    }
    std::puts(badadj ? "bad orient found" : "orient all ok");
    std::map<std::pair<std::uint32_t,std::uint32_t>, std::vector<std::uint32_t>> em;
    for (std::uint32_t ti=0; ti<d.triangle_count(); ++ti) {
        auto t=d.triangles()[ti];
        for (int e=0;e<3;++e){auto u=t[e];auto v=t[(e+1)%3];auto k=u<v?std::make_pair(u,v):std::make_pair(v,u);em[k].push_back(ti);}
    }
    int bade=0;
    for (auto &kv: em) if(kv.second.size()==2){
        auto t0=d.triangles()[kv.second[0]], t1=d.triangles()[kv.second[1]];
        std::uint32_t d0=0,d1=0; int common=0;
        for(int j=0;j<3;j++){ if(t0[j]==kv.first.first||t0[j]==kv.first.second) common++; else d0=t0[j];}
        for(int j=0;j<3;j++){ if(t1[j]==kv.first.first||t1[j]==kv.first.second) common++; else d1=t1[j];}
        int c1=pgsb::detail::incircle_sign(p[t0.a].x,p[t0.a].y,p[t0.b].x,p[t0.b].y,p[t0.c].x,p[t0.c].y,p[d1].x,p[d1].y);
        int c2=pgsb::detail::incircle_sign(p[t1.a].x,p[t1.a].y,p[t1.b].x,p[t1.b].y,p[t1.c].x,p[t1.c].y,p[d0].x,p[d0].y);
        if(c1>0||c2>0){std::printf("illegal edge %u-%u t=%u,%u c=%d,%d\n",kv.first.first,kv.first.second,kv.second[0],kv.second[1],c1,c2); if(++bade>5)break;}
    }
    std::printf("bad edges=%d\n",bade);
    int badnbr=0;
    for (std::uint32_t ti=0; ti<d.triangle_count(); ++ti) {
        auto t=d.triangles()[ti];
        for(std::uint32_t e=0;e<3;++e){
            std::uint32_t nb=d.neighbor_triangle(ti,e);
            if(nb==UINT32_MAX) continue;
            auto u=t[e], v=t[(e+1)%3]; auto nt=d.triangles()[nb]; bool found=false;
            for(std::uint32_t k=0;k<3;++k) if(nt[k]==v && nt[(k+1)%3]==u) found=true;
            if(!found){std::printf("bad nbr t=%u e=%u ->%u u=%u v=%u tri=(%u,%u,%u) ntri=(%u,%u,%u)\n",ti,e,nb,u,v,t.a,t.b,t.c,nt.a,nt.b,nt.c);if(++badnbr>10)goto nb_done;}
        }
    }
nb_done:
    std::printf("bad nbr=%d\n",badnbr);
    for (auto h : d.hull()) std::printf("h%u ", h);
    std::puts("");
}
