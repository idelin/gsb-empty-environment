#include <chrono>
#include <cmath>
#include <iostream>
int main() {
  double sink = 0.0;
  for (int rep = 0; rep < 3; ++rep) {
    auto start = std::chrono::steady_clock::now();
    for (long i = 0; i < 200'000'000; ++i)
      sink += std::sin(static_cast<double>(i) * 1.0e-9) *
              std::cos(static_cast<double>(i) * 1.0e-11);
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "rep=" << rep << " seconds=" << seconds << " sink=" << sink << "\n";
  }
}
