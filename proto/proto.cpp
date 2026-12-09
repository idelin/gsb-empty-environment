#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>

using cd = std::complex<double>;
static constexpr double PI = 3.141592653589793238462643383279502884;

struct Fft1d {
  int n = 0;
  std::vector<int> rev;
  std::vector<cd> root;
  explicit Fft1d(int n_) : n(n_), rev(n_), root(n_ / 2) {
    for (int i = 0; i < n; ++i) {
      int x = i, r = 0;
      for (int b = 0; b < __builtin_ctz((unsigned)n) ? 0 : 0; ++b) {}
      int bits = 0;
      while ((1 << bits) < n) ++bits;
      for (int b = 0; b < bits; ++b) r = (r << 1) | ((x >> b) & 1);
      rev[i] = r;
    }
    for (int j = 0; j < n / 2; ++j) root[j] = cd(std::cos(-2 * PI * j / n), std::sin(-2 * PI * j / n));
  }
  void run(cd* a, int stride, int sign) const {
    for (int i = 0; i < n; ++i)
      if (i < rev[i]) std::swap(a[i * stride], a[rev[i] * stride]);
    for (int len = 2; len <= n; len <<= 1) {
      int half = len >> 1, step = n / len;
      for (int base = 0; base < n; base += len) {
        for (int j = 0; j < half; ++j) {
          cd w = root[j * step];
          if (sign > 0) w = std::conj(w);
          cd u = a[(base + j) * stride];
          cd v = a[(base + j + half) * stride] * w;
          a[(base + j) * stride] = u + v;
          a[(base + j + half) * stride] = u - v;
        }
      }
    }
  }
};

double bessel_i0(double x) {
  double y = x * x / 4.0;
  double term = 1.0, sum = 1.0;
  for (int k = 1; k < 100; ++k) {
    term *= y / (double(k) * double(k));
    sum += term;
    if (term < 1e-18 * sum) break;
  }
  return sum;
}

enum class Kernel { KB, ES, Gaussian };

double kernel_value(double u, int m, double beta, Kernel kind) {
  double z = u / double(m);
  if (std::abs(z) >= 1.0) return 0.0;
  double q = std::sqrt(std::max(0.0, 1.0 - z * z));
  if (kind == Kernel::KB) return bessel_i0(beta * q) / bessel_i0(beta);
  if (kind == Kernel::ES) return std::exp(beta * (q - 1.0));
  return std::exp(-beta * u * u);
}

double kernel_ft(double xi, int m, double beta, Kernel kind) {
  if (kind == Kernel::Gaussian) {
    return std::sqrt(PI / beta) * std::exp(-PI * PI * xi * xi / beta);
  }
  double k = 2 * PI * m * xi;
  double denom;
  double special;
  if (beta * beta >= k * k) {
    double s = std::sqrt(beta * beta - k * k);
    special = 2.0 * std::sinh(s) / s;
  } else {
    double s = std::sqrt(k * k - beta * beta);
    special = 2.0 * std::sin(s) / s;
  }
  return double(m) / bessel_i0(beta) * special;
}

struct Config {
  int n = 64;
  int M = 128;
  int m = 8;
  double beta = 20.0;
  Kernel kernel = Kernel::KB;
  int sign = -1;
};

std::vector<cd> nufft1d_type1(const std::vector<double>& x, const std::vector<cd>& c, const Config& cfg) {
  int P = (int)x.size(), N = cfg.n, M = cfg.M, K0 = N / 2;
  std::vector<cd> g(M, 0), out(N);
  Fft1d fft(M);
  for (int j = 0; j < P; ++j) {
    double xf = std::fmod(x[j], 2 * PI);
    if (xf < 0) xf += 2 * PI;
    double phase0 = cfg.sign * K0 * xf;
    cd cj = c[j] * cd(std::cos(phase0), std::sin(phase0));
    double t = xf * M / (2 * PI);
    long B = std::lround(t);
    double delta = t - double(B);
    for (int a = -cfg.m; a <= cfg.m; ++a) {
      double w = kernel_value(double(a) - delta, cfg.m, cfg.beta, cfg.kernel);
      long L = B + a;
      int idx = int((L % M + M) % M);
      g[idx] += cj * w;
    }
  }
  fft.run(g.data(), 1, cfg.sign);
  for (int i = 0; i < N; ++i) {
    int r = i - K0;
    int q = r < 0 ? M + r : r;
    double phi = kernel_ft(double(r) / M, cfg.m, cfg.beta, cfg.kernel);
    out[i] = g[q] / phi;
  }
  return out;
}

std::vector<cd> direct1d(const std::vector<double>& x, const std::vector<cd>& c, int N, int sign) {
  int P = (int)x.size();
  std::vector<cd> y(N);
  for (int i = 0; i < N; ++i) {
    long double re = 0, im = 0;
    int k = i;
    for (int j = 0; j < P; ++j) {
      long double ang = (long double)sign * k * (long double)x[j];
      long double co = cosl(ang), si = sinl(ang);
      re += (long double)c[j].real() * co - (long double)c[j].imag() * si;
      im += (long double)c[j].real() * si + (long double)c[j].imag() * co;
    }
    y[i] = cd((double)re, (double)im);
  }
  return y;
}

double relerr(const std::vector<cd>& a, const std::vector<cd>& b) {
  double na = 0, nb = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    na += std::norm(a[i] - b[i]);
    nb += std::norm(b[i]);
  }
  return std::sqrt(na) / std::sqrt(nb);
}

void test1d(int P, int N, int M, int m, double beta, Kernel k, uint64_t seed, bool clustered) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> uni(0, 2 * PI);
  std::normal_distribution<double> norm(0, 0.08 * 2 * PI);
  std::vector<double> x(P);
  std::vector<cd> c(P);
  std::uniform_real_distribution<double> ur(0, 1);
  for (int j = 0; j < P; ++j) {
    if (clustered && (j % 2 == 0)) x[j] = std::fmod(uni(rng) * 0.02 + norm(rng) * 0.02 + 2 * PI, 2 * PI);
    else x[j] = uni(rng);
    if (x[j] < 0) x[j] += 2 * PI;
    c[j] = cd(ur(rng) - 0.5, ur(rng) - 0.5);
    if (j == 0) c[j] = cd(0, 0);
  }
  Config cfg{N, M, m, beta, k, -1};
  auto got = nufft1d_type1(x, c, cfg);
  auto ref = direct1d(x, c, N, -1);
  std::cout << "1d P=" << P << " N=" << N << " M=" << M << " m=" << m << " b=" << beta
            << " k=" << int(k) << " cl=" << clustered << " err=" << std::scientific << relerr(got, ref) << "\n";
}

int main() {
  std::cout << std::scientific << std::setprecision(3);
  for (int m : {2, 3, 4, 5, 7, 9}) {
    for (double ratio : {2.0, 3.0, 4.0, 5.0, 6.0, 8.0}) {
      double beta = ratio * m;
      test1d(12000, 256, 512, m, beta, Kernel::KB, 123, false);
      test1d(12000, 256, 512, m, beta, Kernel::KB, 124, true);
    }
  }
  return 0;
}
