#include "gsb/path_planner.hpp"
#include "geometry_core.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <queue>
#include <random>
#include <vector>

using namespace gsb;
namespace geo = gsb::geo;

static bool brute_segment_legal(const Domain& d, const Point& a, const Point& b) {
    if (geo::same_point(a,b)) return true;
    std::vector<double> ts{0.0,1.0};
    double dx=b.x-a.x, dy=b.y-a.y, l2=dx*dx+dy*dy;
    auto add_proj=[&](const Point& p){ if(l2>0) ts.push_back(std::clamp(((p.x-a.x)*dx+(p.y-a.y)*dy)/l2,0.0,1.0)); };
    auto check_ring=[&](const std::vector<Point>& ring){
      int n=ring.size();
      for(int i=0;i<n;i++){
        Point c=ring[i], dd=ring[(i+1)%n];
        auto rel=geo::classify_segments(a,b,c,dd);
        if(rel==geo::SegmentRelation::kNone) continue;
        if(rel==geo::SegmentRelation::kCollinearOverlap){ add_proj(c); add_proj(dd); continue; }
        Point r{dd.x-c.x,dd.y-c.y};
        double den=dx*r.y-dy*r.x;
        if(std::abs(den)>1e-18*std::max(1.0,l2)){
          Point delta{c.x-a.x,c.y-a.y};
          double t=(delta.x*r.y-delta.y*r.x)/den;
          ts.push_back(std::clamp(t,0.0,1.0));
        } else { add_proj(c); add_proj(dd); }
      }
    };
    check_ring(d.outer.vertices);
    for(auto& h:d.holes) check_ring(h.vertices);
    std::sort(ts.begin(),ts.end());
    std::vector<double> u;
    for(double t:ts){ if(u.empty()||std::abs(t-u.back())>1e-13) u.push_back(t); }
    for(size_t i=1;i<u.size();i++){
      if(u[i]-u[i-1] < 1e-18) continue;
      double m=(u[i]+u[i-1])/2;
      Point q{a.x+m*dx,a.y+m*dy};
      if(!geo::point_in_closed_domain(d,q)) return false;
    }
    Point mid{(a.x+b.x)/2,(a.y+b.y)/2};
    return geo::point_in_closed_domain(d,mid);
}

struct BruteResult { bool ok=false; double len=std::numeric_limits<double>::infinity(); std::vector<Point> path; };
static BruteResult brute_solve(const Domain& d, const Point& s, const Point& t) {
    std::vector<Point> n;
    for(auto& p:d.outer.vertices) n.push_back(p);
    for(auto& h:d.holes) for(auto& p:h.vertices) n.push_back(p);
    int si=n.size(); n.push_back(s);
    int ti=n.size(); n.push_back(t);
    int N=n.size();
    std::vector<std::vector<std::pair<int,double>>> adj(N);
    for(int i=0;i<N;i++) for(int j=i+1;j<N;j++){
      if(brute_segment_legal(d,n[i],n[j])){
        double w=geo::distance(n[i],n[j]);
        adj[i].push_back({j,w}); adj[j].push_back({i,w});
      }
    }
    const double INF=std::numeric_limits<double>::infinity();
    std::vector<double> dist(N,INF); std::vector<int> par(N,-1);
    using Q=std::pair<double,int>; std::priority_queue<Q,std::vector<Q>,std::greater<Q>> pq;
    dist[si]=0; pq.push({0,si});
    while(!pq.empty()){ auto [dd,u]=pq.top(); pq.pop(); if(dd!=dist[u]) continue; if(u==ti) break;
      for(auto [v,w]:adj[u]) if(dist[v]>dd+w){ dist[v]=dd+w; par[v]=u; pq.push({dist[v],v}); }
    }
    BruteResult r; r.ok=std::isfinite(dist[ti]); r.len=dist[ti];
    if(r.ok){ for(int u=ti;u!=-1;u=par[u]) r.path.push_back(n[u]); std::reverse(r.path.begin(),r.path.end()); }
    return r;
}

static Polygon make_hole(std::mt19937& rng, double cx,double cy,double hw,double hh,bool convex) {
  Polygon p;
  if(!convex){
    double x0=cx-hw/2,y0=cy-hh/2,x1=cx+hw/2,y1=cy+hh/2;
    p.vertices={{x0,y0},{x1,y0},{x1,y1},{x0,y1}};
  } else {
    int k=5+rng()%4;
    for(int i=0;i<k;i++){
      double ang=2*M_PI*i/k + (rng()%100)/1000.0;
      double rad=0.75+0.25*((rng()%100)/100.0);
      p.vertices.push_back({cx+std::cos(ang)*hw*0.5*rad, cy+std::sin(ang)*hh*0.5*rad});
    }
  }
  // Add a collinear midpoint to one edge sometimes.
  if(rng()%2==0 && !p.vertices.empty()){
    int e=rng()%p.vertices.size();
    Point a=p.vertices[e], b=p.vertices[(e+1)%p.vertices.size()];
    p.vertices.insert(p.vertices.begin()+e+1, {(a.x+b.x)/2,(a.y+b.y)/2});
  }
  return p;
}

int main(){
  std::mt19937 rng(1234567);
  int failures=0, checks=0;
  for(int domain_id=0; domain_id<40; ++domain_id){
    Domain d;
    d.outer.vertices={{-20,-20},{220,-20},{220,140},{-20,140}};
    int cols=5, rows=3;
    for(int cyi=0; cyi<rows; ++cyi) for(int cxi=0; cxi<cols; ++cxi){
      if(rng()%100 < 18) continue;
      double cellx=20+cxi*40, celly=10+cyi*40;
      double cx=cellx+10+(rng()%200)/10.0;
      double cy=celly+10+(rng()%200)/10.0;
      double hw=10+(rng()%12);
      double hh=8+(rng()%10);
      d.holes.push_back(make_hole(rng,cx,cy,hw,hh,rng()%2==0));
    }
    PathPlanner planner(d);
    if(!planner.ready()){ std::printf("domain %d planner not ready: %s\n",domain_id,planner.error().c_str()); return 2; }
    for(int q=0;q<25;q++){
      Point s,t;
      for(int tries=0;tries<100;tries++){
        s={-10+(rng()%2300)/10.0, -10+(rng()%1500)/10.0};
        if(geo::point_in_closed_domain(d,s)) break;
      }
      for(int tries=0;tries<100;tries++){
        t={-10+(rng()%2300)/10.0, -10+(rng()%1500)/10.0};
        if(geo::point_in_closed_domain(d,t)) break;
      }
      PathResult pr=planner.solve(s,t);
      BruteResult br=brute_solve(d,s,t);
      ++checks;
      if(!pr.ok() || !br.ok){
        std::printf("FAIL status domain=%d q=%d planner=%d brute=%d\n",domain_id,q,(int)pr.status,br.ok);
        ++failures; continue;
      }
      double tol=1e-11*std::max(1.0,br.len)+1e-12;
      double err=std::abs(pr.length-br.len);
      if(err>tol || pr.points.size()<2){
        std::printf("LENGTH MISMATCH d=%d q=%d ref=%.17g got=%.17g err=%.3g tol=%.3g\n",domain_id,q,br.len,pr.length,err,tol);
        std::printf(" S=(%.12g,%.12g) T=(%.12g,%.12g) holes=%zu planner_pts=",s.x,s.y,t.x,t.y,d.holes.size());
        for(auto p:pr.points) std::printf("(%.8g,%.8g) ",p.x,p.y);
        std::printf("\n brute_pts=");
        for(auto p:br.path) std::printf("(%.8g,%.8g) ",p.x,p.y);
        std::printf("\n");
        if(++failures>12) return 1;
      }
    }
  }
  std::printf("random oracle checks=%d failures=%d\n",checks,failures);
  return failures?1:0;
}
