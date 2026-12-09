#include "mcf/min_cost_flow.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <vector>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocations{0};

}  // namespace

void* operator new(std::size_t size) {
  if (g_track_allocations.load(std::memory_order_relaxed)) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  }
  if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
    return ptr;
  }
  throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
  if (g_track_allocations.load(std::memory_order_relaxed)) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  }
  if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
    return ptr;
  }
  throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }

namespace {

using mcf::Arc;
using mcf::Problem;
using mcf::Solver;
using mcf::Status;
using mcf::WideCost;

struct ReferenceResult {
  bool has_negative_cycle = false;
  bool feasible = false;
  WideCost cost = 0;
};

bool referenceNegativeCycle(std::size_t n, const std::vector<Arc>& arcs) {
  if (n == 0) {
    return false;
  }
  std::vector<WideCost> dist(n, 0);
  for (std::size_t pass = 0; pass < n; ++pass) {
    bool changed = false;
    for (const Arc& a : arcs) {
      if (a.capacity == 0) {
        continue;
      }
      const std::size_t u = static_cast<std::size_t>(a.from);
      const std::size_t v = static_cast<std::size_t>(a.to);
      const WideCost candidate = dist[u] + static_cast<WideCost>(a.cost);
      if (candidate < dist[v]) {
        dist[v] = candidate;
        changed = true;
      }
    }
    if (!changed) {
      return false;
    }
    if (pass + 1 == n) {
      return true;
    }
  }
  return true;
}

ReferenceResult referenceSolve(std::size_t n, const std::vector<Arc>& arcs,
                               const std::vector<std::int64_t>& supplies) {
  ReferenceResult out;
  out.has_negative_cycle = referenceNegativeCycle(n, arcs);
  if (out.has_negative_cycle) {
    return out;
  }
  if (arcs.size() > 9) {
    return out;
  }

  std::vector<std::uint64_t> flow(arcs.size(), 0);
  std::vector<WideCost> balance(n, 0);
  bool found = false;
  WideCost best = 0;
  while (true) {
    std::fill(balance.begin(), balance.end(), WideCost{0});
    for (std::size_t i = 0; i < arcs.size(); ++i) {
      balance[static_cast<std::size_t>(arcs[i].from)] +=
          static_cast<WideCost>(flow[i]);
      balance[static_cast<std::size_t>(arcs[i].to)] -=
          static_cast<WideCost>(flow[i]);
    }
    bool okay = true;
    for (std::size_t v = 0; v < n; ++v) {
      if (balance[v] != static_cast<WideCost>(supplies[v])) {
        okay = false;
        break;
      }
    }
    if (okay) {
      WideCost cost = 0;
      for (std::size_t i = 0; i < arcs.size(); ++i) {
        cost += static_cast<WideCost>(arcs[i].cost) *
                static_cast<WideCost>(flow[i]);
      }
      if (!found || cost < best) {
        best = cost;
        found = true;
      }
    }

    std::size_t i = 0;
    while (i < arcs.size() && flow[i] == arcs[i].capacity) {
      flow[i] = 0;
      ++i;
    }
    if (i == arcs.size()) {
      break;
    }
    ++flow[i];
  }
  out.feasible = found;
  out.cost = best;
  return out;
}

std::string CertificateFailure(std::size_t n, const std::vector<Arc>& arcs,
                               const std::vector<std::int64_t>& supplies,
                               const mcf::SolveResult& result) {
  if (result.status != Status::Optimal) {
    return "expected optimal, got " + std::string(mcf::statusName(result.status));
  }
  std::vector<WideCost> balance(n, 0);
  for (std::size_t i = 0; i < arcs.size(); ++i) {
    const std::uint64_t f = result.flows[i];
    if (f > arcs[i].capacity) {
      return "capacity violated";
    }
    balance[static_cast<std::size_t>(arcs[i].from)] += static_cast<WideCost>(f);
    balance[static_cast<std::size_t>(arcs[i].to)] -= static_cast<WideCost>(f);
  }
    for (std::size_t v = 0; v < n; ++v) {
    if (balance[v] != static_cast<WideCost>(supplies[v])) {
      return "conservation violated at " + std::to_string(v);
    }
  }
  for (std::size_t i = 0; i < arcs.size(); ++i) {
    const std::size_t u = static_cast<std::size_t>(arcs[i].from);
    const std::size_t v = static_cast<std::size_t>(arcs[i].to);
    const std::uint64_t f = result.flows[i];
    const WideCost c = static_cast<WideCost>(arcs[i].cost);
    if (f < arcs[i].capacity &&
        c + result.potentials[u] - result.potentials[v] < 0) {
      return "forward reduced cost negative";
    }
    if (f > 0 && -c + result.potentials[v] - result.potentials[u] < 0) {
      return "reverse reduced cost negative";
    }
  }
  WideCost total = 0;
  for (std::size_t i = 0; i < arcs.size(); ++i) {
    total += static_cast<WideCost>(arcs[i].cost) *
             static_cast<WideCost>(result.flows[i]);
  }
  if (total != result.total_cost) {
    return "total cost mismatch";
  }
  return {};
}

void CheckBasic() {
  {
    Solver s;
    Problem p;
    auto r = s.solve(p);
    assert(r.status == Status::Optimal);
    assert(r.total_cost == 0);
  }

  {
    Arc a{0, 1, 10, 5};
    std::int64_t b[2] = {7, -7};
    Solver s;
    s.reserve(2, 1);
    auto r = s.solve(2, &a, 1, b);
    assert(r.status == Status::Optimal);
    assert(r.flows[0] == 7);
    assert(r.total_cost == 35);
    assert(CertificateFailure(2, {a}, {7, -7}, r).empty());
  }

  {
    Arc a{0, 0, 9, -3};
    std::int64_t b[1] = {0};
    Solver s;
    auto r = s.solve(1, &a, 1, b);
    assert(r.status == Status::NegativeCycle);
  }

  {
    Arc a{0, 1, 0, -100};
    std::int64_t b[2] = {0, 0};
    Solver s;
    auto r = s.solve(2, &a, 1, b);
    assert(r.status == Status::Optimal);
    assert(r.flows[0] == 0);
  }

  {
    Arc a{0, 1, 10, 1};
    std::int64_t b[2] = {5, -4};
    Solver s;
    auto r = s.solve(2, &a, 1, b);
    assert(r.status == Status::SupplyMismatch);
  }

  {
    Arc a{0, 2, 10, 1};
    std::int64_t b[2] = {1, -1};
    Solver s;
    auto r = s.solve(2, &a, 1, b);
    assert(r.status == Status::InvalidInput);
  }

  {
    Arc a{0, 1, 0, 1};
    std::int64_t b[2] = {1, -1};
    Solver s;
    auto r = s.solve(2, &a, 1, b);
    assert(r.status == Status::Infeasible);
  }

  {
    Arc arcs[3] = {
        {0, 1, 5, 9},
        {0, 1, 5, 1},
        {1, 0, 5, 2},
    };
    std::int64_t b[2] = {6, -6};
    Solver s;
    auto r = s.solve(2, arcs, 3, b);
    assert(r.status == Status::Optimal);
    assert(r.total_cost == 14);
    assert(r.flows[0] == 1 && r.flows[1] == 5 && r.flows[2] == 0);
  }

  {
    const std::int64_t demand = std::numeric_limits<std::int64_t>::max();
    const std::uint64_t capacity = static_cast<std::uint64_t>(demand);
    Arc arcs[2] = {
        {0, 1, capacity, std::numeric_limits<std::int64_t>::max()},
        {1, 0, capacity, 0},
    };
    std::int64_t b[2] = {demand, -demand};
    Solver s;
    auto r = s.solve(2, arcs, 2, b);
    assert(r.status == Status::Optimal);
    const WideCost expected =
        static_cast<WideCost>(demand) * static_cast<WideCost>(demand);
    assert(r.total_cost == expected);
  }
}

void CheckRandomAgainstBruteForce() {
  std::mt19937_64 rng(0x5eed1234u);
  Solver solver;

  for (std::size_t trial = 0; trial < 500; ++trial) {
    const std::size_t n = 1 + static_cast<std::size_t>(rng() % 6);
    const std::size_t m = 1 + static_cast<std::size_t>(rng() % 8);
    std::vector<Arc> arcs;
    arcs.reserve(m);
    for (std::size_t i = 0; i < m; ++i) {
      Arc a;
      a.from = static_cast<std::int64_t>(rng() % n);
      a.to = static_cast<std::int64_t>(rng() % n);
      a.capacity = rng() % 4;
      a.cost = static_cast<std::int64_t>(rng() % 11) - 5;
      arcs.push_back(a);
    }
    std::vector<std::int64_t> supplies(n, 0);
    WideCost sum = 0;
    for (std::size_t v = 0; v + 1 < n; ++v) {
      supplies[v] = static_cast<std::int64_t>(rng() % 7) - 3;
      sum += supplies[v];
    }
    supplies[n - 1] = -static_cast<std::int64_t>(sum);

    const ReferenceResult ref = referenceSolve(n, arcs, supplies);
    solver.reserve(std::max(solver.prepared_vertices(), n),
                   std::max(solver.prepared_arcs(), m));
    for (mcf::Algorithm algorithm :
         {mcf::Algorithm::NetworkSimplex,
          mcf::Algorithm::SuccessiveShortestPath}) {
      mcf::SolveOptions options;
      options.algorithm = algorithm;
      auto result =
          solver.solve(n, arcs.data(), arcs.size(), supplies.data(), options);

      if (ref.has_negative_cycle) {
        assert(result.status == Status::NegativeCycle);
        continue;
      }
      if (!ref.feasible) {
        assert(result.status == Status::Infeasible);
        continue;
      }
      assert(result.status == Status::Optimal);
      if (result.total_cost != ref.cost) {
        std::cerr << "trial " << trial << " cost mismatch\n";
      std::cerr << "n=" << n << " m=" << arcs.size() << "\n";
      for (const Arc& a : arcs) {
        std::cerr << "arc " << a.from << " " << a.to << " " << a.capacity
                  << " " << a.cost << "\n";
      }
      std::cerr << "b:";
      for (std::int64_t x : supplies) {
        std::cerr << " " << x;
      }
      std::cerr << "\nref=" << static_cast<long long>(ref.cost)
                << " got=" << static_cast<long long>(result.total_cost) << "\n";
      std::cerr << "flows:";
      for (std::size_t i = 0; i < arcs.size(); ++i) {
        std::cerr << " " << result.flows[i];
      }
        std::cerr << "\n";
        std::abort();
      }
      const std::string failure =
          CertificateFailure(n, arcs, supplies, result);
      if (!failure.empty()) {
        std::cerr << "trial " << trial << ": " << failure << "\n";
        std::abort();
      }
    }
  }
}

void CheckDisconnectedAndParallel() {
  Arc arcs[4] = {
      {0, 1, 4, -2},
      {0, 1, 4, 1},
      {2, 3, 7, 3},
      {3, 3, 2, 0},
  };
  std::int64_t b[4] = {3, -3, 2, -2};
  Solver s;
  auto r = s.solve(4, arcs, 4, b);
  assert(r.status == Status::Optimal);
  assert(r.flows[0] == 3 && r.flows[1] == 0 && r.flows[2] == 2);
  assert(r.total_cost == 0);
}

void CheckSteadyStateDoesNotAllocate() {
  constexpr std::size_t n = 32;
  constexpr std::size_t m = 96;
  std::vector<Arc> arcs;
  arcs.reserve(m);
  for (std::size_t i = 0; i < m; ++i) {
    Arc a;
    a.from = static_cast<std::int64_t>(i % n);
    a.to = static_cast<std::int64_t>((i * 17u + 3u) % n);
    a.capacity = 100 + i;
    a.cost = static_cast<std::int64_t>(i % 19);
    arcs.push_back(a);
  }
  std::vector<std::int64_t> supplies(n, 0);
  supplies[0] = 64;
  supplies[n / 2] = -64;

  Solver solver;
  solver.reserve(n, m);
  auto warm = solver.solve(n, arcs.data(), m, supplies.data());
  assert(warm.status == Status::Optimal);

  g_allocations.store(0, std::memory_order_relaxed);
  g_track_allocations.store(true, std::memory_order_relaxed);
  auto steady = solver.solve(n, arcs.data(), m, supplies.data());
  g_track_allocations.store(false, std::memory_order_relaxed);
  assert(steady.status == Status::Optimal);
  assert(g_allocations.load(std::memory_order_relaxed) == 0);
  assert(solver.workspace_bytes() <= 128u * m + 128u * n);
}

}  // namespace

int main() {
  CheckBasic();
  CheckDisconnectedAndParallel();
  CheckRandomAgainstBruteForce();
  CheckSteadyStateDoesNotAllocate();
  std::cout << "mcf tests passed\n";
  return 0;
}
