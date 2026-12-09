#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <iostream>
#include <random>
#include <numeric>
#include <vector>
using cd = std::complex<double>;
static double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int main(int argc, char** argv) {
  int dim = argc > 1 ? atoi(argv[1]) : 2;
  int N = argc > 2 ? atoi(argv[2]) : 1000;
  int M = argc > 3 ? atoi(argv[3]) : 2048;
  int m = argc > 4 ? atoi(argv[4]) : 8;
  long P = argc > 5 ? atol(argv[5]) : 1000000;
  int do_sort = argc > 6 ? atoi(argv[6]) : 0;
  std::mt19937_64 rng(1);
  std::uniform_real_distribution<double> u(0, 1);
  std::vector<double> x((size_t)P * dim);
  std::vector<cd> c(P);
  for (auto& v : x) v = u(rng) * M;
  for (auto& v : c) v = cd(u(rng)-.5, u(rng)-.5);
  size_t grid_n = 1;
  for (int d=0;d<dim;d++) grid_n *= M;
  std::vector<cd> g(grid_n);
  std::vector<uint32_t> key(P), order(P);
  std::iota(order.begin(), order.end(), 0);
  for (long j=0;j<P;j++) {
    long b0 = dim>=1 ? lround(x[(size_t)j*dim+0]) : 0;
    long b1 = dim>=2 ? lround(x[(size_t)j*dim+1]) : 0;
    if (dim==1) key[j]=(uint32_t)((b0%M+M)%M);
    else if (dim==2) key[j]=(uint32_t)(((b0%M+M)%M)*M + ((b1%M+M)%M));
    else { long b2=lround(x[(size_t)j*dim+2]); key[j]=(uint32_t)((((b0%M+M)%M)*M+((b1%M+M)%M))*M+((b2%M+M)%M)); }
  }
  double best = 1e9;
  for (int rep=0; rep<5; ++rep) {
    std::fill(g.begin(), g.end(), cd(0,0));
    double t0=now_s();
    if (do_sort) std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b){ return key[a] < key[b]; });
    double t_sort=now_s();
    for (long jj=0;jj<P;jj++) {
      long j = do_sort ? order[jj] : jj;
      double delta[3]; int base[3], idx[3][25]; double w[3][25];
      for (int d=0;d<dim;d++) {
        double t=x[(size_t)j*dim+d];
        long b=lround(t);
        delta[d]=t-(double)b;
        base[d]=(int)b;
        for (int a=-m;a<=m;a++) {
          double z=double(a)-delta[d];
          w[d][a+m]=std::exp(-0.25*z*z);
          long L=b+a; int q=(int)(L%M); if(q<0)q+=M;
          idx[d][a+m]=q;
        }
      }
      cd cj=c[j];
      if (dim==1) {
        for (int a=0;a<2*m+1;a++) g[idx[0][a]] += cj*w[0][a];
      } else if (dim==2) {
        for (int a=0;a<2*m+1;a++) {
          cd ca=cj*w[0][a];
          size_t row=(size_t)idx[0][a]*M;
          for (int b=0;b<2*m+1;b++) g[row+idx[1][b]] += ca*w[1][b];
        }
      } else {
        for (int a=0;a<2*m+1;a++) {
          cd ca=cj*w[0][a];
          size_t i0=(size_t)idx[0][a];
          for (int b=0;b<2*m+1;b++) {
            cd cab=ca*w[1][b];
            size_t plane=(i0*M+idx[1][b])*M;
            for (int cc=0;cc<2*m+1;cc++) g[plane+idx[2][cc]] += cab*w[2][cc];
          }
        }
      }
    }
    double dt=now_s()-t0; best=std::min(best,dt);
    std::cerr << "rep " << rep << " total " << dt*1000 << " ms sort " << (t_sort-t0)*1000 << " spread " << (now_s()-t_sort)*1000 << " checksum " << g[0].real() << "\n";
  }
  std::cout << "dim="<<dim<<" N="<<N<<" M="<<M<<" m="<<m<<" P="<<P<<" sort="<<do_sort<<" best_total="<<best*1000<<" ms updates="<<P*pow(2*m+1,dim)<<"\n";
}
