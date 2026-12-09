#include "nufft/nufft.hpp"

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <new>
#include <vector>

using namespace nufft;
using cd = Complex;

static std::atomic<long long> g_allocations{0};

void* operator new(std::size_t size) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  void* pointer = std::malloc(size);
  if (pointer == nullptr) throw std::bad_alloc();
  return pointer;
}

void* operator new[](std::size_t size) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  void* pointer = std::malloc(size);
  if (pointer == nullptr) throw std::bad_alloc();
  return pointer;
}

void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

int main() {
  PlanConfig config;
  config.dim = 2;
  config.modes = {37, 41, 1};
  config.max_points = 128;
  config.tolerance = 1.0e-13;
  NufftPlan plan(config);

  Type3Config type3_config;
  type3_config.dim = 2;
  type3_config.max_sources = 128;
  type3_config.max_targets = 128;
  type3_config.tolerance = 1.0e-13;
  type3_config.max_intermediate_modes = {256, 256, 1};
  Type3Plan type3_plan(type3_config);

  constexpr std::size_t points = 96;
  constexpr std::size_t modes = 37 * 41;
  std::vector<double> coordinates(points * 2);
  std::vector<double> targets(points * 2);
  std::vector<cd> values(points);
  std::vector<cd> spectrum(modes);
  std::vector<cd> output(modes);
  std::vector<cd> evaluated(points);
  std::vector<cd> type3_output(points);
  for (std::size_t i = 0; i < points * 2; ++i) coordinates[i] = 0.01 * static_cast<double>(i + 1);
  for (std::size_t i = 0; i < points * 2; ++i) targets[i] = 0.03 * static_cast<double>(i + 1) - 2.0;
  for (std::size_t i = 0; i < points; ++i) values[i] = cd(0.01 * i, -0.02 * i);
  for (std::size_t i = 0; i < modes; ++i) spectrum[i] = cd(-0.01 * i, 0.02 * i);

  for (int warmup = 0; warmup < 3; ++warmup) {
    if (plan.type1(coordinates, values, output, Sign::Negative) != Status::Ok) return 2;
    if (plan.type2(coordinates, spectrum, evaluated, Sign::Positive) != Status::Ok) return 3;
    if (type3_plan.type3(coordinates, values, targets, type3_output, Sign::Negative) != Status::Ok)
      return 4;
  }

  g_allocations.store(0, std::memory_order_relaxed);
  for (int repetition = 0; repetition < 20; ++repetition) {
    if (plan.type1(coordinates, values, output, Sign::Negative) != Status::Ok) return 5;
    if (plan.type2(coordinates, spectrum, evaluated, Sign::Positive) != Status::Ok) return 6;
    if (type3_plan.type3(coordinates, values, targets, type3_output, Sign::Negative) != Status::Ok)
      return 7;
  }
  const long long allocations = g_allocations.load(std::memory_order_relaxed);
  std::printf("steady_state_heap_allocations=%lld\n", allocations);
  return allocations == 0 ? 0 : 1;
}
