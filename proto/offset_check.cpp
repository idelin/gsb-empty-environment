#include "nufft/nufft.hpp"
#include <cmath>
#include <iostream>
#include <random>
#include <vector>
using namespace nufft;
using cd = Complex;
int main() {
  std::mt19937_64 rng(5);
  std::uniform_real_distribution<double> xu(0, kTwoPi), cu(-1, 1);
  const int N = 137, P = 300;
  std::vector<double> x(P); std::vector<cd> c(P);
  for (auto& v : x) v = xu(rng);
  for (auto& v : c) v = cd(cu(rng), cu(rng));
  for (int first : {0, 1000, -500}) {
    PlanConfig cfg; cfg.dim=1; cfg.modes={N,1,1}; cfg.max_points=P; cfg.tolerance=1e-13;
    cfg.centered_modes=false; cfg.mode_first={first,0,0};
    NufftPlan plan(cfg);
    std::vector<cd> y(N);
    Status st=plan.type1(x,c,y,Sign::Negative);
    double err=0, den=0;
    for (int k=0;k<N;k++){ cd ref=0; long double re=0,im=0; for(int j=0;j<P;j++){long double ph=-(long double)(first+k)*(long double)x[j]; long double co=cosl(ph),si=sinl(ph); re+=(long double)c[j].real()*co-(long double)c[j].imag()*si; im+=(long double)c[j].real()*si+(long double)c[j].imag()*co;} cd r((double)re,(double)im); err+=norm(y[k]-r); den+=norm(r);}
    std::cout<<"first="<<first<<" status="<<(int)st<<" rel="<<std::scientific<<std::sqrt(err/den)<<"\n";
    if(st!=Status::Ok || std::sqrt(err/den)>1e-12) return 1;
  }
}
