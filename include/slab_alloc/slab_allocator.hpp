#ifndef SLAB_ALLOC_SLAB_ALLOCATOR_HPP
#define SLAB_ALLOC_SLAB_ALLOCATOR_HPP

#include <cstddef>
#include <cstdint>

namespace slab_alloc {

// Page size used by the central page pool and slab metadata placement.
inline constexpr std::size_t kPageSize = 4096U;

// Bounds of the size-class spectrum (both inclusive endpoints of the range).
inline constexpr std::size_t kMinClassSize = 16U;
inline constexpr std::size_t kMaxClassSize = 64U * 1024U;

// Default upper bound on concurrently attached threads (thread-local caches).
inline constexpr std::uint32_t kDefaultMaxThreads = 128U;

// Outcome of an allocator validation / free operation.
enum class FreeResult : std::uint8_t {
    kOk = 0,
    kNullPointer,
    kOutOfArena,
    kMisaligned,
    kNotObjectStart,
    kDoubleFree,
    kNoOwningSlab,
};

struct AllocatorConfig {
    // Maximum number of threads that may attach concurrently.
    std::uint32_t max_threads = kDefaultMaxThreads;
    // Enable double-free / corruption detection bookkeeping.
    bool debug_checks = true;
};

struct AllocatorStats {
    std::size_t arena_bytes = 0;        // Total bytes of the supplied arena.
    std::size_t metadata_bytes = 0;     // Bytes consumed by allocator metadata.
    std::size_t data_bytes = 0;         // Bytes managed by the central page pool.
    std::size_t bytes_free = 0;         // Bytes still free in the central pool.
    std::size_t bytes_reserved = 0;     // Pages currently handed out to slabs.
    std::size_t bytes_allocated = 0;    // Cumulative requested payload bytes.
    std::size_t bytes_in_use = 0;       // Class-granulated bytes of live objects.
    std::size_t live_objects = 0;       // Number of currently allocated objects.
    std::size_t live_slabs = 0;         // Slabs currently carved from the pool.
    std::size_t total_allocations = 0;
    std::size_t total_frees = 0;
    std::size_t remote_frees = 0;
    std::size_t remote_drains = 0;
    std::size_t slab_refills = 0;
    std::size_t slab_returns = 0;
    std::size_t buddy_merges = 0;
    std::size_t failed_allocations = 0;
    std::size_t rejected_frees = 0;
    std::size_t double_frees_detected = 0;
};

// A fixed-arena, multi-size-class, thread-safe slab allocator.
//
// The allocator never calls the system allocator: all state lives inside the
// caller-provided contiguous memory region. Small object allocations are
// served from thread-local free chains; frees performed by a non-owning
// thread are pushed onto the owning slab's lock-free MPSC remote-free stack
// and reclaimed in bulk (atomic exchange) by the owner.
class Allocator {
public:
    // Constructs an allocator over [base, base + size).
    // `base` must be aligned to kPageSize and `size` must be a multiple of
    // kPageSize. Throws std::invalid_argument on invalid arguments and
    // std::bad_alloc when the arena cannot fit the required metadata.
    Allocator(void* base, std::size_t size,
              const AllocatorConfig& config = AllocatorConfig{});

    ~Allocator();

    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;
    Allocator(Allocator&&) = delete;
    Allocator& operator=(Allocator&&) = delete;

    // Allocate `bytes` of payload. Returns nullptr on zero size or exhaustion.
    void* Allocate(std::size_t bytes) noexcept;

    // Allocate zero-initialized storage. Returns nullptr on overflow/failure.
    void* Callocate(std::size_t count, std::size_t element_size) noexcept;

    // Release an object previously returned by this allocator.
    // Always safe to call with invalid pointers: the return value reports the
    // reason and no state is corrupted.
    FreeResult Free(void* ptr) noexcept;

    // Force the calling thread to reclaim its remote-free stacks across all
    // size classes (normally performed lazily on allocation).
    void ReclaimRemoteFrees() noexcept;

    // Return every fully-idle slab owned by the calling thread to the central
    // page pool, triggering buddy coalescing. In debug builds idle slabs are
    // otherwise retained for double-free detection.
    void ReleaseIdleSlabs() noexcept;

    // Snapshot of the global accounting counters.
    AllocatorStats GetStats() const noexcept;

    // Number of configured size classes and per-class object size.
    static std::size_t NumSizeClasses() noexcept;
    static std::size_t SizeClassBytes(std::size_t class_index) noexcept;

private:
    struct Impl;
    // Defined in the implementation translation unit; invoked by the
    // thread-local cache destructor when a worker thread exits.
    friend void DetailDetachTls(void* impl_raw, unsigned int owner_id) noexcept;
    Impl* impl_;
};

}  // namespace slab_alloc

#endif  // SLAB_ALLOC_SLAB_ALLOCATOR_HPP
