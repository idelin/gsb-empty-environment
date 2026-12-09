#include "../src/sparse_cholesky.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

int main() {
  std::mt19937_64 rng(12345);
  for (int trial = 0; trial < 20; ++trial) {
    int n = 5 + trial * 7;
    std::vector<std::vector<double>> a(n, std::vector<double>(n, 0.0));
    for (int i = 0; i < n; ++i) {
      for (int j = 0; j <= i; ++j) {
        double v = (i == j ? 2.0 + n : 0.0) +
                   (static_cast<long long>(rng() % 100) - 50) / 1000.0;
        a[i][j] = v;
        a[j][i] = v;
      }
      a[i][i] += 2.0 * n;
    }
    // Enforce strict diagonal dominance.
    for (int i = 0; i < n; ++i) {
      double s = 0;
      for (int j = 0; j < n; ++j)
        if (j != i) s += std::abs(a[i][j]);
      a[i][i] = s + 2.0;
    }
    std::vector<uint32_t> rp(n + 1), ci;
    std::vector<double> av;
    for (int i = 0; i < n; ++i) {
      rp[i] = static_cast<uint32_t>(ci.size());
      for (int j = 0; j < n; ++j) {
        if (a[i][j] != 0.0) {
          ci.push_back(static_cast<uint32_t>(j));
          av.push_back(a[i][j]);
        }
      }
    }
    rp[n] = static_cast<uint32_t>(ci.size());
    ccs::detail::SparseCholesky chol;
    if (!chol.analyze(n, rp.data(), ci.data(), av.data())) {
      std::printf("analyze fail trial %d\n", trial);
      return 1;
    }
    if (!chol.numeric_factor(rp.data(), ci.data(), av.data())) {
      std::printf("factor fail trial %d\n", trial);
      return 1;
    }
    std::vector<double> b(n), x(n);
    for (int i = 0; i < n; ++i)
      b[i] = (static_cast<long long>(rng() % 1000) - 500) / 100.0;
    chol.solve(b.data(), x.data());
    std::vector<double> xr(n);
    {
      std::vector<std::vector<double>> l(n, std::vector<double>(n, 0.0));
      for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
          double s = a[i][j];
          for (int k = 0; k < j; ++k) s -= l[i][k] * l[j][k];
          if (i == j) l[i][i] = std::sqrt(s);
          else l[i][j] = s / l[j][j];
        }
      }
      std::vector<double> y(n);
      for (int i = 0; i < n; ++i) {
        double s = b[i];
        for (int k = 0; k < i; ++k) s -= l[i][k] * y[k];
        y[i] = s / l[i][i];
      }
      for (int i = n - 1; i >= 0; --i) {
        double s = y[i];
        for (int k = i + 1; k < n; ++k) s -= l[k][i] * xr[k];
        xr[i] = s / l[i][i];
      }
    }
    double refdiff=0;
    for(int i=0;i<n;i++) refdiff=std::max(refdiff,std::abs(x[i]-xr[i]));
    double refres=0; for(int i=0;i<n;i++){double s=0;for(int j=0;j<n;j++)s+=a[i][j]*xr[j];refres=std::max(refres,std::abs(s-b[i]));}
    std::vector<double> xg=xr;
    {
      std::vector<std::vector<double>> m(n, std::vector<double>(n+1));
      for(int i=0;i<n;i++){for(int j=0;j<n;j++)m[i][j]=a[i][j]; m[i][n]=b[i];}
      for(int i=0;i<n;i++){
        int piv=i; for(int r=i+1;r<n;r++) if(std::abs(m[r][i])>std::abs(m[piv][i])) piv=r;
        std::swap(m[i],m[piv]);
        double d=m[i][i];
        for(int j=i;j<=n;j++) m[i][j]/=d;
        for(int r=0;r<n;r++) if(r!=i){
          double f=m[r][i]; if(f==0) continue;
          for(int j=i;j<=n;j++) m[r][j]-=f*m[i][j];
        }
      }
      for(int i=0;i<n;i++) xg[i]=m[i][n];
    }
    double gdiff=0; for(int i=0;i<n;i++) gdiff=std::max(gdiff,std::abs(x[i]-xg[i]));
    double gres=0; for(int i=0;i<n;i++){double s=0;for(int j=0;j<n;j++)s+=a[i][j]*xg[j];gres=std::max(gres,std::abs(s-b[i]));}
    double maxr = 0;
    for (int i = 0; i < n; ++i) {
      double s = 0;
      for (int j = 0; j < n; ++j) s += a[i][j] * x[j];
      maxr = std::max(maxr, std::abs(s - b[i]));
    }
    std::printf("trial %d n %d err %.3e refdiff %.3e refres %.3e gdiff %.3e gres %.3e bmax %.3e\n", trial, n, maxr, refdiff, refres, gdiff, gres, [&]{double m=0;for(double v:b)m=std::max(m,std::abs(v));return m;}());
    if (maxr > 1e-9) {
      double asym=0, mind=1e300, maxoff=0;
      for(int i=0;i<n;i++){ mind=std::min(mind,a[i][i]); for(int j=0;j<n;j++){asym=std::max(asym,std::abs(a[i][j]-a[j][i])); if(i!=j)maxoff=std::max(maxoff,std::abs(a[i][j]));}}
      std::printf("asym %.3e mind %.3e maxoff %.3e\n",asym,mind,maxoff);
      std::printf("A00=%.17g A01=%.17g A11=%.17g\n", a[0][0], a[0][1], a[1][1]);
      for (int i=0;i<n;i++) std::printf("b[%d]=%.17g x=%.17g\n",i,b[i],x[i]);
      return 2;
    }
  }
  return 0;
}
