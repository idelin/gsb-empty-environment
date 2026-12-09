#include "mcf/min_cost_flow.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

struct Graph {
  std::vector<mcf::Arc> arcs;
  std::vector<std::int64_t> supplies;
};

Graph makeGraph(std::size_t n, std::size_t m, std::size_t pairs,
                std::uint64_t seed) {
  Graph g;
  g.arcs.reserve(m);
  g.supplies.assign(n, 0);
  std::mt19937_64 rng(seed);
  std::vector<std::int64_t> phi(n, 0);
  for (std::size_t v = 0; v < n; ++v) {
    phi[v] = static_cast<std::int64_t>(rng() % 100000u);
  }

  const std::size_t ring = std::min(n, m);
  for (std::size_t i = 0; i < ring; ++i) {
    mcf::Arc a;
    a.from = static_cast<std::int64_t>(i);
    a.to = static_cast<std::int64_t>((i + 1u) % n);
    a.capacity = std::uint64_t{1} << 40u;
    a.cost = phi[static_cast<std::size_t>(a.to)] -
             phi[static_cast<std::size_t>(a.from)] + 50;
    g.arcs.push_back(a);
  }

  for (std::size_t i = ring; i < m; ++i) {
    mcf::Arc a;
    const std::size_t u = static_cast<std::size_t>(rng() % n);
    std::size_t v = 0;
    if (i % 97u == 0u) {
      v = static_cast<std::size_t>(rng() % n);
    } else {
      v = (u + 1u + static_cast<std::size_t>(rng() % 64u)) % n;
    }
    a.from = static_cast<std::int64_t>(u);
    a.to = static_cast<std::int64_t>(v);
    const unsigned scale = static_cast<unsigned>(i % 9u);
    a.capacity = (std::uint64_t{1} << (scale * 7u)) +
                 static_cast<std::uint64_t>(rng() % 1000u);
    a.cost = phi[v] - phi[u] +
             static_cast<std::int64_t>(rng() % 20001u);
    g.arcs.push_back(a);
  }

  for (std::size_t i = 0; i < pairs; ++i) {
    const std::size_t u = static_cast<std::size_t>(rng() % n);
    const std::size_t v = static_cast<std::size_t>(rng() % n);
    if (u == v) {
      continue;
    }
    const std::int64_t amount = 1 + static_cast<std::int64_t>(rng() % 20u);
    g.supplies[u] += amount * 1000;
    g.supplies[v] -= amount * 1000;
  }
  return g;
}

double seconds(std::chrono::steady_clock::time_point a,
               std::chrono::steady_clock::time_point b) {
  return std::chrono::duration<double>(b - a).count();
}

}  // namespace

int main(int argc, char** argv) {
  const std::size_t n =
      argc > 1 ? static_cast<std::size_t>(std::stoull(argv[1])) : 200000u;
  const std::size_t m =
      argc > 2 ? static_cast<std::size_t>(std::stoull(argv[2])) : 1000000u;

  const std::size_t pairs =
      argc > 4 ? static_cast<std::size_t>(std::stoull(argv[4])) : n / 16u;
  Graph g = makeGraph(n, m, pairs, 0x983475u);
  mcf::Solver solver;
  solver.reserve(n, m);
  mcf::SolveOptions options;
  if (argc > 3 && std::string(argv[3]) == "cs") {
    options.algorithm = mcf::Algorithm::CostScaling;
  } else if (argc > 3 && std::string(argv[3]) == "ssp") {
    options.algorithm = mcf::Algorithm::SuccessiveShortestPath;
  }

  auto warm =
      solver.solve(n, g.arcs.data(), g.arcs.size(), g.supplies.data(), options);
  std::cout << "status=" << mcf::statusName(warm.status)
            << " phases=" << warm.phases << " relabels=" << warm.relabels
            << " pushes=" << warm.pushes << "\n";
  if (warm.status != mcf::Status::Optimal) {
    return 1;
  }

  std::vector<double> times;
  for (std::size_t i = 0; i < 5; ++i) {
    const auto start = std::chrono::steady_clock::now();
    auto result = solver.solve(n, g.arcs.data(), g.arcs.size(),
                               g.supplies.data(), options);
    const auto stop = std::chrono::steady_clock::now();
    if (result.status != mcf::Status::Optimal) {
      std::cerr << "steady solve failed\n";
      return 2;
    }
    times.push_back(seconds(start, stop));
  }
  std::sort(times.begin(), times.end());
  std::cout << "median_ms=" << times[times.size() / 2] * 1e3
            << " best_ms=" << times.front() * 1e3
            << " workspace_mb=" << solver.workspace_bytes() / (1024.0 * 1024.0)
            << "\n";
  return 0;
}
