#include "detail/sparse_lu.hpp"
#include <iostream>
#include <vector>
int main(){
  using lpsens::detail::SparseLU;
  int n=2;
  std::vector<int> bp={0,2,4}, bi={0,1,0,1};
  std::vector<double> bx={2,1,1,3};
  SparseLU lu; std::string err;
  bool ok=lu.factorize(n,bp,bi,bx,1e-13,&err);
  std::cout<<"ok="<<ok<<" err="<<err<<"\n";
  std::cout<<"prow "<<lu.pivot_row()[0]<<","<<lu.pivot_row()[1]<<"\n";
  std::cout<<"pos "<<lu.position()[0]<<","<<lu.position()[1]<<"\n";
  std::cout<<"Lp "; for(auto v:lu.l_col_ptr()) std::cout<<v<<" "; std::cout<<"\n";
  std::cout<<"L: ";
  for(size_t e=0;e<lu.l_row().size();++e) std::cout<<"("<<lu.l_row()[e]<<","<<lu.l_value()[e]<<") ";
  std::cout<<"\nU: ";
  for(int k=0;k<n;++k) for(int e=lu.u_col_head()[k];e>=0;e=lu.u_next()[e]) std::cout<<"k"<<k<<"("<<lu.u_row()[e]<<","<<lu.u_value()[e]<<") ";
  std::cout<<"\n";
  std::vector<double> rhs={1,0}, x;
  lu.solve_primal(rhs,x);
  std::cout<<"dense x "<<x[0]<<","<<x[1]<<"\n";
  const std::vector<double>* vals; const std::vector<int32_t>* supp;
  lu.solve_primal_unit(0,vals,supp);
  std::cout<<"unit support "; for(auto p:*supp) std::cout<<p<<" "; std::cout<<"\n";
  std::cout<<"unit vals "; for(auto p:*supp) std::cout<<(*vals)[p]<<" "; std::cout<<"\n";
  std::vector<double> trhs={1,0}, ty;
  lu.solve_transpose(trhs,ty);
  std::cout<<"dense y "<<ty[0]<<","<<ty[1]<<"\n";
  const std::vector<double>* tvals; const std::vector<int32_t>* tsupp;
  lu.solve_transpose_unit(0,tvals,tsupp);
  std::cout<<"tunit support "; for(auto p:*tsupp) std::cout<<p<<" "; std::cout<<"\n";
  std::cout<<"tunit vals "; for(auto p:*tsupp) std::cout<<(*tvals)[p]<<" "; std::cout<<"\n";
}
