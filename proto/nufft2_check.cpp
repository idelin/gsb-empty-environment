#include "nufft/nufft.hpp"
#include <iomanip>
#include <iostream>
#include <vector>
using namespace nufft;
using cd=Complex;
int main(){
  PlanConfig cfg; cfg.dim=2; cfg.modes={3,3,1}; cfg.max_points=8; cfg.tolerance=1e-13; cfg.centered_modes=true;
  NufftPlan plan(cfg);
  std::cout<<"M "<<plan.grid_shape()[0]<<","<<plan.grid_shape()[1]<<" m "<<plan.kernel_halfwidth()<<" beta "<<plan.kernel_beta()<<"\n";
  std::vector<double> x={0.1,0.2, 1.0,2.0, 3.0,0.4, 5.1,2.2};
  std::vector<cd> c={cd(1,0),cd(0,1),cd(0.5,-0.5),cd(-0.2,0.7)};
  std::vector<cd> y(9);
  auto st=plan.type1(x,c,y,Sign::Negative);
  std::cout<<"type1 status "<<(int)st<<"\n";
  // direct centered modes -1..1
  std::vector<cd> ref(9);
  for(int i0=-1;i0<=1;i0++)for(int i1=-1;i1<=1;i1++){
    cd s=0; for(int j=0;j<4;j++){double ph=-(i0*x[2*j]+i1*x[2*j+1]); s+=c[j]*cd(cos(ph),sin(ph));}
    ref[(i0+1)*3+(i1+1)]=s;
  }
  double e=0; for(int i=0;i<9;i++){e=std::max(e,std::abs(y[i]-ref[i])); std::cout<<i<<" got "<<y[i]<<" ref "<<ref[i]<<" diff "<<y[i]-ref[i]<<"\n";}
  std::cout<<"max abs "<<e<<"\n";
  std::vector<cd> spec(9); for(int i=0;i<9;i++) spec[i]=cd(i+1,i-4);
  std::vector<cd> z(4);
  st=plan.type2(x,spec,z,Sign::Positive); std::cout<<"type2 status "<<(int)st<<"\n";
  std::vector<cd> zref(4);
  for(int j=0;j<4;j++){cd s=0; int lin=0; for(int i0=-1;i0<=1;i0++)for(int i1=-1;i1<=1;i1++){double ph=i0*x[2*j]+i1*x[2*j+1]; s+=spec[lin++]*cd(cos(ph),sin(ph));} zref[j]=s;}
  for(int j=0;j<4;j++) std::cout<<"z"<<j<<" got "<<z[j]<<" ref "<<zref[j]<<" diff "<<z[j]-zref[j]<<"\n";
  cd L=0,R=0; for(int i=0;i<9;i++) L+=std::conj(y[i])*spec[i]; for(int j=0;j<4;j++) R+=std::conj(c[j])*z[j]; std::cout<<"adj L "<<L<<" R "<<R<<" diff "<<abs(L-R)<<"\n";
}
