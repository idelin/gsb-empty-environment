#include "nufft/core.hpp"
#include <iostream>
#include <vector>
#include <cmath>
#include <iomanip>
using namespace nufft;
int main() {
  const int M0=4,M1=4;
  Radix2Fft f0(M0), f1(M1);
  std::vector<Complex> g(M0*M1);
  for (int i=0;i<M0;i++) for(int j=0;j<M1;j++) g[i*M1+j]=Complex(i+1,j+2);
  std::vector<Complex> ref=g;
  // naive 2D forward negative
  std::vector<Complex> h(M0*M1);
  for(int q0=0;q0<M0;q0++) for(int q1=0;q1<M1;q1++){ Complex s=0; for(int i=0;i<M0;i++)for(int j=0;j<M1;j++){ double a=-2*kPi*(q0*i/M0+q1*j/M1); s+=g[i*M1+j]*Complex(cos(a),sin(a));} h[q0*M1+q1]=s;}
  for(int fast=0;fast<M1;fast++) f0.transform(g.data()+fast,M1,-1,M0);
  for(int outer=0;outer<M0;outer++) f1.transform(g.data()+outer*M1,1,-1,M1);
  double err=0; for(size_t i=0;i<g.size();i++) err=std::max(err,std::abs(g[i]-h[i]));
  std::cout<<"2d fft max err "<<err<<"\n";
  for(int q0=0;q0<M0;q0++){for(int q1=0;q1<M1;q1++) std::cout<<std::fixed<<std::setprecision(3)<<g[q0*M1+q1]<<" "; std::cout<<"\n";}
  return err>1e-12;
}
