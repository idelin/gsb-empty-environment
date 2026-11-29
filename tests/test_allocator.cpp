#include "jemalloc/allocator.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

[[noreturn]] void fail(const char* expression, const char* file, int line) {
    std::cerr << file << ':' << line << ": check failed: " << expression
              << '\n';
    std::abort();
}

#define CHECK(expression)                                                   \
    do {                                                                    \
        if (!(expression)) {                                                \
            fail(#expression, __FILE__, __LINE__);                          \
        }                                                                   \
    } while (false)

void fill_bytes(void* pointer, std::size_t size, std::uint8_t seed) {
    auto* bytes = static_cast<std::uint8_t*>(pointer);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::uint8_t>(
            static_cast<std::size_t>(seed) + (i * 131U));
    }
}

bool check_bytes(const void* pointer, std::size_t size, std::uint8_t seed) {
    const auto* bytes = static_cast<const std::uint8_t*>(pointer);
    for (std::size_t i = 0; i < size; ++i) {
        const auto expected = static_cast<std::uint8_t>(
            static_cast<std::size_t>(seed) + (i * 131U));
        if (bytes[i] != expected) {
            return false;
        }
    }
    return true;
}

void test_size_classes() {
    CHECK(jemalloc::size_class_count() == 36U);
    CHECK(jemalloc::size_class_at(0).size == 8U);
    CHECK(jemalloc::size_class_at(jemalloc::size_class_count() - 1U).size ==
          jemalloc::kSmallObjectMax);

    std::size_t previous = 0;
    for (std::size_t i = 0; i < jemalloc::size_class_count(); ++i) {
        const jemalloc::SizeClass size_class = jemalloc::size_class_at(i);
        CHECK(size_class.index == i);
        CHECK(size_class.size > previous);
        CHECK(size_class.size % 8U == 0U);
        CHECK(size_class.alignment == 8U || size_class.alignment == 16U);
        previous = size_class.size;
    }

    CHECK(jemalloc::size_class_for(0).size == 8U);
    CHECK(jemalloc::size_class_for(1).size == 8U);
    CHECK(jemalloc::size_class_for(8).size == 8U);
    CHECK(jemalloc::size_class_for(9).size == 16U);
    CHECK(jemalloc::size_class_for(4096).size == 4096U);
    CHECK(jemalloc::size_class_for(4097).size == 5120U);
    CHECK(jemalloc::size_class_for(jemalloc::kSmallObjectMax).size ==
          jemalloc::kSmallObjectMax);
    CHECK(jemalloc::size_class_for(jemalloc::kSmallObjectMax + 1U).size == 0U);
    CHECK(jemalloc::size_class_index_for(jemalloc::kSmallObjectMax + 1U) ==
          jemalloc::size_class_count());

    for (std::size_t request = 128; request <= jemalloc::kSmallObjectMax;
         request += 17U) {
        CHECK(jemalloc::internal_fragmentation_ratio(request) <= 0.25 + 1e-12);
    }
    CHECK(jemalloc::internal_fragmentation_ratio(
              jemalloc::kSmallObjectMax + 1U) <= 0.25 + 1e-12);
}

void test_basic_round_trip() {
    jemalloc::Config config;
    config.arena_count = 2;
    config.tcache_max = 8;
    config.dirty_decay_ms = 100;
    config.muzzy_decay_ms = 100;
    config.sigmoidal_decay = false;
    config.region_bytes = 1024U * 1024U;
    jemalloc::Allocator allocator(config);
    CHECK(allocator.stats().arenas == 2U);

    struct Allocation {
        void* pointer;
        std::size_t size;
        std::uint8_t seed;
    };
    std::vector<Allocation> allocations;
    std::uint8_t seed = 1;
    for (std::size_t size = 1; size <= 15000; size = size * 2U + 3U) {
        void* pointer = allocator.allocate(size);
        CHECK(pointer != nullptr);
        CHECK(reinterpret_cast<std::uintptr_t>(pointer) % 16U == 0U);
        CHECK(allocator.usable_size(pointer) >= size);
        CHECK(allocator.owns(pointer));
        fill_bytes(pointer, size, seed);
        allocations.push_back(Allocation{pointer, size, seed});
        ++seed;
    }
    void* last = allocator.allocate(20000U);
    CHECK(reinterpret_cast<std::uintptr_t>(last) % jemalloc::kPageSize == 0U);
    fill_bytes(last, 20000U, seed);
    allocations.push_back(Allocation{last, 20000U, seed});

    for (const Allocation& allocation : allocations) {
        CHECK(check_bytes(allocation.pointer, allocation.size,
                          allocation.seed));
    }
    std::size_t requested_total = 0;
    for (const Allocation& allocation : allocations) {
        requested_total += allocation.size;
    }
    CHECK(allocator.stats().allocated == requested_total);
    for (const Allocation& allocation : allocations) {
        CHECK(allocator.deallocate(allocation.pointer));
    }
    allocator.flush_thread_cache();

    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.allocated == 0U);
    CHECK(stats.active == 0U);
    CHECK(stats.dirty > 0U);
    const std::size_t dirty_before = stats.dirty;

    const std::size_t first_decay = allocator.advance_time(50U);
    CHECK(first_decay > 0U);
    stats = allocator.stats();
    CHECK(stats.dirty > 0U);
    CHECK(stats.dirty < dirty_before);
    CHECK(stats.muzzy > 0U);

    allocator.advance_time(50U);
    CHECK(allocator.stats().dirty == 0U);
    allocator.advance_time(100U);
    stats = allocator.stats();
    CHECK(stats.muzzy == 0U);
    CHECK(stats.active == 0U);
    CHECK(stats.retained > 0U);
    CHECK(stats.resident == 0U);
}

void test_calloc_realloc_alignment() {
    jemalloc::Config config;
    config.arena_count = 1;
    config.tcache_max = 4;
    config.dirty_decay_ms = 0;
    config.muzzy_decay_ms = 0;
    config.region_bytes = 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    auto* zeroes = static_cast<std::uint8_t*>(allocator.calloc(257U, 3U));
    CHECK(zeroes != nullptr);
    for (std::size_t i = 0; i < 257U * 3U; ++i) {
        CHECK(zeroes[i] == 0U);
    }

    for (std::size_t alignment : {std::size_t{16}, std::size_t{64},
                                  std::size_t{4096}, std::size_t{65536}}) {
        void* pointer = allocator.allocate(1234U, alignment);
        CHECK(pointer != nullptr);
        CHECK(reinterpret_cast<std::uintptr_t>(pointer) % alignment == 0U);
        fill_bytes(pointer, 1234U, 77U);
        CHECK(check_bytes(pointer, 1234U, 77U));
        CHECK(allocator.usable_size(pointer) >= 1234U);
        CHECK(allocator.deallocate(pointer));
    }

    bool threw = false;
    try {
        static_cast<void>(allocator.allocate(8U, 24U));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    void* original = allocator.allocate(32U);
    fill_bytes(original, 32U, 9U);
    void* grown = allocator.reallocate(original, 5000U);
    CHECK(grown != nullptr);
    CHECK(check_bytes(grown, 32U, 9U));
    fill_bytes(grown, 5000U, 10U);
    CHECK(check_bytes(grown, 5000U, 10U));
    void* shrunk = allocator.reallocate(grown, 7U);
    CHECK(shrunk != nullptr);
    CHECK(check_bytes(shrunk, 7U, 10U));
    CHECK(allocator.deallocate(shrunk));
    CHECK(allocator.deallocate(zeroes));
}

void test_low_address_first_and_detach() {
    jemalloc::Config config;
    config.arena_count = 1;
    config.tcache_max = 1;
    config.dirty_decay_ms = 1000;
    config.muzzy_decay_ms = 1000;
    config.region_bytes = 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    std::vector<void*> objects;
    constexpr std::size_t kSlots = 16;
    for (std::size_t i = 0; i < kSlots; ++i) {
        objects.push_back(allocator.allocate(4096U));
        CHECK(reinterpret_cast<std::uintptr_t>(objects.back()) % 4096U == 0U);
        if (i != 0U) {
            CHECK(reinterpret_cast<std::uintptr_t>(objects[i]) >
                  reinterpret_cast<std::uintptr_t>(objects[i - 1U]));
        }
    }

    const void* lowest = objects.front();
    CHECK(allocator.deallocate(objects.front()));
    allocator.flush_thread_cache();
    void* reused = allocator.allocate(4096U);
    CHECK(reused == lowest);
    objects.front() = reused;
    for (void* object : objects) {
        CHECK(allocator.deallocate(object));
    }
    allocator.flush_thread_cache();

    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.allocated == 0U);
    CHECK(stats.active == 0U);
    CHECK(stats.slab_destructions >= 1U);
    CHECK(stats.dirty >= kSlots * jemalloc::kPageSize);
}

void test_double_free_and_invalid_pointer() {
    jemalloc::Config config;
    config.arena_count = 1;
    config.tcache_max = 8;
    config.region_bytes = 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    void* pointer = allocator.allocate(64U);
    CHECK(allocator.deallocate(pointer));
    CHECK(!allocator.owns(pointer));
    CHECK(allocator.usable_size(pointer) == 0U);
    CHECK(!allocator.deallocate(pointer));
    CHECK(allocator.stats().double_frees == 1U);
    CHECK(allocator.stats().allocated == 0U);
    CHECK(!allocator.deallocate(pointer));
    CHECK(allocator.stats().double_frees == 2U);
    CHECK(allocator.deallocate(nullptr));
    allocator.flush_thread_cache();
    CHECK(!allocator.deallocate(pointer));
    CHECK(allocator.stats().double_frees == 3U);

    int stack_value = 0;
    CHECK(!allocator.deallocate(&stack_value));
    CHECK(allocator.stats().invalid_frees == 1U);

    void* large = allocator.allocate(20000U);
    CHECK(allocator.deallocate(large));
    CHECK(!allocator.owns(large));
    CHECK(!allocator.deallocate(large));
    CHECK(allocator.stats().double_frees == 4U);
}

void test_large_extent_coalescing() {
    jemalloc::Config config;
    config.arena_count = 1;
    config.tcache_max = 8;
    config.dirty_decay_ms = 1000;
    config.muzzy_decay_ms = 1000;
    config.region_bytes = 4U * 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    constexpr std::size_t kExtentBytes = 64U * 1024U;
    std::vector<void*> extents;
    for (std::size_t i = 0; i < 4U; ++i) {
        void* pointer = allocator.allocate(kExtentBytes);
        CHECK(reinterpret_cast<std::uintptr_t>(pointer) % jemalloc::kPageSize ==
              0U);
        fill_bytes(pointer, kExtentBytes, static_cast<std::uint8_t>(i));
        extents.push_back(pointer);
    }
    const auto lowest = reinterpret_cast<std::uintptr_t>(extents.front());
    for (std::size_t i = 0; i < extents.size(); ++i) {
        CHECK(check_bytes(extents[i], kExtentBytes,
                          static_cast<std::uint8_t>(i)));
        CHECK(allocator.deallocate(extents[i]));
    }
    allocator.flush_thread_cache();

    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.active == 0U);
    CHECK(stats.dirty == 4U * kExtentBytes);
    const std::size_t resident_before = stats.resident;

    void* merged = allocator.allocate(4U * kExtentBytes);
    CHECK(reinterpret_cast<std::uintptr_t>(merged) == lowest);
    stats = allocator.stats();
    CHECK(stats.dirty == 0U);
    CHECK(stats.active == 4U * kExtentBytes);
    CHECK(stats.resident == resident_before);

    CHECK(allocator.deallocate(merged));
}

void test_decay_budget() {
    jemalloc::Config config;
    config.arena_count = 1;
    config.tcache_max = 1;
    config.dirty_decay_ms = 0;
    config.muzzy_decay_ms = 0;
    config.decay_batch_pages = 4;
    config.region_bytes = 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    void* pointer = allocator.allocate(4096U);
    CHECK(allocator.deallocate(pointer));
    allocator.flush_thread_cache();
    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.dirty == 16U * jemalloc::kPageSize);

    allocator.decay(1U);
    stats = allocator.stats();
    CHECK(stats.dirty == 15U * jemalloc::kPageSize);
    CHECK(stats.muzzy == jemalloc::kPageSize);

    allocator.decay();
    stats = allocator.stats();
    CHECK(stats.dirty == 11U * jemalloc::kPageSize);
    CHECK(stats.muzzy == 5U * jemalloc::kPageSize);

    allocator.advance_time(0U);
    stats = allocator.stats();
    CHECK(stats.dirty == 0U);
    CHECK(stats.muzzy == 0U);
    CHECK(stats.resident == 0U);
}

void test_cross_thread_and_exit_flush() {
    jemalloc::Config config;
    config.arena_count = 3;
    config.tcache_max = 32;
    config.dirty_decay_ms = 100;
    config.muzzy_decay_ms = 100;
    config.region_bytes = 2U * 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    struct Transfer {
        void* pointer;
        std::size_t size;
        std::uint8_t seed;
    };
    std::vector<Transfer> transfers;
    std::mutex transfers_mutex;

    std::thread producer([&] {
        std::mt19937 generator(123U);
        std::vector<Transfer> local;
        for (std::size_t i = 0; i < 3000U; ++i) {
            const std::size_t size =
                1U + (static_cast<std::size_t>(generator()) % 20000U);
            void* pointer = allocator.allocate(size);
            const auto seed = static_cast<std::uint8_t>(i & 0xffU);
            fill_bytes(pointer, size, seed);
            local.push_back(Transfer{pointer, size, seed});
        }
        std::lock_guard<std::mutex> lock(transfers_mutex);
        transfers = std::move(local);
    });
    producer.join();

    std::atomic<bool> verification_failed{false};
    std::thread consumer([&] {
        for (const Transfer& transfer : transfers) {
            if (!check_bytes(transfer.pointer, transfer.size, transfer.seed)) {
                verification_failed.store(true, std::memory_order_relaxed);
            }
            if (!allocator.deallocate(transfer.pointer)) {
                verification_failed.store(true, std::memory_order_relaxed);
            }
        }
    });
    consumer.join();
    CHECK(!verification_failed.load());
    allocator.flush_thread_cache();

    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.allocated == 0U);
    CHECK(stats.active == 0U);
    CHECK(stats.invalid_frees == 0U);
    CHECK(stats.double_frees == 0U);

    std::thread short_lived([&] {
        std::vector<void*> local;
        for (std::size_t i = 0; i < 2000U; ++i) {
            void* pointer = allocator.allocate(16U + (i % 200U));
            fill_bytes(pointer, 16U + (i % 200U), 42U);
            local.push_back(pointer);
        }
        for (void* pointer : local) {
            CHECK(allocator.deallocate(pointer));
        }
    });
    short_lived.join();
    allocator.flush_thread_cache();
    stats = allocator.stats();
    CHECK(stats.allocated == 0U);
    CHECK(stats.active == 0U);
}

void test_concurrent_cross_thread_stress() {
    jemalloc::Config config;
    config.arena_count = 4;
    config.tcache_max = 64;
    config.dirty_decay_ms = 25;
    config.muzzy_decay_ms = 25;
    config.decay_batch_pages = 64;
    config.region_bytes = 4U * 1024U * 1024U;
    jemalloc::Allocator allocator(config);

    struct Job {
        void* pointer;
        std::size_t size;
        std::uint8_t seed;
    };

    constexpr std::size_t kProducers = 4;
    constexpr std::size_t kConsumers = 4;
    constexpr std::size_t kJobsPerProducer = 2000;
    constexpr std::size_t kTotalJobs = kProducers * kJobsPerProducer;

    std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::deque<Job> queue;
    std::atomic<std::size_t> produced{0};
    std::atomic<std::size_t> consumed{0};
    std::atomic<std::size_t> allocator_errors{0};
    bool producers_done = false;

    std::vector<std::thread> producers;
    producers.reserve(kProducers);
    for (std::size_t producer_index = 0; producer_index < kProducers;
         ++producer_index) {
        producers.emplace_back([&, producer_index] {
            std::mt19937 generator(
                static_cast<std::uint32_t>(producer_index + 17U));
            for (std::size_t i = 0; i < kJobsPerProducer; ++i) {
                std::size_t size =
                    1U + (static_cast<std::size_t>(generator()) % 24000U);
                if ((i % 11U) == 0U) {
                    size += 64U * 1024U;
                }
                void* pointer = allocator.allocate(size);
                const auto seed = static_cast<std::uint8_t>(
                    (producer_index * 37U + i) & 0xffU);
                fill_bytes(pointer, size, seed);
                {
                    std::lock_guard<std::mutex> lock(queue_mutex);
                    queue.push_back(Job{pointer, size, seed});
                }
                produced.fetch_add(1, std::memory_order_relaxed);
                queue_cv.notify_one();
            }
        });
    }

    std::vector<std::thread> consumers;
    consumers.reserve(kConsumers);
    for (std::size_t i = 0; i < kConsumers; ++i) {
        consumers.emplace_back([&] {
            for (;;) {
                Job job{};
                {
                    std::unique_lock<std::mutex> lock(queue_mutex);
                    queue_cv.wait(lock, [&] {
                        return !queue.empty() ||
                               producers_done;
                    });
                    if (queue.empty()) {
                        if (producers_done) {
                            return;
                        }
                        continue;
                    }
                    job = queue.front();
                    queue.pop_front();
                }
                if (!check_bytes(job.pointer, job.size, job.seed)) {
                    allocator_errors.fetch_add(1,
                                               std::memory_order_relaxed);
                }
                if (!allocator.deallocate(job.pointer)) {
                    allocator_errors.fetch_add(1,
                                               std::memory_order_relaxed);
                }
                const std::size_t count =
                    consumed.fetch_add(1, std::memory_order_relaxed) + 1U;
                if (count == kTotalJobs) {
                    std::lock_guard<std::mutex> lock(queue_mutex);
                    producers_done = true;
                    queue_cv.notify_all();
                }
            }
        });
    }

    for (std::thread& producer : producers) {
        producer.join();
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        producers_done = true;
        queue_cv.notify_all();
    }
    for (std::thread& consumer : consumers) {
        consumer.join();
    }

    CHECK(produced.load() == kTotalJobs);
    CHECK(consumed.load() == kTotalJobs);
    CHECK(allocator_errors.load() == 0U);
    allocator.flush_thread_cache();

    jemalloc::Stats stats = allocator.stats();
    CHECK(stats.allocated == 0U);
    CHECK(stats.active == 0U);
    CHECK(stats.invalid_frees == 0U);
    CHECK(stats.double_frees == 0U);

    allocator.advance_time(25U);
    allocator.advance_time(25U);
    allocator.advance_time(25U);
    stats = allocator.stats();
    CHECK(stats.dirty == 0U);
}

}  // namespace

int main() {
    test_size_classes();
    test_basic_round_trip();
    test_calloc_realloc_alignment();
    test_low_address_first_and_detach();
    test_double_free_and_invalid_pointer();
    test_large_extent_coalescing();
    test_decay_budget();
    test_cross_thread_and_exit_flush();
    test_concurrent_cross_thread_stress();
    std::cout << "all allocator tests passed\n";
    return 0;
}
