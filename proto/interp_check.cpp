#include "nufft/type3.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>
using namespace nufft;
using cd=Complex;
int main(){
  std::mt19937_64 rng(123);
  std::uniform_real_distribution<double> ur(-1,1);
  const int P=120,L=200;
  std::vector<double> u(P),cR(P),cI(P);
  for(auto& v:u)v=0;
  for(auto& v:cR)v=ur(rng);
  for(auto& v:cI)v=ur(rng);
  std::vector<double> w(L);
  for(auto& v:w)v=ur(rng)*30.0;
  for(double guard:{1.25,1.5,2.0}){
    std::uniform_real_distribution<double> ud(-kPi/guard,kPi/guard);
    for(auto& v:u)v=ud(rng);
    std::cout<<"guard "<<guard<<"\n";
    for(int W:{6,8,10,12,16}){
      for(double br:{0.25,0.5,0.75,1.0,1.5,2.0,3.5}){
        double err=0,den=0;
        for(double x:w){
          cd got=0;
          long qn=lround(x); double delta=x-qn;
          for(int a=-W;a<=W;a++){
            long q=qn+a; double t=x-q;
            double wt=windowed_sinc_weight(t,W,br);
            cd sample=0;
            for(int j=0;j<P;j++){double ph=q*u[j]; sample += cd(cR[j],cI[j])*cd(cos(ph),sin(ph));}
            got += sample*wt;
          }
          cd ref=0; for(int j=0;j<P;j++){double ph=x*u[j]; ref += cd(cR[j],cI[j])*cd(cos(ph),sin(ph));}
          err += std::norm(got-ref); den += std::norm(ref);
        }
        std::cout<<"W="<<std::setw(2)<<W<<" br="<<std::fixed<<std::setprecision(2)<<br<<" err="<<std::scientific<<std::sqrt(err/den)<<"\n";
      }
    }
  }
}
