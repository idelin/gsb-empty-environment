#include "slab_alloc/slab_allocator.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using slab_alloc::Allocator;
using slab_alloc::AllocatorConfig;
using slab_alloc::AllocatorStats;
using slab_alloc::FreeResult;
using slab_alloc::kPageSize;

std::atomic<int> g_failures{0};
std::atomic<int> g_checks{0};

void Record(bool ok, const char* expression, const char* file, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!ok) {
        g_failures.fetch_add(1, std::memory_order_relaxed);
        static std::mutex report_lock;
        std::lock_guard<std::mutex> guard(report_lock);
        std::cerr << "FAIL: " << expression << " (" << file << ':' << line
                  << ")\n";
    }
}

#define CHECK(cond) Record((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) Record((a) == (b), #a " == " #b, __FILE__, __LINE__)

struct Arena {
    void* base = nullptr;
    std::size_t size = 0U;

    explicit Arena(std::size_t bytes) {
        size = (bytes + kPageSize - 1U) & ~(kPageSize - 1U);
        base = std::aligned_alloc(kPageSize, size);
        if (base == nullptr) {
            throw std::bad_alloc();
        }
        std::memset(base, 0, size);
    }

    ~Arena() { std::free(base); }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
};

void TestSizeClassTable() {
    CHECK_EQ(Allocator::NumSizeClasses(), 25U);
    CHECK_EQ(Allocator::SizeClassBytes(0U), 16U);
    CHECK_EQ(Allocator::SizeClassBytes(Allocator::NumSizeClasses() - 1U),
             64U * 1024U);
    for (std::size_t i = 1U; i < Allocator::NumSizeClasses(); ++i) {
        CHECK(Allocator::SizeClassBytes(i) >
              Allocator::SizeClassBytes(i - 1U));
    }
}

void TestBasicAllocFree() {
    Arena arena(8U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    void* const first = allocator.Allocate(16U);
    CHECK(first != nullptr);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(first) % 16U, 0U);

    std::memset(first, 0xAB, 16U);
    CHECK_EQ(allocator.Free(first), FreeResult::kOk);

    void* const again = allocator.Allocate(16U);
    CHECK_EQ(again, first);  // Reused through the thread-local free chain.
    CHECK_EQ(allocator.Free(again), FreeResult::kOk);

    const AllocatorStats stats = allocator.GetStats();
    CHECK_EQ(stats.live_objects, 0U);
    CHECK_EQ(stats.bytes_in_use, 0U);
    CHECK_EQ(stats.total_allocations, 2U);
    CHECK_EQ(stats.total_frees, 2U);
}

void TestAllSizeClasses() {
    Arena arena(64U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);
    std::vector<void*> pointers;

    for (std::size_t cls = 0U; cls < Allocator::NumSizeClasses(); ++cls) {
        const std::size_t object_size = Allocator::SizeClassBytes(cls);
        for (int sample = 0; sample < 32; ++sample) {
            void* const ptr = allocator.Allocate(object_size);
            CHECK(ptr != nullptr);
            CHECK_EQ(reinterpret_cast<std::uintptr_t>(ptr) % 16U, 0U);
            std::memset(ptr, static_cast<int>(cls + 1U), object_size);
            pointers.push_back(ptr);
        }
    }

    const AllocatorStats before = allocator.GetStats();
    CHECK_EQ(before.live_objects, pointers.size());
    CHECK(before.live_slabs >= Allocator::NumSizeClasses());

    for (void* ptr : pointers) {
        CHECK_EQ(allocator.Free(ptr), FreeResult::kOk);
    }
    allocator.ReleaseIdleSlabs();

    const AllocatorStats after = allocator.GetStats();
    CHECK_EQ(after.live_objects, 0U);
    CHECK_EQ(after.bytes_in_use, 0U);
    CHECK_EQ(after.live_slabs, 0U);
    CHECK(after.slab_returns >= Allocator::NumSizeClasses());
    CHECK(after.buddy_merges > 0U);
}

void TestCallocate() {
    Arena arena(4U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);
    constexpr std::size_t kCount = 64U;
    unsigned char* const memory =
        static_cast<unsigned char*>(allocator.Callocate(kCount, 1U));
    CHECK(memory != nullptr);
    bool all_zero = true;
    for (std::size_t i = 0U; i < kCount; ++i) {
        all_zero = all_zero && memory[i] == 0U;
    }
    CHECK(all_zero);
    CHECK_EQ(allocator.Free(memory), FreeResult::kOk);
    CHECK(allocator.Callocate(static_cast<std::size_t>(-1), 2U) == nullptr);
}

void TestExhaustionAndReuse() {
    Arena arena(2U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);
    std::vector<void*> blocks;

    while (true) {
        void* const ptr = allocator.Allocate(64U);
        if (ptr == nullptr) {
            break;
        }
        blocks.push_back(ptr);
    }
    CHECK(!blocks.empty());
    CHECK(allocator.GetStats().failed_allocations > 0U);

    for (void* ptr : blocks) {
        CHECK_EQ(allocator.Free(ptr), FreeResult::kOk);
    }

    void* const reused = allocator.Allocate(64U);
    CHECK(reused != nullptr);
    CHECK_EQ(allocator.Free(reused), FreeResult::kOk);
    allocator.ReleaseIdleSlabs();
    CHECK_EQ(allocator.GetStats().live_objects, 0U);
    CHECK_EQ(allocator.GetStats().live_slabs, 0U);
}

void TestInvalidPointers() {
    Arena arena(4U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    void* const object = allocator.Allocate(128U);
    CHECK(object != nullptr);

    CHECK_EQ(allocator.Free(nullptr), FreeResult::kNullPointer);

    int stack_integer = 0;
    CHECK_EQ(allocator.Free(&stack_integer), FreeResult::kOutOfArena);

    auto* byte_object = static_cast<unsigned char*>(object);
    CHECK_EQ(allocator.Free(byte_object + 1U), FreeResult::kMisaligned);

    // Interior address: aligned, but not at an object slot boundary.
    CHECK_EQ(allocator.Free(byte_object + 16U), FreeResult::kNotObjectStart);

    // An address inside the metadata region lies outside the data region.
    CHECK_EQ(allocator.Free(arena.base), FreeResult::kOutOfArena);

    CHECK_EQ(allocator.Free(object), FreeResult::kOk);
    CHECK_EQ(allocator.Free(object), FreeResult::kDoubleFree);

    const AllocatorStats stats = allocator.GetStats();
    CHECK(stats.double_frees_detected >= 1U);
    CHECK(stats.rejected_frees >= 4U);
    CHECK_EQ(stats.live_objects, 0U);
}

void TestLargeClass() {
    Arena arena(16U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    void* const large = allocator.Allocate(64U * 1024U);
    CHECK(large != nullptr);
    std::memset(large, 0x5A, 64U * 1024U);
    CHECK_EQ(allocator.Free(large), FreeResult::kOk);

    void* const oversized = allocator.Allocate(64U * 1024U + 1U);
    CHECK(oversized == nullptr);
    CHECK(allocator.Allocate(0U) == nullptr);

    allocator.ReleaseIdleSlabs();
    const AllocatorStats stats = allocator.GetStats();
    CHECK_EQ(stats.live_objects, 0U);
    CHECK_EQ(stats.live_slabs, 0U);
}

void TestRemoteFreePair() {
    Arena arena(8U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    void* object = nullptr;
    std::thread owner([&] {
        object = allocator.Allocate(128U);
        CHECK(object != nullptr);
    });
    owner.join();

    std::thread remoter([&] {
        CHECK_EQ(allocator.Free(object), FreeResult::kOk);
    });
    remoter.join();

    const AllocatorStats before = allocator.GetStats();
    CHECK_EQ(before.remote_frees, 1U);
    CHECK_EQ(before.remote_drains, 0U);

    // Next owner-thread allocation bulk-drains the MPSC remote stack.
    void* const replacement = allocator.Allocate(128U);
    CHECK_EQ(replacement, object);
    const AllocatorStats after = allocator.GetStats();
    CHECK(after.remote_drains >= 1U);
    CHECK_EQ(allocator.Free(replacement), FreeResult::kOk);
}

void TestConcurrentProducerConsumer() {
    Arena arena(64U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    constexpr int kProducers = 8;
    constexpr int kConsumers = 8;
    constexpr int kIterations = 20000;

    struct Packet {
        void* payload;
        std::uint32_t magic;
    };

    std::vector<std::vector<Packet>> queues(
        static_cast<std::size_t>(kConsumers));
    std::vector<std::mutex> locks(static_cast<std::size_t>(kConsumers));
    std::atomic<int> produced{0};
    std::atomic<int> consumed{0};

    auto producer = [&](int producer_id) {
        for (int iteration = 0; iteration < kIterations; ++iteration) {
            const std::size_t request =
                16U + static_cast<std::size_t>((iteration + producer_id) % 200);
            void* const payload = allocator.Allocate(request);
            CHECK(payload != nullptr);
            std::memset(payload, 0x41, request);
            const int target = (producer_id + iteration) % kConsumers;
            Packet packet{
                payload,
                0x51AB0000U + static_cast<std::uint32_t>(iteration)};
            {
                std::lock_guard<std::mutex> guard(
                    locks[static_cast<std::size_t>(target)]);
                queues[static_cast<std::size_t>(target)].push_back(packet);
            }
            produced.fetch_add(1, std::memory_order_relaxed);
        }
    };

    auto consumer = [&](int consumer_id) {
        int seen = 0;
        const int goal = (kProducers * kIterations) / kConsumers;
        while (seen < goal) {
            Packet packet{nullptr, 0U};
            {
                std::lock_guard<std::mutex> guard(
                    locks[static_cast<std::size_t>(consumer_id)]);
                auto& queue = queues[static_cast<std::size_t>(consumer_id)];
                if (!queue.empty()) {
                    packet = queue.back();
                    queue.pop_back();
                }
            }
            if (packet.payload == nullptr) {
#if defined(__i386__) || defined(__x86_64__)
                __builtin_ia32_pause();
#endif
                continue;
            }
            CHECK((packet.magic & 0xFFFF0000U) == 0x51AB0000U);
            CHECK_EQ(allocator.Free(packet.payload), FreeResult::kOk);
            ++seen;
            consumed.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> threads;
    for (int i = 0; i < kProducers; ++i) {
        threads.emplace_back(producer, i);
    }
    for (int i = 0; i < kConsumers; ++i) {
        threads.emplace_back(consumer, i);
    }
    for (auto& thread : threads) {
        thread.join();
    }

    CHECK_EQ(produced.load(), kProducers * kIterations);
    CHECK_EQ(consumed.load(), kProducers * kIterations);

    const AllocatorStats stats = allocator.GetStats();
    CHECK_EQ(stats.live_objects, 0U);
    CHECK_EQ(stats.bytes_in_use, 0U);
    CHECK_EQ(stats.total_allocations,
             static_cast<std::size_t>(kProducers * kIterations));
    CHECK_EQ(stats.total_frees,
             static_cast<std::size_t>(kProducers * kIterations));
    CHECK(stats.remote_frees > 0U);
    CHECK(stats.remote_drains > 0U);
    CHECK(stats.double_frees_detected == 0U);
    CHECK(stats.rejected_frees == 0U);
}

void TestStressNoDoubleAllocation() {
    Arena arena(32U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    constexpr int kThreads = 16;
    constexpr int kRounds = 50;
    constexpr int kLivePerThread = 200;
    std::atomic<std::uint64_t> corruption{0};

    auto worker = [&](int worker_id) {
        std::vector<void*> live;
        live.reserve(kLivePerThread);
        for (int round = 0; round < kRounds; ++round) {
            for (int slot = 0; slot < kLivePerThread; ++slot) {
                const std::size_t request =
                    16U + static_cast<std::size_t>(
                              (worker_id + slot + round) % 500) *
                              8U;
                void* const ptr = allocator.Allocate(request);
                CHECK(ptr != nullptr);
                auto* marker = static_cast<std::uint64_t*>(ptr);
                *marker = static_cast<std::uint64_t>(worker_id) * 1000000U +
                          static_cast<std::uint64_t>(round) * 1000U +
                          static_cast<std::uint64_t>(slot);
                live.push_back(ptr);
            }
            // Free roughly half, including frees from foreign threads by
            // handing alternating blocks to a helper thread.
            std::vector<void*> foreign;
            for (std::size_t i = 0U; i < live.size(); ++i) {
                auto* marker = static_cast<std::uint64_t*>(live[i]);
                const std::uint64_t expected =
                    static_cast<std::uint64_t>(worker_id) * 1000000U +
                    static_cast<std::uint64_t>(round) * 1000U +
                    static_cast<std::uint64_t>(i);
                if (*marker != expected) {
                    corruption.fetch_add(1U, std::memory_order_relaxed);
                }
                if ((i % 2U) == 0U) {
                    foreign.push_back(live[i]);
                } else {
                    CHECK_EQ(allocator.Free(live[i]), FreeResult::kOk);
                }
            }
            std::thread helper([&] {
                for (void* ptr : foreign) {
                    CHECK_EQ(allocator.Free(ptr), FreeResult::kOk);
                }
            });
            helper.join();
            live.clear();
        }
    };

    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back(worker, i);
    }
    for (auto& thread : threads) {
        thread.join();
    }

    CHECK_EQ(corruption.load(), 0U);
    allocator.ReleaseIdleSlabs();
    const AllocatorStats stats = allocator.GetStats();
    CHECK_EQ(stats.live_objects, 0U);
    CHECK_EQ(stats.bytes_in_use, 0U);
    CHECK_EQ(stats.live_slabs, 0U);
    CHECK(stats.remote_frees > 0U);
    CHECK(stats.double_frees_detected == 0U);
    CHECK(stats.rejected_frees == 0U);
}

void TestByteAccountingConservation() {
    Arena arena(16U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    const AllocatorStats initial = allocator.GetStats();
    CHECK_EQ(initial.metadata_bytes + initial.data_bytes, initial.arena_bytes);

    std::vector<void*> blocks;
    const std::size_t requests[] = {16U,  17U,  32U,  100U, 256U,
                                    900U, 4096U, 9000U, 32768U};
    for (std::size_t request : requests) {
        for (int repeat = 0; repeat < 40; ++repeat) {
            void* const ptr = allocator.Allocate(request);
            CHECK(ptr != nullptr);
            blocks.push_back(ptr);
        }
    }

    AllocatorStats mid = allocator.GetStats();
    CHECK_EQ(mid.live_objects, blocks.size());
    CHECK_EQ(mid.bytes_reserved + mid.bytes_free, mid.data_bytes);
    CHECK_EQ(mid.metadata_bytes + mid.data_bytes, mid.arena_bytes);

    for (std::size_t i = 0U; i < blocks.size(); i += 2U) {
        CHECK_EQ(allocator.Free(blocks[i]), FreeResult::kOk);
    }
    allocator.ReclaimRemoteFrees();

    std::size_t remaining_objects = 0U;
    for (std::size_t i = 1U; i < blocks.size(); i += 2U) {
        remaining_objects += 1U;
    }

    for (std::size_t i = 1U; i < blocks.size(); i += 2U) {
        CHECK_EQ(allocator.Free(blocks[i]), FreeResult::kOk);
    }
    allocator.ReleaseIdleSlabs();

    const AllocatorStats final_stats = allocator.GetStats();
    CHECK_EQ(final_stats.live_objects, 0U);
    CHECK_EQ(final_stats.bytes_in_use, 0U);
    CHECK_EQ(final_stats.live_slabs, 0U);
    CHECK_EQ(final_stats.bytes_reserved, 0U);
    CHECK_EQ(final_stats.total_allocations, final_stats.total_frees);
    CHECK_EQ(final_stats.bytes_reserved + final_stats.bytes_free,
             final_stats.data_bytes);
    CHECK_EQ(final_stats.bytes_free, final_stats.data_bytes);
    CHECK_EQ(remaining_objects, blocks.size() / 2U);
}

void TestReclaimAndReuse() {
    Arena arena(8U * 1024U * 1024U);
    Allocator allocator(arena.base, arena.size);

    std::vector<void*> blocks;
    for (int i = 0; i < 500; ++i) {
        blocks.push_back(allocator.Allocate(64U));
    }
    std::thread foreign([&] {
        for (void* ptr : blocks) {
            CHECK_EQ(allocator.Free(ptr), FreeResult::kOk);
        }
    });
    foreign.join();

    allocator.ReclaimRemoteFrees();
    CHECK(allocator.GetStats().remote_drains > 0U);

    std::vector<void*> reused;
    for (int i = 0; i < 500; ++i) {
        void* const ptr = allocator.Allocate(64U);
        CHECK(ptr != nullptr);
        reused.push_back(ptr);
    }
    for (void* ptr : reused) {
        CHECK_EQ(allocator.Free(ptr), FreeResult::kOk);
    }
    CHECK_EQ(allocator.GetStats().live_objects, 0U);
}

void TestInvalidArenaArguments() {
    Arena arena(4U * 1024U * 1024U);
    bool threw = false;
    try {
        Allocator bad(nullptr, arena.size);
        (void)bad;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        Allocator bad(arena.base, 100U);
        (void)bad;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

}  // namespace

int main() {
    using TestCase = void (*)();
    const TestCase tests[] = {
        TestSizeClassTable,
        TestBasicAllocFree,
        TestAllSizeClasses,
        TestCallocate,
        TestExhaustionAndReuse,
        TestInvalidPointers,
        TestLargeClass,
        TestRemoteFreePair,
        TestConcurrentProducerConsumer,
        TestStressNoDoubleAllocation,
        TestByteAccountingConservation,
        TestReclaimAndReuse,
        TestInvalidArenaArguments,
    };

    for (TestCase test : tests) {
        test();
    }

    const int failures = g_failures.load();
    std::cout << "checks=" << g_checks.load() << " failures=" << failures
              << '\n';
    if (failures != 0) {
        return 1;
    }
    std::cout << "all slab allocator tests passed\n";
    return 0;
}
