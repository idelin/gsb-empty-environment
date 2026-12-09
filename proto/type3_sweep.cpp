#include "nufft/type3.hpp"
#include <cmath>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>
using namespace nufft;
using cd=Complex;
static double err(const std::vector<cd>&a,const std::vector<cd>&b){double n=0,d=0;for(size_t i=0;i<a.size();i++){n+=norm(a[i]-b[i]);d+=norm(b[i]);}return sqrt(n/d);}
int main(){
 std::mt19937_64 rng(4004); std::uniform_real_distribution<double> sd(-1,1),td(-4,4),ud(-1,1);
 int P=400,L=300; std::vector<double> sx(P),ty(L); std::vector<cd> c(P);
 for(double&v:sx)v=sd(rng); for(double&v:ty)v=td(rng); for(auto&v:c)v=cd(ud(rng),ud(rng));
 std::vector<cd> ref(L);
 for(int l=0;l<L;l++){cd s=0;for(int j=0;j<P;j++){double ph=-sx[j]*ty[l];s+=c[j]*cd(cos(ph),sin(ph));}ref[l]=s;}
 for(double guard:{2.0,2.5,3.0}) for(int W:{16,18,20}) for(double br:{1.2,1.4,1.6,1.8}) {
  Type3Config cfg; cfg.dim=1; cfg.max_sources=P+10; cfg.max_targets=L+10; cfg.tolerance=1e-13;
  cfg.max_intermediate_modes={20000,1,1}; cfg.nyquist_guard=guard; cfg.interpolation_halfwidth=W; cfg.interpolation_beta_ratio=br;
  Type3Plan plan(cfg); std::vector<cd> out(L); auto st=plan.type3(sx,c,ty,out,Sign::Negative);
  std::cout<<"guard="<<guard<<" W="<<W<<" br="<<br<<" st="<<(int)st<<" err="<<std::scientific<<err(out,ref)<<"\n";
 }
}
