#include "mcf/min_cost_flow.hpp"

#include <cstdint>
#include <iostream>

int main() {
  mcf::Arc arcs[8] = {
      {1, 0, 1, -2}, {1, 0, 3, -2}, {1, 0, 3, 1}, {1, 0, 1, -2},
      {0, 2, 1, 4},  {2, 0, 3, -3}, {1, 0, 3, 5}, {1, 2, 3, -5},
  };
  std::int64_t b[3] = {-1, 2, -1};
  mcf::Solver solver;
  solver.reserve(3, 8);
  auto r = solver.solve(3, arcs, 8, b);
  std::cout << mcf::statusName(r.status) << " cost="
            << static_cast<long long>(r.total_cost) << "\n";
  for (std::size_t i = 0; i < 8; ++i) {
    std::cout << i << ":" << r.flows[i] << " ";
  }
  std::cout << "\n";
}
