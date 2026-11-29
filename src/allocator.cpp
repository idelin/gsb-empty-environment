#include "jemalloc/allocator.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <shared_mutex>
#include <thread>
#include <utility>

#include <sys/mman.h>
#include <unistd.h>

namespace jemalloc {
namespace {

constexpr std::array<std::size_t, 36> kClassSizes = {
    8,    16,   32,   48,   64,   80,   96,   112,  128,  160,  192,  224,
    256,  320,  384,  448,  512,  640,  768,  896,  1024, 1280, 1536, 1792,
    2048, 2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192, 10240, 12288,
    14336,
};

constexpr std::array<SizeClass, kClassSizes.size()> make_size_classes() {
    std::array<SizeClass, kClassSizes.size()> classes{};
    for (std::size_t i = 0; i < kClassSizes.size(); ++i) {
        classes[i] = SizeClass{
            i,
            kClassSizes[i],
            kClassSizes[i] <= 8 ? std::size_t{8} : std::size_t{16},
        };
    }
    return classes;
}

constexpr auto kSizeClasses = make_size_classes();

constexpr std::size_t kMinRegionBytes = 1024U * 1024U;

std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

std::uintptr_t align_up_address(std::uintptr_t value,
                                std::size_t alignment) noexcept {
    const auto mask = static_cast<std::uintptr_t>(alignment - 1U);
    return (value + mask) & ~mask;
}

bool is_power_of_two(std::size_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

std::size_t slab_page_count(std::size_t class_size,
                            std::size_t page_size) noexcept {
    const std::size_t stride = std::max<std::size_t>(class_size, 16U);
    const std::size_t bytes_per_page =
        stride > page_size ? stride : page_size;
    std::size_t pages = (bytes_per_page + page_size - 1U) / page_size;
    const std::size_t target_slots = 32U;
    if (stride <= std::numeric_limits<std::size_t>::max() / target_slots) {
        const std::size_t target = stride * target_slots;
        pages = std::max(pages, (target + page_size - 1U) / page_size);
    }
    return std::min<std::size_t>(std::max<std::size_t>(pages, 1U), 16U);
}

enum class SlotState : std::uint8_t {
    Free = 0,
    Allocated = 1,
    Cached = 2,
};

enum class DecayState : std::uint8_t {
    Dirty = 0,
    Muzzy = 1,
    Retained = 2,
};

// Two bits per slot: free, allocated, cached.  Packing 32 slots per
// atomic 64-bit word gives the slab a real bitmap while retaining lock-free
// compare-and-swap transitions on the cache fast path.
class SlotBitmap {
public:
    explicit SlotBitmap(std::size_t slots)
        : words_((slots + 31U) / 32U),
          bits_(new std::atomic<std::uint64_t>[words_]) {
        for (std::size_t i = 0; i < words_; ++i) {
            bits_[i].store(0U, std::memory_order_relaxed);
        }
    }

    std::uint8_t get(std::size_t index) const noexcept {
        const std::size_t word = index / 32U;
        const auto shift = static_cast<unsigned>((index % 32U) * 2U);
        const std::uint64_t value =
            bits_[word].load(std::memory_order_acquire);
        return static_cast<std::uint8_t>((value >> shift) & 0x3U);
    }

    bool transition(std::size_t index, std::uint8_t expected,
                    std::uint8_t desired) noexcept {
        const std::size_t word = index / 32U;
        const auto shift = static_cast<unsigned>((index % 32U) * 2U);
        const std::uint64_t mask = std::uint64_t{0x3U} << shift;
        std::uint64_t value = bits_[word].load(std::memory_order_acquire);
        for (;;) {
            if (((value >> shift) & 0x3U) != expected) {
                return false;
            }
            const std::uint64_t replacement =
                (value & ~mask) | (static_cast<std::uint64_t>(desired) << shift);
            if (bits_[word].compare_exchange_weak(
                    value, replacement, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return true;
            }
        }
    }

private:
    std::size_t words_;
    std::unique_ptr<std::atomic<std::uint64_t>[]> bits_;
};

struct Region {
    std::uintptr_t base{0};
    std::size_t bytes{0};
};

struct FreeRun {
    std::uintptr_t base{0};
    std::size_t pages{0};
    DecayState state{DecayState::Retained};
    std::uint64_t since_ms{0};
};

struct Slab;
struct Arena;

struct ActiveExtent {
    std::uintptr_t base{0};
    std::size_t pages{0};
    Arena* arena{nullptr};
    std::size_t class_index{0};
    std::shared_ptr<Slab> slab;
    void* user_pointer{nullptr};
    std::size_t requested_size{0};
    std::size_t usable_size{0};
    std::atomic<bool> live{true};
};

class PageMap {
public:
    void add(const std::shared_ptr<ActiveExtent>& extent) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        extents_.emplace(extent->base, extent);
    }

    std::shared_ptr<ActiveExtent> find(std::uintptr_t address) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto it = extents_.upper_bound(address);
        if (it == extents_.begin()) {
            return {};
        }
        --it;
        const auto& extent = it->second;
        const std::size_t bytes = extent->pages * kPageSize;
        if (address < extent->base ||
            address - extent->base >= bytes) {
            return {};
        }
        return extent;
    }

    void remove(std::uintptr_t base) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        extents_.erase(base);
    }

    std::size_t size() const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        return extents_.size();
    }

private:
    mutable std::shared_mutex mutex_;
    std::map<std::uintptr_t, std::shared_ptr<ActiveExtent>> extents_;
};

class ExtentManager {
public:
    ExtentManager(std::size_t page_size, std::size_t region_bytes)
        : page_size_(page_size),
          region_bytes_(std::max(region_bytes, kMinRegionBytes)) {}

    ~ExtentManager() {
        for (const Region& region : regions_) {
            static_cast<void>(::munmap(reinterpret_cast<void*>(region.base),
                                       region.bytes));
        }
    }

    ExtentManager(const ExtentManager&) = delete;
    ExtentManager& operator=(const ExtentManager&) = delete;

    struct Allocation {
        std::uintptr_t base{0};
        std::size_t pages{0};
    };

    Allocation allocate(std::size_t pages) {
        if (pages == 0U ||
            pages > std::numeric_limits<std::size_t>::max() / page_size_) {
            throw std::bad_alloc();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (;;) {
            Allocation allocation = allocate_from_free_runs(pages);
            if (allocation.base != 0) {
                return allocation;
            }

            const std::size_t bytes =
                std::max<std::size_t>(region_bytes_, pages * page_size_);
            if (!add_region(bytes)) {
                throw std::bad_alloc();
            }
        }
    }

    void release(std::uintptr_t base, std::size_t pages,
                 std::uint64_t now_ms) {
        if (pages == 0U) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        active_pages_.fetch_sub(pages, std::memory_order_relaxed);
        add_free_run_locked(base, pages, DecayState::Dirty, now_ms);
    }

    std::size_t decay(std::uint64_t now_ms, std::uint64_t dirty_decay,
                      std::uint64_t muzzy_decay, std::size_t page_limit,
                      bool sigmoidal) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::size_t unlimited = std::numeric_limits<std::size_t>::max();
        const std::size_t limit = page_limit == 0U ? unlimited : page_limit;
        std::size_t moved = 0;

        std::vector<std::pair<std::uint64_t, std::uintptr_t>> dirty_snapshot(
            dirty_ages_.begin(), dirty_ages_.end());
        std::vector<std::pair<std::uint64_t, std::uintptr_t>> muzzy_snapshot(
            muzzy_ages_.begin(), muzzy_ages_.end());

        for (const auto& aged : dirty_snapshot) {
            if (moved >= limit) {
                break;
            }
            const std::uint64_t since = aged.first;
            const std::uintptr_t base = aged.second;
            auto it = free_runs_.find(base);
            if (it == free_runs_.end() ||
                it->second.state != DecayState::Dirty ||
                it->second.since_ms != since) {
                continue;
            }
            FreeRun& run = it->second;
            const std::uint64_t age = now_ms >= since ? now_ms - since : 0U;
            const std::size_t target =
                decay_target(run.pages, age, dirty_decay, sigmoidal);
            if (target == 0U) {
                continue;
            }
            const std::size_t count = std::min(target, limit - moved);
            move_prefix_locked(it, count, DecayState::Muzzy, now_ms);
            moved += count;
        }

        for (const auto& aged : muzzy_snapshot) {
            if (moved >= limit) {
                break;
            }
            const std::uint64_t since = aged.first;
            const std::uintptr_t base = aged.second;
            auto it = free_runs_.find(base);
            if (it == free_runs_.end() ||
                it->second.state != DecayState::Muzzy ||
                it->second.since_ms != since) {
                continue;
            }
            FreeRun& run = it->second;
            const std::uint64_t age = now_ms >= since ? now_ms - since : 0U;
            const std::size_t target = decay_target(
                run.pages, age, muzzy_decay, sigmoidal);
            if (target == 0U) {
                continue;
            }
            const std::size_t count = std::min(target, limit - moved);
            move_prefix_locked(it, count, DecayState::Retained, now_ms);
            moved += count;
        }

        return moved;
    }

    std::size_t active_pages() const {
        return active_pages_.load(std::memory_order_relaxed);
    }
    std::size_t resident_pages() const {
        return resident_pages_.load(std::memory_order_relaxed);
    }
    std::size_t dirty_pages() const {
        return dirty_pages_.load(std::memory_order_relaxed);
    }
    std::size_t muzzy_pages() const {
        return muzzy_pages_.load(std::memory_order_relaxed);
    }
    std::size_t retained_pages() const {
        return retained_pages_.load(std::memory_order_relaxed);
    }
    std::size_t mapped_bytes() const {
        return mapped_bytes_.load(std::memory_order_relaxed);
    }

    bool contains_free(std::uintptr_t address) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = free_runs_.upper_bound(address);
        if (it == free_runs_.begin()) {
            return false;
        }
        --it;
        const FreeRun& run = it->second;
        return address >= run.base &&
               address - run.base < run.pages * page_size_;
    }

    std::size_t page_size() const { return page_size_; }

private:
    static std::size_t decay_target(std::size_t pages,
                                    std::uint64_t age_ms,
                                    std::uint64_t decay_ms,
                                    bool sigmoidal) noexcept {
        if (pages == 0U || decay_ms == 0U || age_ms >= decay_ms) {
            return pages;
        }
        const double fraction = static_cast<double>(age_ms) /
                                static_cast<double>(decay_ms);
        double shaped = fraction;
        if (sigmoidal) {
            // Smoothstep is the normalized integral of a sigmoid-like pacing
            // curve, with zero slope at both endpoints.
            shaped = fraction * fraction * (3.0 - 2.0 * fraction);
        }
        const double scaled = static_cast<double>(pages) * shaped;
        const auto target = static_cast<std::size_t>(scaled);
        if (target == 0U && age_ms > 0U) {
            return 1U;
        }
        return std::min(target, pages);
    }

    Allocation allocate_from_free_runs(std::size_t pages) {
        const DecayState order[] = {
            DecayState::Dirty,
            DecayState::Muzzy,
            DecayState::Retained,
        };

        for (DecayState state : order) {
            const std::set<std::uintptr_t>* candidates = nullptr;
            switch (state) {
                case DecayState::Dirty:
                    candidates = &dirty_runs_;
                    break;
                case DecayState::Muzzy:
                    candidates = &muzzy_runs_;
                    break;
                case DecayState::Retained:
                    candidates = &retained_runs_;
                    break;
            }

            std::uintptr_t best_base = 0;
            std::size_t best_pages = std::numeric_limits<std::size_t>::max();
            for (std::uintptr_t base : *candidates) {
                auto it = free_runs_.find(base);
                if (it == free_runs_.end()) {
                    continue;
                }
                const std::size_t run_pages = it->second.pages;
                if (run_pages >= pages && run_pages < best_pages) {
                    best_base = base;
                    best_pages = run_pages;
                }
            }
            if (best_base == 0U) {
                continue;
            }

            auto it = free_runs_.find(best_base);
            FreeRun run = it->second;
            erase_run_locked(it);
            active_pages_.fetch_add(pages, std::memory_order_relaxed);
            if (state == DecayState::Retained) {
                resident_pages_.fetch_add(pages, std::memory_order_relaxed);
            }

            if (run.pages > pages) {
                add_free_run_locked(run.base + pages * page_size_,
                                    run.pages - pages, state, run.since_ms);
            }
            return Allocation{run.base, pages};
        }
        return {};
    }

    bool add_region(std::size_t minimum_bytes) {
        std::size_t bytes = std::max(region_bytes_, minimum_bytes);
        bytes = align_up(bytes, page_size_);
        for (;;) {
            void* mapping = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                                   -1, 0);
            if (mapping != MAP_FAILED) {
                const auto base = reinterpret_cast<std::uintptr_t>(mapping);
                regions_.push_back(Region{base, bytes});
                mapped_bytes_.fetch_add(bytes, std::memory_order_relaxed);
                add_free_run_locked(base, bytes / page_size_,
                                    DecayState::Retained, 0U);
                return true;
            }
            if (bytes <= kMinRegionBytes) {
                return false;
            }
            bytes /= 2U;
            bytes = align_up(bytes, page_size_);
        }
    }

    void add_free_run_locked(std::uintptr_t base, std::size_t pages,
                             DecayState state, std::uint64_t since) {
        if (pages == 0U) {
            return;
        }

        auto next = free_runs_.lower_bound(base);
        if (next != free_runs_.end() && next->second.base == base) {
            return;
        }

        FreeRun merged{base, pages, state, since};
        // Keep decay-state boundaries intact.  Coalescing a dirty run with a
        // muzzy run would erase useful age information and can accidentally
        // undo a budgeted decay transition.  Runs in the same state do merge,
        // including all slabs released during normal free traffic.
        if (next != free_runs_.end() &&
            merged.base + merged.pages * page_size_ == next->second.base &&
            next->second.state == merged.state) {
            FreeRun adjacent = next->second;
            erase_run_locked(next);
            merged.since_ms = std::min(merged.since_ms, adjacent.since_ms);
            merged.pages += adjacent.pages;
        }

        const auto insertion_point = free_runs_.lower_bound(merged.base);
        if (insertion_point != free_runs_.begin()) {
            auto previous = std::prev(insertion_point);
            FreeRun adjacent = previous->second;
            if (adjacent.base + adjacent.pages * page_size_ == merged.base &&
                adjacent.state == merged.state) {
                erase_run_locked(previous);
                FreeRun combined{adjacent.base,
                                 adjacent.pages + merged.pages,
                                 merged.state,
                                 std::min(adjacent.since_ms,
                                          merged.since_ms)};
                merged = combined;
            }
        }

        free_runs_.emplace(merged.base, merged);
        state_set(merged.state).insert(merged.base);
        age_set(merged.state).insert({merged.since_ms, merged.base});
        if (merged.state == DecayState::Dirty) {
            dirty_pages_.fetch_add(merged.pages, std::memory_order_relaxed);
        } else if (merged.state == DecayState::Muzzy) {
            muzzy_pages_.fetch_add(merged.pages, std::memory_order_relaxed);
        } else {
            retained_pages_.fetch_add(merged.pages, std::memory_order_relaxed);
        }
    }

    void erase_run_locked(std::map<std::uintptr_t, FreeRun>::iterator it) {
        const FreeRun run = it->second;
        state_set(run.state).erase(run.base);
        age_set(run.state).erase({run.since_ms, run.base});
        free_runs_.erase(it);
        if (run.state == DecayState::Dirty) {
            dirty_pages_.fetch_sub(run.pages, std::memory_order_relaxed);
        } else if (run.state == DecayState::Muzzy) {
            muzzy_pages_.fetch_sub(run.pages, std::memory_order_relaxed);
        } else {
            retained_pages_.fetch_sub(run.pages, std::memory_order_relaxed);
        }
    }

    void move_prefix_locked(std::map<std::uintptr_t, FreeRun>::iterator it,
                            std::size_t pages, DecayState destination,
                            std::uint64_t now_ms) {
        FreeRun run = it->second;
        if (pages == 0U) {
            return;
        }
        pages = std::min(pages, run.pages);
        const std::uintptr_t moved_base = run.base;
        erase_run_locked(it);

        if (destination == DecayState::Retained) {
            resident_pages_.fetch_sub(pages, std::memory_order_relaxed);
            static_cast<void>(
                ::madvise(reinterpret_cast<void*>(moved_base),
                          pages * page_size_, MADV_DONTNEED));
        } else {
#if defined(MADV_FREE)
            static_cast<void>(
                ::madvise(reinterpret_cast<void*>(moved_base),
                          pages * page_size_, MADV_FREE));
#endif
        }

        add_free_run_locked(moved_base, pages, destination, now_ms);
        if (run.pages > pages) {
            add_free_run_locked(run.base + pages * page_size_,
                                run.pages - pages, run.state, run.since_ms);
        }
    }

    std::set<std::uintptr_t>& state_set(DecayState state) {
        switch (state) {
            case DecayState::Dirty:
                return dirty_runs_;
            case DecayState::Muzzy:
                return muzzy_runs_;
            case DecayState::Retained:
                return retained_runs_;
        }
        return retained_runs_;
    }

    std::set<std::pair<std::uint64_t, std::uintptr_t>>& age_set(
        DecayState state) {
        switch (state) {
            case DecayState::Dirty:
                return dirty_ages_;
            case DecayState::Muzzy:
                return muzzy_ages_;
            case DecayState::Retained:
                return retained_ages_;
        }
        return retained_ages_;
    }

    std::size_t page_size_;
    std::size_t region_bytes_;
    mutable std::mutex mutex_;
    std::vector<Region> regions_;
    std::map<std::uintptr_t, FreeRun> free_runs_;
    std::set<std::uintptr_t> dirty_runs_;
    std::set<std::uintptr_t> muzzy_runs_;
    std::set<std::uintptr_t> retained_runs_;
    std::set<std::pair<std::uint64_t, std::uintptr_t>> dirty_ages_;
    std::set<std::pair<std::uint64_t, std::uintptr_t>> muzzy_ages_;
    std::set<std::pair<std::uint64_t, std::uintptr_t>> retained_ages_;

    std::atomic<std::size_t> active_pages_{0};
    std::atomic<std::size_t> resident_pages_{0};
    std::atomic<std::size_t> dirty_pages_{0};
    std::atomic<std::size_t> muzzy_pages_{0};
    std::atomic<std::size_t> retained_pages_{0};
    std::atomic<std::size_t> mapped_bytes_{0};
};

struct Slab {
    Slab(Arena* owner, std::size_t class_index_value, std::uintptr_t base_value,
         std::size_t page_count, std::size_t class_size_value)
        : arena(owner),
          class_index(class_index_value),
          base(base_value),
          pages(page_count),
          class_size(class_size_value),
          slot_size(std::max<std::size_t>(class_size_value, 16U)),
          reg_count((page_count * kPageSize) / slot_size),
          bitmap(reg_count),
          requested(new std::atomic<std::uint32_t>[reg_count]),
          nfree(reg_count) {
        for (std::size_t i = 0; i < reg_count; ++i) {
            requested[i].store(0U, std::memory_order_relaxed);
        }
    }

    Arena* arena;
    std::size_t class_index;
    std::uintptr_t base;
    std::size_t pages;
    std::size_t class_size;
    std::size_t slot_size;
    std::size_t reg_count;
    SlotBitmap bitmap;
    std::unique_ptr<std::atomic<std::uint32_t>[]> requested;
    std::atomic<std::size_t> nfree;

    void* slot_pointer(std::size_t index) const {
        return reinterpret_cast<void*>(base + index * slot_size);
    }

    bool slot_index(const void* pointer, std::size_t& index) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(pointer);
        if (address < base) {
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>(address - base);
        if (offset >= reg_count * slot_size) {
            return false;
        }
        if (offset % slot_size != 0U) {
            return false;
        }
        index = offset / slot_size;
        return index < reg_count;
    }
};

struct Bin {
    Bin(Arena* owner, std::size_t class_index_value)
        : arena(owner), class_index(class_index_value) {}

    Bin(const Bin&) = delete;
    Bin& operator=(const Bin&) = delete;

    Arena* arena;
    std::size_t class_index;
    mutable std::mutex mutex;
    std::map<std::uintptr_t, std::shared_ptr<Slab>> slabs;
};

struct Arena {
    Arena(std::size_t arena_index, const Config& config)
        : index(arena_index),
          extents(kPageSize, config.region_bytes) {
        bins.reserve(kSizeClasses.size());
        for (std::size_t i = 0; i < kSizeClasses.size(); ++i) {
            bins.push_back(std::make_unique<Bin>(this, i));
        }
    }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    std::size_t index;
    ExtentManager extents;
    std::vector<std::unique_ptr<Bin>> bins;
};

}  // namespace

std::size_t size_class_count() noexcept { return kSizeClasses.size(); }

SizeClass size_class_at(std::size_t index) {
    if (index >= kSizeClasses.size()) {
        throw std::out_of_range("jemalloc::size_class_at: index out of range");
    }
    return kSizeClasses[index];
}

SizeClass size_class_for(std::size_t request) noexcept {
    if (request == 0U) {
        request = 1U;
    }
    if (request > kSmallObjectMax) {
        return SizeClass{kSizeClasses.size(), 0U, 0U};
    }
    const auto it = std::lower_bound(kClassSizes.begin(), kClassSizes.end(),
                                     request);
    const std::size_t index =
        static_cast<std::size_t>(std::distance(kClassSizes.begin(), it));
    if (index >= kSizeClasses.size()) {
        return SizeClass{kSizeClasses.size(), 0U, 0U};
    }
    return kSizeClasses[index];
}

std::size_t size_class_index_for(std::size_t request) noexcept {
    return size_class_for(request).index;
}

std::size_t size_class_size_for(std::size_t request) noexcept {
    return size_class_for(request).size;
}

std::size_t natural_alignment_for(std::size_t request) noexcept {
    const SizeClass size_class = size_class_for(request);
    if (size_class.size == 0U) {
        return kPageSize;
    }
    return size_class.alignment;
}

double internal_fragmentation_ratio(std::size_t request) noexcept {
    if (request == 0U) {
        request = 1U;
    }
    if (request > kSmallObjectMax) {
        const std::size_t pages =
            (request + kPageSize - 1U) / kPageSize;
        const std::size_t allocated = pages * kPageSize;
        return static_cast<double>(allocated - request) /
               static_cast<double>(allocated);
    }
    const SizeClass size_class = size_class_for(request);
    const double allocated = static_cast<double>(size_class.size);
    return (allocated - static_cast<double>(request)) / allocated;
}

struct Allocator::Impl : std::enable_shared_from_this<Allocator::Impl> {
    struct Tcache;

    explicit Impl(Config config);
    ~Impl();

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void shutdown();

    void* allocate_small(Tcache& cache, std::size_t class_index,
                         std::size_t requested);
    void* allocate_large(std::size_t bytes, std::size_t alignment);
    void* allocate(std::size_t bytes, std::size_t alignment);
    bool deallocate(void* pointer) noexcept;

    void flush_tcache(Tcache& cache);
    void flush_all_thread_caches();
    void flush_class(Tcache& cache, std::size_t class_index);

    std::size_t decay(std::size_t page_limit);
    std::size_t advance_time(std::uint64_t milliseconds);
    Stats stats() const noexcept;
    std::vector<ArenaStats> arena_stats() const;

    std::shared_ptr<Slab> create_slab_locked(Arena& arena, Bin& bin);
    void detach_slab_if_empty_locked(Bin& bin,
                                     const std::shared_ptr<Slab>& slab);
    std::size_t slot_index_for(const ActiveExtent& extent,
                               const void* pointer) const noexcept;
    void release_large(const std::shared_ptr<ActiveExtent>& extent) noexcept;

    Tcache* find_thread_cache() noexcept;
    Tcache& acquire_thread_cache();
    std::size_t choose_arena() noexcept;
    std::vector<std::unique_ptr<Tcache>>& thread_caches();

    Config config_;
    std::vector<std::unique_ptr<Arena>> arenas_;
    PageMap page_map_;
    std::atomic<std::size_t> next_arena_{0};
    std::atomic<std::uint64_t> now_ms_{0};
    std::atomic<bool> shutting_down_{false};

    std::atomic<std::size_t> allocated_{0};
    std::atomic<std::uint64_t> allocations_{0};
    std::atomic<std::uint64_t> frees_{0};
    std::atomic<std::uint64_t> reallocations_{0};
    std::atomic<std::uint64_t> tcache_fills_{0};
    std::atomic<std::uint64_t> tcache_flushes_{0};
    std::atomic<std::uint64_t> slab_creations_{0};
    std::atomic<std::uint64_t> slab_destructions_{0};
    std::atomic<std::uint64_t> large_allocations_{0};
    std::atomic<std::uint64_t> double_frees_{0};
    std::atomic<std::uint64_t> invalid_frees_{0};
    std::atomic<std::uint64_t> decay_transitions_{0};
};

struct Allocator::Impl::Tcache {
    struct CachedObject {
        Slab* slab{nullptr};
        std::size_t slot_index{0};
        void* pointer{nullptr};
        std::uint32_t requested{0};
    };

    Tcache(std::weak_ptr<Impl> owner_value, std::size_t arena_index_value,
           std::size_t max_cached_value)
        : owner(std::move(owner_value)),
          arena_index(arena_index_value),
          max_cached(max_cached_value) {
        for (auto& list : lists) {
            list.reserve(max_cached);
        }
    }

    ~Tcache() {
        if (auto impl = owner.lock()) {
            impl->flush_tcache(*this);
        }
    }

    Tcache(const Tcache&) = delete;
    Tcache& operator=(const Tcache&) = delete;

    std::weak_ptr<Impl> owner;
    std::size_t arena_index;
    std::size_t max_cached;
    std::array<std::vector<CachedObject>, kSizeClasses.size()> lists;
};

Allocator::Impl::Impl(Config config) : config_(std::move(config)) {
    config_.arena_count = std::max<std::size_t>(config_.arena_count, 1U);
    config_.tcache_max = std::max<std::size_t>(config_.tcache_max, 1U);
    config_.tcache_max = std::min<std::size_t>(config_.tcache_max, 4096U);
    config_.decay_batch_pages =
        std::min<std::size_t>(config_.decay_batch_pages,
                              std::numeric_limits<std::size_t>::max() / 2U);
    arenas_.reserve(config_.arena_count);
    for (std::size_t i = 0; i < config_.arena_count; ++i) {
        arenas_.push_back(std::make_unique<Arena>(i, config_));
    }
}

Allocator::Impl::~Impl() = default;

std::vector<std::unique_ptr<Allocator::Impl::Tcache>>&
Allocator::Impl::thread_caches() {
    static thread_local std::vector<std::unique_ptr<Tcache>> caches;
    return caches;
}

Allocator::Impl::Tcache* Allocator::Impl::find_thread_cache() noexcept {
    for (const auto& cache : thread_caches()) {
        if (cache->owner.lock().get() == this) {
            return cache.get();
        }
    }
    return nullptr;
}

std::size_t Allocator::Impl::choose_arena() noexcept {
    const std::size_t count = arenas_.size();
    if (count == 0U) {
        return 0U;
    }
    const std::size_t sequence =
        next_arena_.fetch_add(1, std::memory_order_relaxed);
    return sequence % count;
}

Allocator::Impl::Tcache& Allocator::Impl::acquire_thread_cache() {
    if (Tcache* existing = find_thread_cache()) {
        return *existing;
    }
    auto cache = std::make_unique<Tcache>(weak_from_this(), choose_arena(),
                                          config_.tcache_max);
    Tcache& reference = *cache;
    thread_caches().push_back(std::move(cache));
    return reference;
}

std::shared_ptr<Slab> Allocator::Impl::create_slab_locked(Arena& arena,
                                                          Bin& bin) {
    const SizeClass size_class = kSizeClasses[bin.class_index];
    const std::size_t pages = slab_page_count(size_class.size, kPageSize);
    const ExtentManager::Allocation allocation = arena.extents.allocate(pages);

    std::shared_ptr<Slab> slab;
    try {
        slab = std::make_shared<Slab>(&arena, bin.class_index,
                                     allocation.base, allocation.pages,
                                     size_class.size);
        auto extent = std::make_shared<ActiveExtent>();
        extent->base = allocation.base;
        extent->pages = allocation.pages;
        extent->arena = &arena;
        extent->class_index = bin.class_index;
        extent->slab = slab;
        extent->user_pointer = reinterpret_cast<void*>(allocation.base);
        extent->requested_size = size_class.size;
        extent->usable_size = size_class.size;
        page_map_.add(extent);
    } catch (...) {
        arena.extents.release(allocation.base, allocation.pages,
                              now_ms_.load(std::memory_order_relaxed));
        throw;
    }

    try {
        bin.slabs.emplace(slab->base, slab);
    } catch (...) {
        page_map_.remove(slab->base);
        arena.extents.release(slab->base, slab->pages,
                              now_ms_.load(std::memory_order_relaxed));
        throw;
    }
    slab_creations_.fetch_add(1, std::memory_order_relaxed);
    return slab;
}

void Allocator::Impl::detach_slab_if_empty_locked(
    Bin& bin, const std::shared_ptr<Slab>& slab) {
    // The caller may have passed a reference to the shared_ptr stored in the
    // bin.  Keep an independent reference while the map node is erased.
    const std::shared_ptr<Slab> keep_alive = slab;
    if (keep_alive->nfree.load(std::memory_order_relaxed) !=
        keep_alive->reg_count) {
        return;
    }
    const auto it = bin.slabs.find(keep_alive->base);
    if (it == bin.slabs.end() ||
        it->second.get() != keep_alive.get()) {
        return;
    }
    bin.slabs.erase(it);
    page_map_.remove(keep_alive->base);
    keep_alive->arena->extents.release(
        keep_alive->base, keep_alive->pages,
        now_ms_.load(std::memory_order_relaxed));
    slab_destructions_.fetch_add(1, std::memory_order_relaxed);
}

void* Allocator::Impl::allocate_small(Tcache& cache,
                                     std::size_t class_index,
                                     std::size_t requested) {
    auto& objects = cache.lists[class_index];
    if (objects.empty()) {
        Arena& arena = *arenas_[cache.arena_index];
        Bin& bin = *arena.bins[class_index];
        const std::size_t target = config_.tcache_max;
        std::lock_guard<std::mutex> lock(bin.mutex);

        while (objects.size() < target) {
            std::shared_ptr<Slab> slab;
            for (const auto& entry : bin.slabs) {
                if (entry.second->nfree.load(std::memory_order_relaxed) > 0U) {
                    slab = entry.second;
                    break;
                }
            }
            if (!slab) {
                slab = create_slab_locked(arena, bin);
            }

            bool found = false;
            for (std::size_t i = 0; i < slab->reg_count; ++i) {
                if (slab->bitmap.transition(
                        i, static_cast<std::uint8_t>(SlotState::Free),
                        static_cast<std::uint8_t>(SlotState::Cached))) {
                    slab->nfree.fetch_sub(1, std::memory_order_relaxed);
                    objects.push_back(Tcache::CachedObject{
                        slab.get(), i, slab->slot_pointer(i), 0U});
                    found = true;
                    break;
                }
            }
            if (!found) {
                // A concurrent cross-arena release can change nfree between
                // the address-ordered scan and the slot scan.  Re-scan once;
                // otherwise an empty slab was inserted, which is impossible.
                continue;
            }
        }
        tcache_fills_.fetch_add(1, std::memory_order_relaxed);
    }

    const Tcache::CachedObject object = objects.back();
    objects.pop_back();
    object.slab->requested[object.slot_index].store(
        static_cast<std::uint32_t>(requested), std::memory_order_relaxed);
    if (!object.slab->bitmap.transition(
            object.slot_index, static_cast<std::uint8_t>(SlotState::Cached),
            static_cast<std::uint8_t>(SlotState::Allocated))) {
        throw std::bad_alloc();
    }
    allocated_.fetch_add(requested, std::memory_order_relaxed);
    allocations_.fetch_add(1, std::memory_order_relaxed);
    return object.pointer;
}

void* Allocator::Impl::allocate_large(std::size_t bytes,
                                     std::size_t alignment) {
    if (bytes == 0U) {
        bytes = 1U;
    }
    if (bytes > std::numeric_limits<std::size_t>::max() - alignment ||
        alignment > kMaxAlignment) {
        throw std::bad_alloc();
    }

    std::size_t required = bytes;
    if (alignment > kPageSize) {
        required += alignment;
    }
    if (required > std::numeric_limits<std::size_t>::max() - (kPageSize - 1U)) {
        throw std::bad_alloc();
    }
    const std::size_t pages = (required + kPageSize - 1U) / kPageSize;
    if (pages == 0U) {
        throw std::bad_alloc();
    }

    Tcache* cache = find_thread_cache();
    const std::size_t arena_index =
        cache != nullptr ? cache->arena_index : choose_arena();
    Arena& arena = *arenas_[arena_index];
    const ExtentManager::Allocation allocation = arena.extents.allocate(pages);
    const std::uintptr_t user_address =
        align_up_address(allocation.base, alignment);
    const std::uintptr_t offset = user_address - allocation.base;
    const std::size_t extent_bytes = allocation.pages * kPageSize;
    if (offset >= extent_bytes) {
        arena.extents.release(allocation.base, allocation.pages,
                              now_ms_.load(std::memory_order_relaxed));
        throw std::bad_alloc();
    }

    std::shared_ptr<ActiveExtent> extent;
    try {
        extent = std::make_shared<ActiveExtent>();
        extent->base = allocation.base;
        extent->pages = allocation.pages;
        extent->arena = &arena;
        extent->class_index = kSizeClasses.size();
        extent->user_pointer = reinterpret_cast<void*>(user_address);
        extent->requested_size = bytes;
        extent->usable_size = extent_bytes - static_cast<std::size_t>(offset);
        page_map_.add(extent);
    } catch (...) {
        arena.extents.release(allocation.base, allocation.pages,
                              now_ms_.load(std::memory_order_relaxed));
        throw;
    }

    allocated_.fetch_add(bytes, std::memory_order_relaxed);
    allocations_.fetch_add(1, std::memory_order_relaxed);
    large_allocations_.fetch_add(1, std::memory_order_relaxed);
    return extent->user_pointer;
}

void* Allocator::Impl::allocate(std::size_t bytes, std::size_t alignment) {
    if (shutting_down_.load(std::memory_order_acquire)) {
        throw std::bad_alloc();
    }
    if (!is_power_of_two(alignment) || alignment > kMaxAlignment) {
        throw std::invalid_argument("jemalloc: alignment must be a power of two");
    }
    if (bytes == 0U) {
        bytes = 1U;
    }
    if (bytes > kSmallObjectMax || alignment > 16U) {
        return allocate_large(bytes, alignment);
    }
    Tcache& cache = acquire_thread_cache();
    const SizeClass size_class = size_class_for(bytes);
    return allocate_small(cache, size_class.index, bytes);
}

std::size_t Allocator::Impl::slot_index_for(
    const ActiveExtent& extent, const void* pointer) const noexcept {
    std::size_t index = 0;
    if (!extent.slab || !extent.slab->slot_index(pointer, index)) {
        return std::numeric_limits<std::size_t>::max();
    }
    return index;
}

void Allocator::Impl::release_large(
    const std::shared_ptr<ActiveExtent>& extent) noexcept {
    page_map_.remove(extent->base);
    extent->arena->extents.release(extent->base, extent->pages,
                                   now_ms_.load(std::memory_order_relaxed));
    allocated_.fetch_sub(extent->requested_size, std::memory_order_relaxed);
    frees_.fetch_add(1, std::memory_order_relaxed);
}

bool Allocator::Impl::deallocate(void* pointer) noexcept {
    if (pointer == nullptr) {
        return true;
    }
    try {
        const auto address = reinterpret_cast<std::uintptr_t>(pointer);
        std::shared_ptr<ActiveExtent> extent = page_map_.find(address);
        if (!extent) {
            bool was_released = false;
            for (const auto& arena : arenas_) {
                if (arena->extents.contains_free(address)) {
                    was_released = true;
                    break;
                }
            }
            if (was_released) {
                double_frees_.fetch_add(1, std::memory_order_relaxed);
            } else {
                invalid_frees_.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }

        if (!extent->slab) {
            if (pointer != extent->user_pointer) {
                invalid_frees_.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            bool expected = true;
            if (!extent->live.compare_exchange_strong(
                    expected, false, std::memory_order_acq_rel)) {
                double_frees_.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            release_large(extent);
            return true;
        }

        const std::size_t slot_index = slot_index_for(*extent, pointer);
        if (slot_index == std::numeric_limits<std::size_t>::max()) {
            invalid_frees_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        const std::shared_ptr<Slab> slab = extent->slab;
        Tcache* cache = find_thread_cache();
        if (cache == nullptr) {
            cache = &acquire_thread_cache();
        }

        if (cache->arena_index == slab->arena->index) {
            auto& objects = cache->lists[slab->class_index];
            const std::uint8_t current =
                slab->bitmap.get(slot_index);
            if (current !=
                static_cast<std::uint8_t>(SlotState::Allocated)) {
                if (current ==
                        static_cast<std::uint8_t>(SlotState::Free) ||
                    current ==
                        static_cast<std::uint8_t>(SlotState::Cached)) {
                    double_frees_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    invalid_frees_.fetch_add(1, std::memory_order_relaxed);
                }
                return false;
            }
            const std::uint32_t requested =
                slab->requested[slot_index].load(std::memory_order_relaxed);
            if (objects.size() >= cache->max_cached) {
                flush_class(*cache, slab->class_index);
            }
            if (!slab->bitmap.transition(
                    slot_index,
                    static_cast<std::uint8_t>(SlotState::Allocated),
                    static_cast<std::uint8_t>(SlotState::Cached))) {
                const std::uint8_t actual = slab->bitmap.get(slot_index);
                if (actual == static_cast<std::uint8_t>(SlotState::Free) ||
                    actual == static_cast<std::uint8_t>(SlotState::Cached)) {
                    double_frees_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    invalid_frees_.fetch_add(1, std::memory_order_relaxed);
                }
                return false;
            }
            objects.push_back(
                Tcache::CachedObject{slab.get(), slot_index, pointer, requested});
            allocated_.fetch_sub(requested, std::memory_order_relaxed);
            frees_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        Bin& bin = *slab->arena->bins[slab->class_index];
        std::lock_guard<std::mutex> lock(bin.mutex);
        const std::uint8_t observed = slab->bitmap.get(slot_index);
        const std::uint32_t requested =
            observed == static_cast<std::uint8_t>(SlotState::Allocated)
                ? slab->requested[slot_index].load(std::memory_order_relaxed)
                : 0U;
        if (!slab->bitmap.transition(
                slot_index, static_cast<std::uint8_t>(SlotState::Allocated),
                static_cast<std::uint8_t>(SlotState::Free))) {
            const std::uint8_t actual = slab->bitmap.get(slot_index);
            if (actual == static_cast<std::uint8_t>(SlotState::Free) ||
                actual == static_cast<std::uint8_t>(SlotState::Cached)) {
                double_frees_.fetch_add(1, std::memory_order_relaxed);
            } else {
                invalid_frees_.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }
        slab->nfree.fetch_add(1, std::memory_order_relaxed);
        allocated_.fetch_sub(requested, std::memory_order_relaxed);
        frees_.fetch_add(1, std::memory_order_relaxed);
        detach_slab_if_empty_locked(bin, slab);
        return true;
    } catch (...) {
        invalid_frees_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
}

void Allocator::Impl::flush_class(Tcache& cache, std::size_t class_index) {
    auto& objects = cache.lists[class_index];
    if (objects.empty()) {
        return;
    }
    Arena& arena = *arenas_[cache.arena_index];
    Bin& bin = *arena.bins[class_index];
    std::lock_guard<std::mutex> lock(bin.mutex);

    std::size_t flushed = 0;
    for (const Tcache::CachedObject& object : objects) {
        if (object.slab->bitmap.transition(
                object.slot_index,
                static_cast<std::uint8_t>(SlotState::Cached),
                static_cast<std::uint8_t>(SlotState::Free))) {
            object.slab->nfree.fetch_add(1, std::memory_order_relaxed);
            ++flushed;
            const auto slab_it = bin.slabs.find(object.slab->base);
            if (slab_it != bin.slabs.end()) {
                detach_slab_if_empty_locked(bin, slab_it->second);
            }
        }
    }
    objects.clear();
    if (flushed != 0U) {
        tcache_flushes_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Allocator::Impl::flush_tcache(Tcache& cache) {
    for (std::size_t i = 0; i < kSizeClasses.size(); ++i) {
        flush_class(cache, i);
    }
}

void Allocator::Impl::flush_all_thread_caches() {
    for (const auto& cache : thread_caches()) {
        if (cache->owner.lock().get() == this) {
            flush_tcache(*cache);
        }
    }
}

void Allocator::Impl::shutdown() {
    if (shutting_down_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    auto& caches = thread_caches();
    for (auto it = caches.begin(); it != caches.end();) {
        if ((*it)->owner.lock().get() == this) {
            flush_tcache(**it);
            it = caches.erase(it);
        } else {
            ++it;
        }
    }
}

std::size_t Allocator::Impl::decay(std::size_t page_limit) {
    const std::uint64_t now = now_ms_.load(std::memory_order_relaxed);
    std::size_t moved = 0;
    for (const auto& arena : arenas_) {
        std::size_t remaining = 0U;
        if (page_limit != 0U) {
            if (moved >= page_limit) {
                break;
            }
            remaining = page_limit - moved;
        }
        moved += arena->extents.decay(
            now, config_.dirty_decay_ms, config_.muzzy_decay_ms, remaining,
            config_.sigmoidal_decay);
    }
    decay_transitions_.fetch_add(moved, std::memory_order_relaxed);
    return moved;
}

std::size_t Allocator::Impl::advance_time(std::uint64_t milliseconds) {
    const std::uint64_t old = now_ms_.load(std::memory_order_relaxed);
    const std::uint64_t next =
        milliseconds > std::numeric_limits<std::uint64_t>::max() - old
            ? std::numeric_limits<std::uint64_t>::max()
            : old + milliseconds;
    now_ms_.store(next, std::memory_order_relaxed);
    return decay(0U);
}

Stats Allocator::Impl::stats() const noexcept {
    Stats result;
    result.now_ms = now_ms_.load(std::memory_order_relaxed);
    result.allocated = allocated_.load(std::memory_order_relaxed);
    result.allocations = allocations_.load(std::memory_order_relaxed);
    result.frees = frees_.load(std::memory_order_relaxed);
    result.reallocations = reallocations_.load(std::memory_order_relaxed);
    result.tcache_fills = tcache_fills_.load(std::memory_order_relaxed);
    result.tcache_flushes = tcache_flushes_.load(std::memory_order_relaxed);
    result.slab_creations = slab_creations_.load(std::memory_order_relaxed);
    result.slab_destructions =
        slab_destructions_.load(std::memory_order_relaxed);
    result.large_allocations =
        large_allocations_.load(std::memory_order_relaxed);
    result.double_frees = double_frees_.load(std::memory_order_relaxed);
    result.invalid_frees = invalid_frees_.load(std::memory_order_relaxed);
    result.decay_transitions =
        decay_transitions_.load(std::memory_order_relaxed);
    result.arenas = arenas_.size();

    std::size_t active_pages = 0;
    std::size_t resident_pages = 0;
    std::size_t dirty_pages = 0;
    std::size_t muzzy_pages = 0;
    std::size_t retained_pages = 0;
    std::size_t mapped_bytes = 0;
    for (const auto& arena : arenas_) {
        active_pages += arena->extents.active_pages();
        resident_pages += arena->extents.resident_pages();
        dirty_pages += arena->extents.dirty_pages();
        muzzy_pages += arena->extents.muzzy_pages();
        retained_pages += arena->extents.retained_pages();
        mapped_bytes += arena->extents.mapped_bytes();
    }
    result.active_pages = active_pages;
    result.dirty_pages = dirty_pages;
    result.muzzy_pages = muzzy_pages;
    result.retained_pages = retained_pages;
    result.active = active_pages * kPageSize;
    result.resident = resident_pages * kPageSize;
    result.dirty = dirty_pages * kPageSize;
    result.muzzy = muzzy_pages * kPageSize;
    result.retained = retained_pages * kPageSize;
    result.mapped = mapped_bytes;
    return result;
}

std::vector<ArenaStats> Allocator::Impl::arena_stats() const {
    std::vector<ArenaStats> result;
    result.reserve(arenas_.size());
    for (const auto& arena : arenas_) {
        ArenaStats stats;
        stats.index = arena->index;
        stats.active_pages = arena->extents.active_pages();
        stats.dirty_pages = arena->extents.dirty_pages();
        stats.muzzy_pages = arena->extents.muzzy_pages();
        stats.retained_pages = arena->extents.retained_pages();
        stats.mapped_bytes = arena->extents.mapped_bytes();
        std::size_t slab_count = 0;
        for (const auto& bin : arena->bins) {
            std::lock_guard<std::mutex> lock(bin->mutex);
            slab_count += bin->slabs.size();
        }
        stats.slab_count = slab_count;
        result.push_back(stats);
    }
    return result;
}

Allocator::Allocator(Config config)
    : impl_(std::make_shared<Impl>(std::move(config))) {}

Allocator::~Allocator() {
    if (impl_) {
        impl_->shutdown();
    }
}

Allocator::Allocator(Allocator&& other) noexcept
    : impl_(std::move(other.impl_)) {}

Allocator& Allocator::operator=(Allocator&& other) noexcept {
    if (this != &other) {
        if (impl_) {
            impl_->shutdown();
        }
        impl_ = std::move(other.impl_);
    }
    return *this;
}

void* Allocator::allocate(std::size_t bytes) {
    if (!impl_) {
        throw std::bad_alloc();
    }
    return impl_->allocate(bytes, 16U);
}

void* Allocator::allocate(std::size_t bytes, std::size_t alignment) {
    if (!impl_) {
        throw std::bad_alloc();
    }
    return impl_->allocate(bytes, alignment);
}

void* Allocator::try_allocate(std::size_t bytes) noexcept {
    try {
        return allocate(bytes);
    } catch (...) {
        return nullptr;
    }
}

void* Allocator::try_allocate(std::size_t bytes,
                              std::size_t alignment) noexcept {
    try {
        return allocate(bytes, alignment);
    } catch (...) {
        return nullptr;
    }
}

void* Allocator::calloc(std::size_t count, std::size_t bytes) {
    if (count != 0U &&
        bytes > std::numeric_limits<std::size_t>::max() / count) {
        throw std::bad_alloc();
    }
    const std::size_t total = count * bytes;
    void* pointer = allocate(total == 0U ? 1U : total);
    std::memset(pointer, 0, total);
    return pointer;
}

void* Allocator::reallocate(void* pointer, std::size_t bytes) {
    if (!impl_) {
        throw std::bad_alloc();
    }
    if (pointer == nullptr) {
        return allocate(bytes);
    }
    if (bytes == 0U) {
        static_cast<void>(impl_->deallocate(pointer));
        return nullptr;
    }

    const std::size_t old_usable = usable_size(pointer);
    if (old_usable == 0U) {
        throw std::invalid_argument("jemalloc: realloc of invalid pointer");
    }
    void* replacement = allocate(bytes);
    std::memcpy(replacement, pointer, std::min(old_usable, bytes));
    static_cast<void>(impl_->deallocate(pointer));
    impl_->reallocations_.fetch_add(1, std::memory_order_relaxed);
    return replacement;
}

bool Allocator::deallocate(void* pointer) noexcept {
    if (!impl_) {
        return pointer == nullptr;
    }
    return impl_->deallocate(pointer);
}

std::size_t Allocator::usable_size(const void* pointer) const noexcept {
    if (!impl_ || pointer == nullptr) {
        return 0U;
    }
    try {
        const auto address = reinterpret_cast<std::uintptr_t>(pointer);
        const std::shared_ptr<ActiveExtent> extent =
            impl_->page_map_.find(address);
        if (!extent) {
            return 0U;
        }
        if (extent->slab) {
            std::size_t index = 0;
            if (!extent->slab->slot_index(pointer, index)) {
                return 0U;
            }
            if (extent->slab->bitmap.get(index) !=
                static_cast<std::uint8_t>(SlotState::Allocated)) {
                return 0U;
            }
            return extent->slab->class_size;
        }
        if (!extent->live.load(std::memory_order_acquire)) {
            return 0U;
        }
        if (pointer != extent->user_pointer) {
            return 0U;
        }
        return extent->usable_size;
    } catch (...) {
        return 0U;
    }
}

bool Allocator::owns(const void* pointer) const noexcept {
    return usable_size(pointer) != 0U;
}

void Allocator::flush_thread_cache() {
    if (impl_) {
        impl_->flush_all_thread_caches();
    }
}

std::size_t Allocator::advance_time(std::uint64_t milliseconds) {
    if (!impl_) {
        return 0U;
    }
    return impl_->advance_time(milliseconds);
}

std::size_t Allocator::decay(std::size_t page_limit) {
    if (!impl_) {
        return 0U;
    }
    if (page_limit == 0U) {
        page_limit = impl_->config_.decay_batch_pages;
    }
    return impl_->decay(page_limit);
}

Stats Allocator::stats() const noexcept {
    if (!impl_) {
        return {};
    }
    return impl_->stats();
}

std::vector<ArenaStats> Allocator::arena_stats() const {
    if (!impl_) {
        return {};
    }
    return impl_->arena_stats();
}

const Config& Allocator::config() const noexcept {
    static const Config empty_config{};
    return impl_ ? impl_->config_ : empty_config;
}

}  // namespace jemalloc
