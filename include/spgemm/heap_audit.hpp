#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>

namespace spgemm {

// Process-wide (or rather thread-shared) heap accounting used by the benchmark
// and the resource audit tests. The SpGEMM engine itself never depends on this
// facility; it is only plugged in through the allocator template parameter.
struct HeapCounters {
    std::atomic<uint64_t> allocate_calls{0};
    std::atomic<uint64_t> deallocate_calls{0};
    std::atomic<uint64_t> live_bytes{0};
    std::atomic<uint64_t> peak_live_bytes{0};
    std::atomic<uint64_t> cumulative_bytes{0};

    void reset() noexcept {
        allocate_calls.store(0, std::memory_order_relaxed);
        deallocate_calls.store(0, std::memory_order_relaxed);
        live_bytes.store(0, std::memory_order_relaxed);
        peak_live_bytes.store(0, std::memory_order_relaxed);
        cumulative_bytes.store(0, std::memory_order_relaxed);
    }

    struct Snapshot {
        uint64_t allocate_calls = 0;
        uint64_t deallocate_calls = 0;
        uint64_t live_bytes = 0;
        uint64_t peak_live_bytes = 0;
        uint64_t cumulative_bytes = 0;
    };

    Snapshot snapshot() const noexcept {
        return Snapshot{allocate_calls.load(std::memory_order_relaxed),
                        deallocate_calls.load(std::memory_order_relaxed),
                        live_bytes.load(std::memory_order_relaxed),
                        peak_live_bytes.load(std::memory_order_relaxed),
                        cumulative_bytes.load(std::memory_order_relaxed)};
    }

    void on_allocate(uint64_t bytes) noexcept {
        allocate_calls.fetch_add(1, std::memory_order_relaxed);
        cumulative_bytes.fetch_add(bytes, std::memory_order_relaxed);
        const uint64_t live =
            live_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
        uint64_t peak = peak_live_bytes.load(std::memory_order_relaxed);
        while (live > peak &&
               !peak_live_bytes.compare_exchange_weak(
                   peak, live, std::memory_order_relaxed,
                   std::memory_order_relaxed)) {
            // peak is refreshed by compare_exchange_weak on failure.
        }
    }

    void on_deallocate(uint64_t bytes) noexcept {
        deallocate_calls.fetch_add(1, std::memory_order_relaxed);
        live_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    }
};

inline HeapCounters& heap_counters() {
    static HeapCounters counters;
    return counters;
}

// Stateless allocator that routes every allocation through HeapCounters.
// All instances compare equal, so containers using it behave like ordinary
// standard containers and all instances share the same accounting.
template <class T>
class CountingAllocator {
public:
    using value_type = T;

    CountingAllocator() noexcept = default;

    template <class U>
    CountingAllocator(const CountingAllocator<U>&) noexcept {}

    template <class U>
    struct rebind {
        using other = CountingAllocator<U>;
    };

    T* allocate(std::size_t count) {
        if (count == 0) {
            return nullptr;
        }
        void* memory = ::operator new(count * sizeof(T));
        heap_counters().on_allocate(static_cast<uint64_t>(count) * sizeof(T));
        return static_cast<T*>(memory);
    }

    void deallocate(T* pointer, std::size_t count) noexcept {
        if (pointer == nullptr) {
            return;
        }
        heap_counters().on_deallocate(static_cast<uint64_t>(count) * sizeof(T));
        ::operator delete(pointer);
    }

    bool operator==(const CountingAllocator&) const noexcept { return true; }
    bool operator!=(const CountingAllocator&) const noexcept { return false; }
};

}  // namespace spgemm
