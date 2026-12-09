#include "../src/sparse_cholesky.hpp"
#include <cstdio>
#include <random>
#include <vector>
int main() {
  int n = 5;
  std::mt19937_64 rng(12345);
  std::vector<std::vector<double>> a(n, std::vector<double>(n, 0.0));
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j <= i; ++j) {
      double v = (i == j ? 2.0 + n : 0.0) + ((rng() % 100) - 50) / 1000.0;
      a[i][j] = v;
      a[j][i] = v;
    }
  }
  for (int i=0;i<n;i++) {
    double s=0; for(int j=0;j<n;j++) if(j!=i)s+=std::abs(a[i][j]);
    a[i][i]=s+2;
  }
  std::vector<uint32_t> rp(n+1), ci; std::vector<double> av;
  for(int i=0;i<n;i++){rp[i]=ci.size(); for(int j=0;j<n;j++){ci.push_back(j); av.push_back(a[i][j]);}}
  rp[n]=ci.size();
  ccs::detail::SparseCholesky c;
  if(!c.analyze(n,rp.data(),ci.data(),av.data())){printf("an fail\n");return 1;}
  if(!c.numeric_factor(rp.data(),ci.data(),av.data())){printf("fac fail\n");return 1;}
  std::mt19937_64 rng2(12345);
  std::vector<double> b(n),x(n);
  for (int i = 0; i < n; ++i) b[i] = ((rng2() % 1000) - 500) / 100.0;
  c.solve(b.data(),x.data());
  printf("x = %.12g %.12g %.12g\n",x[0],x[1],x[2]);
  for(int i=0;i<n;i++){
    double s=0; for(int j=0;j<n;j++) s+=a[i][j]*x[j];
    printf("row %d: %.12g vs %.12g\n",i,s,b[i]);
  }
  return 0;
}
