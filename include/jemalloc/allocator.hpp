#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace jemalloc {

inline constexpr std::size_t kPageSize = 4096;
inline constexpr std::size_t kSmallObjectMax = 14 * 1024;
inline constexpr std::size_t kMaxAlignment = std::size_t{1} << 30;

// A size class describes the usable bytes and the guaranteed alignment of a
// small allocation.  The class sizes below are the familiar jemalloc
// exponential/linear sequence.  The 16-byte quantum keeps ordinary C and C++
// allocations naturally aligned while keeping internal fragmentation bounded
// for all but the smallest classes.
struct SizeClass {
    std::size_t index{0};
    std::size_t size{0};
    std::size_t alignment{0};
};

std::size_t size_class_count() noexcept;
SizeClass size_class_at(std::size_t index);

// Returns a class with index == size_class_count() and size == 0 when the
// request is a large-object request.  Requests larger than kSmallObjectMax are
// served by page-aligned extents.
SizeClass size_class_for(std::size_t request) noexcept;

std::size_t size_class_index_for(std::size_t request) noexcept;
std::size_t size_class_size_for(std::size_t request) noexcept;
std::size_t natural_alignment_for(std::size_t request) noexcept;
double internal_fragmentation_ratio(std::size_t request) noexcept;

struct Config {
    // Arena bins have a lock per size class.  Threads are assigned to arenas in
    // round-robin order and keep that assignment for the life of their tcache.
    std::size_t arena_count{4};

    // Maximum number of objects cached for each size class in one thread.
    // Refills and flushes move objects in batches.
    std::size_t tcache_max{64};

    // Maximum number of pages moved through one decay state transition.  A
    // value of zero means "no artificial limit".
    std::size_t decay_batch_pages{256};

    // Virtual-clock decay delays.
    std::uint64_t dirty_decay_ms{1000};
    std::uint64_t muzzy_decay_ms{1000};

    // Sigmoidal pacing spends less of its time budget near the beginning and
    // end of a decay interval.  Linear pacing is available for deterministic
    // workloads and tests.
    bool sigmoidal_decay{true};

    // Address space is reserved lazily.  Regions are never committed in full;
    // pages become resident as extents are handed to arenas.
    std::size_t region_bytes{64U * 1024U * 1024U};
};

struct Stats {
    std::uint64_t now_ms{0};

    // Logical bytes requested by live user allocations.  Cached free objects do
    // not contribute to allocated bytes.
    std::size_t allocated{0};

    // Bytes in extents currently owned by slabs or large allocations.
    std::size_t active{0};

    // Active + dirty + muzzy bytes.  Retained pages have been purged and are
    // not counted as resident.
    std::size_t resident{0};
    std::size_t dirty{0};
    std::size_t muzzy{0};
    std::size_t retained{0};
    std::size_t mapped{0};

    std::size_t dirty_pages{0};
    std::size_t muzzy_pages{0};
    std::size_t retained_pages{0};
    std::size_t active_pages{0};

    std::uint64_t allocations{0};
    std::uint64_t frees{0};
    std::uint64_t reallocations{0};
    std::uint64_t tcache_fills{0};
    std::uint64_t tcache_flushes{0};
    std::uint64_t slab_creations{0};
    std::uint64_t slab_destructions{0};
    std::uint64_t large_allocations{0};
    std::uint64_t double_frees{0};
    std::uint64_t invalid_frees{0};
    std::uint64_t decay_transitions{0};
    std::size_t arenas{0};
};

struct ArenaStats {
    std::size_t index{0};
    std::size_t active_pages{0};
    std::size_t dirty_pages{0};
    std::size_t muzzy_pages{0};
    std::size_t retained_pages{0};
    std::size_t mapped_bytes{0};
    std::size_t slab_count{0};
};

// A compact, embeddable jemalloc-style allocator.
//
// Allocator objects are thread-safe.  Different threads may allocate and free
// each other's pointers.  Thread-local caches are flushed automatically when a
// thread exits and can also be flushed explicitly.  Destructing an Allocator
// while other threads still use it is not supported.
class Allocator {
public:
    explicit Allocator(Config config = {});
    ~Allocator();

    Allocator(Allocator&& other) noexcept;
    Allocator& operator=(Allocator&& other) noexcept;

    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;

    // Throws std::bad_alloc on failure or std::invalid_argument for a bad
    // alignment.  All returned pointers are valid for at least 16-byte
    // alignment unless a stronger alignment is requested.
    void* allocate(std::size_t bytes);
    void* allocate(std::size_t bytes, std::size_t alignment);
    void* try_allocate(std::size_t bytes) noexcept;
    void* try_allocate(std::size_t bytes, std::size_t alignment) noexcept;

    void* calloc(std::size_t count, std::size_t bytes);
    void* reallocate(void* pointer, std::size_t bytes);

    // Returns false without touching the allocation when pointer is invalid or
    // was already released.  This makes double-free detection observable to
    // callers and safe for runtime shims.
    bool deallocate(void* pointer) noexcept;
    bool release(void* pointer) noexcept { return deallocate(pointer); }
    bool dealloc(void* pointer) noexcept { return deallocate(pointer); }
    void free(void* pointer) noexcept { static_cast<void>(deallocate(pointer)); }

    void* malloc(std::size_t bytes) { return allocate(bytes); }
    void* alloc(std::size_t bytes) { return allocate(bytes); }
    void* alloc(std::size_t bytes, std::size_t alignment) {
        return allocate(bytes, alignment);
    }
    void* aligned_alloc(std::size_t alignment, std::size_t bytes) {
        return allocate(bytes, alignment);
    }

    std::size_t usable_size(const void* pointer) const noexcept;
    std::size_t malloc_usable_size(const void* pointer) const noexcept {
        return usable_size(pointer);
    }
    bool owns(const void* pointer) const noexcept;

    // Flushes this thread's cache for this allocator.  Empty slabs are removed
    // from their bins and returned as dirty extents immediately.
    void flush_thread_cache();
    void flush_tcache() { flush_thread_cache(); }

    // Advances the virtual decay clock and runs all currently due decay work.
    // The returned value is the number of pages that changed state.
    std::size_t advance_time(std::uint64_t milliseconds);

    // Runs due decay work without advancing the clock.  A non-zero page_limit
    // caps the number of pages moved.  Zero uses Config::decay_batch_pages;
    // set that field to zero for an unbounded sweep.
    std::size_t decay(std::size_t page_limit = 0);

    Stats stats() const noexcept;
    std::vector<ArenaStats> arena_stats() const;
    const Config& config() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace jemalloc
