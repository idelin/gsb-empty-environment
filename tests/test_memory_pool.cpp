#include "test_util.h"

#include "vagg/memory_pool.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

int main() {
  try {
    vagg::MemoryPool pool(1000);
    CHECK(pool.limit() == 1000);
    CHECK(pool.used() == 0);
    CHECK(pool.peak() == 0);
    CHECK(pool.remaining() == 1000);

    void* first = pool.allocate(400);
    CHECK(first != nullptr);
    CHECK(pool.used() == 400);
    CHECK(pool.peak() == 400);

    void* aligned = pool.allocate(100, 64);
    CHECK(aligned != nullptr);
    CHECK(reinterpret_cast<std::uintptr_t>(aligned) % 64U == 0);
    CHECK(pool.used() == 500);
    pool.deallocate(aligned, 100, 64);
    CHECK(pool.used() == 400);

    void* second = pool.allocate(500);
    CHECK(second != nullptr);
    CHECK(pool.used() == 900);
    CHECK(pool.peak() == 900);

    bool threw = false;
    try {
      (void)pool.allocate(101);
    } catch (const vagg::MemoryLimitExceeded& error) {
      threw = true;
      CHECK(error.requested() == 101);
      CHECK(error.limit() == 1000);
      CHECK(error.used() == 900);
    }
    CHECK(threw);
    CHECK(pool.used() == 900);
    CHECK(pool.peak() == 900);
    CHECK(!pool.canAllocate(101));
    CHECK(pool.canAllocate(100));

    pool.deallocate(first, 400);
    CHECK(pool.used() == 500);
    void* third = pool.allocate(100);
    CHECK(third != nullptr);
    CHECK(pool.used() == 600);
    pool.deallocate(third, 100);
    pool.deallocate(second, 500);
    CHECK(pool.used() == 0);
    CHECK(pool.peak() == 900);

    void* residual = pool.allocate(1);
    pool.resetPeak();
    CHECK(pool.peak() == pool.used());

    {
      std::vector<std::uint64_t, vagg::PoolAllocator<std::uint64_t>> values{
          vagg::PoolAllocator<std::uint64_t>(&pool)};
      values.reserve(16);
      for (std::uint64_t index = 0; index < 16; ++index) {
        values.push_back(index);
      }
      CHECK(pool.used() > 1);
    }
    CHECK(pool.used() == 1);

    CHECK(pool.allocate(0) == nullptr);
    pool.deallocate(nullptr, 0);
    CHECK(pool.used() == 1);
    pool.deallocate(residual, 1);
    CHECK(pool.used() == 0);

    std::cout << "test_memory_pool passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_memory_pool failed: " << error.what() << '\n';
    return 1;
  }
}
