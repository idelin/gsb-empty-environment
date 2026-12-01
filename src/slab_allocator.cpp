#include "slab_alloc/slab_allocator.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>

namespace slab_alloc {

void DetailDetachTls(void* impl_raw, unsigned int owner_id) noexcept;

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using usize = std::size_t;
using uptr = std::uintptr_t;

constexpr u32 kNoSlab = UINT32_MAX;
constexpr u32 kNoPage = UINT32_MAX;
constexpr u32 kNoOwner = 0U;
constexpr usize kCacheLine = 64U;
constexpr usize kTagMask = 0xFU;
constexpr usize kBitmapWords = 4U;
constexpr usize kBitmapBits = 256U;
constexpr usize kMaxSlabPages = 32U;
constexpr usize kMaxBuddyOrder = 32U;
constexpr u64 kArenaMagic = 0x534C41425F415245ULL;

// 25 size classes: 2^k and 1.5 * 2^k steps from 16B up to 64KiB.
constexpr usize kNumClasses = 25U;
constexpr usize kClassSizes[kNumClasses] = {
    16U, 24U, 32U, 48U, 64U, 96U, 128U, 192U, 256U, 384U, 512U, 768U,
    1024U, 1536U, 2048U, 3072U, 4096U, 6144U, 8192U, 12288U, 16384U,
    24576U, 32768U, 49152U, 65536U};

usize ClassForSize(usize bytes) noexcept {
    usize lo = 0U;
    usize hi = kNumClasses;
    while (lo < hi) {
        const usize mid = lo + (hi - lo) / 2U;
        if (kClassSizes[mid] < bytes) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return lo;
}

// On-slab stride of an object. Every returned object keeps at least
// kMinClassSize bytes of alignment even when the class size itself (e.g. 24B)
// would only provide 8B alignment.
usize StrideForClass(usize cls) noexcept {
    const usize object_size = kClassSizes[cls];
    return (object_size + kMinClassSize - 1U) & ~(kMinClassSize - 1U);
}

usize RoundUpPow2(usize value) noexcept {
    usize result = 1U;
    while (result < value) {
        result <<= 1U;
    }
    return result;
}

usize RoundUp(usize value, usize alignment) noexcept {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

u32 FloorLog2(u32 value) noexcept {
    u32 log = 0U;
    while (value > 1U) {
        value >>= 1U;
        ++log;
    }
    return log;
}

struct FreeNode {
    FreeNode* next;
};

struct SlabHeader {
    // Packed MPSC remote-free stack top: low 4 bits are an ABA tag,
    // remaining bits point at the most recently pushed FreeNode.
    std::atomic<uptr> remote_top;
    FreeNode* local_free;
    SlabHeader* local_next;
    SlabHeader* orphan_next;
    std::atomic<u32> live;
    void* base;
    u32 first_page;
    u32 pool_next;
    std::atomic<u32> owner_thread;
    u16 num_pages;
    u16 num_objects;
    u8 size_class;
    u8 in_orphan;
    u8 reserved[2];
    // Debug allocation bitmap, one bit per object slot.
    std::atomic<u64> bitmap[kBitmapWords];
};

struct PageInfo {
    u32 slab_index;
    u32 next;
    u32 prev;
    u8 order;
    u8 in_use;
    u8 reserved[2];
};

struct ThreadCache {
    std::atomic<u64> owner_key;
    u32 slot;
    u32 reserved;
    SlabHeader* partial[kNumClasses];
};

struct Spinlock {
    Spinlock() noexcept = default;
    void Lock() noexcept {
        while (flag.test_and_set(std::memory_order_acquire)) {
#if defined(__i386__) || defined(__x86_64__)
            __builtin_ia32_pause();
#endif
        }
    }
    void Unlock() noexcept { flag.clear(std::memory_order_release); }
    std::atomic_flag flag = ATOMIC_FLAG_INIT;
};

struct GlobalHeader {
    u64 magic;
    u8* data_base;
    u8* data_end;
    u32 num_data_pages;
    u32 max_order;
    u32 slab_capacity;
    u32 max_threads;
    u32 free_slab_head;
    u8 debug_checks;
    u8 class_order[kNumClasses];
    PageInfo* pages;
    SlabHeader* slabs;
    ThreadCache* threads;
    SlabHeader* orphan_head[kNumClasses];
    u32 buddy_head[kMaxBuddyOrder];
    Spinlock central;
    std::atomic<u64> next_thread_key;
    std::atomic<u64> bytes_allocated;
    std::atomic<u64> bytes_in_use;
    std::atomic<u64> bytes_reserved;
    std::atomic<u64> free_bytes;
    std::atomic<u64> live_objects;
    std::atomic<u64> live_slabs;
    std::atomic<u64> total_allocations;
    std::atomic<u64> total_frees;
    std::atomic<u64> remote_frees;
    std::atomic<u64> remote_drains;
    std::atomic<u64> slab_refills;
    std::atomic<u64> slab_returns;
    std::atomic<u64> buddy_merges;
    std::atomic<u64> failed_allocations;
    std::atomic<u64> rejected_frees;
    std::atomic<u64> double_frees_detected;
};

struct TlsState {
    void* impl_raw = nullptr;
    u32 owner_id = kNoOwner;
    ~TlsState();
};

thread_local TlsState t_tls;

}  // namespace

struct Allocator::Impl {
    void* arena_base = nullptr;
    usize arena_size = 0U;
    GlobalHeader* h = nullptr;

    static usize MetadataBytes(u32 max_data_pages, u32 max_threads) noexcept {
        const usize page_table =
            RoundUp(static_cast<usize>(max_data_pages) * sizeof(PageInfo), kCacheLine);
        const usize slab_pool =
            RoundUp(static_cast<usize>(max_data_pages) * sizeof(SlabHeader), kCacheLine);
        const usize thread_cache =
            RoundUp(static_cast<usize>(max_threads) * sizeof(ThreadCache), kCacheLine);
        return RoundUp(sizeof(GlobalHeader), kCacheLine) + page_table + slab_pool +
               thread_cache;
    }

    ThreadCache* CacheForOwner(u32 owner_id) noexcept {
        if (owner_id == kNoOwner) {
            return nullptr;
        }
        return &h->threads[owner_id - 1U];
    }

    u32 AttachThread() noexcept {
        if (t_tls.impl_raw == this && t_tls.owner_id != kNoOwner) {
            return t_tls.owner_id;
        }
        if (t_tls.impl_raw != nullptr) {
            static_cast<Impl*>(t_tls.impl_raw)->DetachThread(t_tls.owner_id);
        }
        for (u32 i = 0U; i < h->max_threads; ++i) {
            ThreadCache& cache = h->threads[i];
            const u64 key =
                h->next_thread_key.fetch_add(1U, std::memory_order_relaxed) + 1U;
            u64 expected = 0U;
            if (cache.owner_key.compare_exchange_strong(
                    expected, key, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                cache.slot = i;
                cache.reserved = 0U;
                for (usize cls = 0U; cls < kNumClasses; ++cls) {
                    cache.partial[cls] = nullptr;
                }
                t_tls.impl_raw = this;
                t_tls.owner_id = i + 1U;
                return i + 1U;
            }
        }
        return kNoOwner;
    }

    void DetachThread(u32 owner_id) noexcept {
        if (owner_id == kNoOwner) {
            t_tls.impl_raw = nullptr;
            t_tls.owner_id = kNoOwner;
            return;
        }
        ThreadCache& cache = h->threads[owner_id - 1U];
        h->central.Lock();
        for (usize cls = 0U; cls < kNumClasses; ++cls) {
            SlabHeader* slab = cache.partial[cls];
            while (slab != nullptr) {
                SlabHeader* const next = slab->local_next;
                if (slab->live.load(std::memory_order_acquire) == 0U) {
                    ReturnSlabLocked(slab);
                } else {
                    slab->owner_thread.store(kNoOwner, std::memory_order_release);
                    slab->in_orphan = 1U;
                    slab->orphan_next = h->orphan_head[cls];
                    h->orphan_head[cls] = slab;
                }
                slab = next;
            }
            cache.partial[cls] = nullptr;
        }
        h->central.Unlock();
        cache.owner_key.store(0U, std::memory_order_release);
        if (t_tls.impl_raw == this && t_tls.owner_id == owner_id) {
            t_tls.impl_raw = nullptr;
            t_tls.owner_id = kNoOwner;
        }
    }

    void DrainRemote(SlabHeader* slab) noexcept {
        const uptr packed = slab->remote_top.exchange(0U, std::memory_order_acq_rel);
        if (packed == 0U) {
            return;
        }
        FreeNode* node =
            reinterpret_cast<FreeNode*>(packed & ~static_cast<uptr>(kTagMask));
        // The MPSC stack hands nodes back in reverse push order; splice the
        // whole batch onto the front of the owner's local free chain so
        // remotely freed slots are reused before untouched slab capacity.
        while (node != nullptr) {
            FreeNode* const next = node->next;
            node->next = slab->local_free;
            slab->local_free = node;
            node = next;
        }
        h->remote_drains.fetch_add(1U, std::memory_order_relaxed);
    }

    void AdoptOrphansLocked(u32 owner_id, usize cls) noexcept {
        ThreadCache& cache = h->threads[owner_id - 1U];
        SlabHeader* slab = h->orphan_head[cls];
        if (slab == nullptr) {
            return;
        }
        h->orphan_head[cls] = nullptr;
        while (slab != nullptr) {
            SlabHeader* const next = slab->orphan_next;
            slab->owner_thread.store(owner_id, std::memory_order_release);
            slab->in_orphan = 0U;
            slab->orphan_next = nullptr;
            slab->local_next = cache.partial[cls];
            cache.partial[cls] = slab;
            slab = next;
        }
    }

    void BuddyListRemove(u32 page_index) noexcept {
        PageInfo& page = h->pages[page_index];
        if (page.prev != kNoPage) {
            h->pages[page.prev].next = page.next;
        } else {
            h->buddy_head[page.order] = page.next;
        }
        if (page.next != kNoPage) {
            h->pages[page.next].prev = page.prev;
        }
        page.next = kNoPage;
        page.prev = kNoPage;
    }

    void BuddyListPush(u32 order, u32 page_index) noexcept {
        PageInfo& page = h->pages[page_index];
        page.order = static_cast<u8>(order);
        page.in_use = 0U;
        page.prev = kNoPage;
        page.next = h->buddy_head[order];
        if (h->buddy_head[order] != kNoPage) {
            h->pages[h->buddy_head[order]].prev = page_index;
        }
        h->buddy_head[order] = page_index;
    }

    void BuddyInit(u32 page_count) noexcept {
        for (u32 order = 0U; order < kMaxBuddyOrder; ++order) {
            h->buddy_head[order] = kNoPage;
        }
        for (u32 i = 0U; i < page_count; ++i) {
            PageInfo& page = h->pages[i];
            page.slab_index = kNoSlab;
            page.next = kNoPage;
            page.prev = kNoPage;
            page.order = 0U;
            page.in_use = 0U;
        }
        u32 cursor = 0U;
        u32 remaining = page_count;
        while (remaining > 0U) {
            const u32 order = FloorLog2(remaining);
            BuddyListPush(order, cursor);
            const u32 span = 1U << order;
            cursor += span;
            remaining -= span;
        }
    }

    u32 BuddyAlloc(u32 wanted_order) noexcept {
        u32 order = wanted_order;
        while (order < kMaxBuddyOrder && h->buddy_head[order] == kNoPage) {
            ++order;
        }
        if (order >= kMaxBuddyOrder || h->buddy_head[order] == kNoPage) {
            return kNoPage;
        }
        u32 block = h->buddy_head[order];
        BuddyListRemove(block);
        while (order > wanted_order) {
            --order;
            const u32 buddy = block + (1U << order);
            BuddyListPush(order, buddy);
        }
        PageInfo& page = h->pages[block];
        page.order = static_cast<u8>(wanted_order);
        page.in_use = 1U;
        const u64 block_bytes =
            static_cast<u64>(1U << wanted_order) * kPageSize;
        h->free_bytes.fetch_sub(block_bytes, std::memory_order_relaxed);
        return block;
    }

    void BuddyFree(u32 block, u32 order) noexcept {
        u32 current = block;
        u32 current_order = order;
        while (current_order < h->max_order) {
            const u32 buddy = current ^ (1U << current_order);
            const u32 span = 1U << (current_order + 1U);
            if (buddy + span > h->num_data_pages) {
                break;
            }
            const PageInfo& buddy_page = h->pages[buddy];
            if (buddy_page.in_use != 0U ||
                buddy_page.order != static_cast<u8>(current_order) ||
                buddy_page.slab_index != kNoSlab) {
                break;
            }
            BuddyListRemove(buddy);
            current &= buddy;
            ++current_order;
            h->buddy_merges.fetch_add(1U, std::memory_order_relaxed);
        }
        BuddyListPush(current_order, current);
        // Coalescing only reorganizes already-free memory; the number of free
        // bytes grows by exactly the released block, regardless of merges.
        const u64 block_bytes =
            static_cast<u64>(1U << order) * kPageSize;
        h->free_bytes.fetch_add(block_bytes, std::memory_order_relaxed);
    }

    SlabHeader* AcquireSlabLocked(u32 owner_id, usize cls) noexcept {
        const u32 order = static_cast<u32>(h->class_order[cls]);
        const u32 first_page = BuddyAlloc(order);
        if (first_page == kNoPage) {
            return nullptr;
        }
        u32 slab_index = h->free_slab_head;
        if (slab_index == kNoSlab) {
            BuddyFree(first_page, order);
            return nullptr;
        }
        SlabHeader* const slab = &h->slabs[slab_index];
        h->free_slab_head = slab->pool_next;

        const u16 num_pages = static_cast<u16>(1U << order);
        const usize stride = StrideForClass(cls);
        const usize capacity =
            (static_cast<usize>(num_pages) * kPageSize) / stride;
        assert(capacity <= kBitmapBits);
        u8* const base = h->data_base + static_cast<usize>(first_page) * kPageSize;

        slab->remote_top.store(0U, std::memory_order_relaxed);
        slab->local_free = nullptr;
        slab->local_next = nullptr;
        slab->orphan_next = nullptr;
        slab->live.store(0U, std::memory_order_relaxed);
        slab->base = base;
        slab->first_page = first_page;
        slab->pool_next = kNoSlab;
        slab->owner_thread.store(owner_id, std::memory_order_release);
        slab->num_pages = num_pages;
        slab->num_objects = static_cast<u16>(capacity);
        slab->size_class = static_cast<u8>(cls);
        slab->in_orphan = 0U;
        slab->reserved[0] = 0U;
        slab->reserved[1] = 0U;
        for (usize word = 0U; word < kBitmapWords; ++word) {
            slab->bitmap[word].store(0U, std::memory_order_relaxed);
        }

        for (u32 page = first_page; page < first_page + static_cast<u32>(num_pages);
             ++page) {
            PageInfo& page_info = h->pages[page];
            page_info.slab_index = slab_index;
            page_info.in_use = 1U;
        }

        // Carve the slab into an intrusive free chain in reverse so that the
        // first handed-out object sits at the slab base.
        FreeNode* previous = nullptr;
        for (usize slot = capacity; slot > 0U; --slot) {
            FreeNode* const node =
                reinterpret_cast<FreeNode*>(base + (slot - 1U) * stride);
            node->next = previous;
            previous = node;
        }
        slab->local_free = previous;

        const u64 reserved_bytes =
            static_cast<u64>(num_pages) * kPageSize;
        h->bytes_reserved.fetch_add(reserved_bytes, std::memory_order_relaxed);
        h->live_slabs.fetch_add(1U, std::memory_order_relaxed);
        h->slab_refills.fetch_add(1U, std::memory_order_relaxed);
        return slab;
    }

    void ReturnSlabLocked(SlabHeader* slab) noexcept {
        const u32 slab_index =
            static_cast<u32>(static_cast<usize>(slab - h->slabs));
        const u32 first_page = slab->first_page;
        const u32 order = FloorLog2(static_cast<u32>(slab->num_pages));
        const u32 span = static_cast<u32>(slab->num_pages);
        // Only the head page participates in the buddy free lists. Interior
        // pages keep slab_index cleared but are marked in-use so they can
        // never be mistaken for a free buddy during coalescing.
        for (u32 page = first_page; page < first_page + span; ++page) {
            h->pages[page].slab_index = kNoSlab;
            h->pages[page].in_use = 1U;
        }
        h->pages[first_page].in_use = 0U;
        h->pages[first_page].order = static_cast<u8>(order);
        const u64 reserved_bytes =
            static_cast<u64>(slab->num_pages) * kPageSize;
        h->bytes_reserved.fetch_sub(reserved_bytes, std::memory_order_relaxed);
        h->live_slabs.fetch_sub(1U, std::memory_order_relaxed);
        h->slab_returns.fetch_add(1U, std::memory_order_relaxed);

        slab->owner_thread.store(kNoOwner, std::memory_order_release);
        slab->local_free = nullptr;
        slab->local_next = nullptr;
        slab->orphan_next = nullptr;
        slab->in_orphan = 0U;
        slab->pool_next = h->free_slab_head;
        h->free_slab_head = slab_index;

        BuddyFree(first_page, order);
    }

    // Obtain a slab with at least one free object for (owner, cls).
    // Returns nullptr when both the central pool and the arena are exhausted.
    SlabHeader* RefillLocal(u32 owner_id, usize cls) noexcept {
        ThreadCache& cache = h->threads[owner_id - 1U];
        h->central.Lock();
        AdoptOrphansLocked(owner_id, cls);

        SlabHeader* head = cache.partial[cls];
        SlabHeader* kept = nullptr;
        while (head != nullptr) {
            SlabHeader* const next = head->local_next;
            DrainRemote(head);
            if (head->local_free != nullptr) {
                head->local_next = kept;
                kept = head;
            } else if (h->debug_checks == 0U &&
                       head->live.load(std::memory_order_acquire) == 0U) {
                // Release builds reclaim empty slabs eagerly; debug builds
                // retain them so a later double free stays detectable.
                ReturnSlabLocked(head);
            } else {
                // Fully allocated: retain at the list tail for later drains.
                head->local_next = kept;
                kept = head;
            }
            head = next;
        }
        cache.partial[cls] = kept;

        SlabHeader* slab = cache.partial[cls];
        if (slab == nullptr || slab->local_free == nullptr) {
            slab = AcquireSlabLocked(owner_id, cls);
            if (slab != nullptr) {
                slab->local_next = cache.partial[cls];
                cache.partial[cls] = slab;
            }
        }
        h->central.Unlock();
        return slab;
    }

    void* AllocateFromSlab(SlabHeader* slab) noexcept {
        FreeNode* const node = slab->local_free;
        slab->local_free = node->next;
        slab->live.fetch_add(1U, std::memory_order_acq_rel);
        if (h->debug_checks != 0U) {
            const u8* base = static_cast<u8*>(slab->base);
            const usize stride =
                StrideForClass(static_cast<usize>(slab->size_class));
            const uptr offset =
                static_cast<uptr>(reinterpret_cast<u8*>(node) - base);
            const usize slot = offset / stride;
            const usize word = slot / 64U;
            const u64 bit = 1ULL << (slot % 64U);
            slab->bitmap[word].fetch_or(bit, std::memory_order_acq_rel);
        }
        return node;
    }

    void* AllocateBytes(usize bytes) noexcept {
        if (bytes == 0U || bytes > kMaxClassSize) {
            if (bytes > kMaxClassSize) {
                h->failed_allocations.fetch_add(1U, std::memory_order_relaxed);
            }
            return nullptr;
        }
        const usize cls = ClassForSize(bytes);
        const u32 owner_id = AttachThread();
        if (owner_id == kNoOwner) {
            h->failed_allocations.fetch_add(1U, std::memory_order_relaxed);
            return nullptr;
        }
        ThreadCache& cache = h->threads[owner_id - 1U];

        // Bulk-reclaim any remote-freed objects first (atomic exchange per
        // slab). Any slab that receives remotely freed nodes is moved to the
        // head of the per-class list, so those slots are reused before fresh
        // slab capacity is touched.
        SlabHeader** drain_link = &cache.partial[cls];
        while (*drain_link != nullptr) {
            SlabHeader* const drain = *drain_link;
            const uptr before =
                drain->remote_top.load(std::memory_order_acquire);
            if (before != 0U) {
                DrainRemote(drain);
                if (drain_link != &cache.partial[cls]) {
                    *drain_link = drain->local_next;
                    drain->local_next = cache.partial[cls];
                    cache.partial[cls] = drain;
                    continue;
                }
            }
            drain_link = &drain->local_next;
        }

        SlabHeader* slab = cache.partial[cls];
        while (slab != nullptr) {
            if (slab->local_free != nullptr) {
                void* const ptr = AllocateFromSlab(slab);
                h->bytes_allocated.fetch_add(bytes, std::memory_order_relaxed);
                h->bytes_in_use.fetch_add(kClassSizes[cls],
                                          std::memory_order_relaxed);
                h->live_objects.fetch_add(1U, std::memory_order_relaxed);
                h->total_allocations.fetch_add(1U, std::memory_order_relaxed);
                return ptr;
            }
            slab = slab->local_next;
        }

        slab = RefillLocal(owner_id, cls);
        if (slab == nullptr || slab->local_free == nullptr) {
            h->failed_allocations.fetch_add(1U, std::memory_order_relaxed);
            return nullptr;
        }
        void* const ptr = AllocateFromSlab(slab);
        h->bytes_allocated.fetch_add(bytes, std::memory_order_relaxed);
        h->bytes_in_use.fetch_add(kClassSizes[cls], std::memory_order_relaxed);
        h->live_objects.fetch_add(1U, std::memory_order_relaxed);
        h->total_allocations.fetch_add(1U, std::memory_order_relaxed);
        return ptr;
    }

    void PushRemote(SlabHeader* slab, FreeNode* node) noexcept {
        uptr packed = slab->remote_top.load(std::memory_order_acquire);
        uptr desired = 0U;
        do {
            const uptr old_tag = packed & static_cast<uptr>(kTagMask);
            const uptr new_tag = (old_tag + 1U) & static_cast<uptr>(kTagMask);
            node->next =
                reinterpret_cast<FreeNode*>(packed & ~static_cast<uptr>(kTagMask));
            desired = reinterpret_cast<uptr>(node) | new_tag;
        } while (!slab->remote_top.compare_exchange_weak(
            packed, desired, std::memory_order_acq_rel,
            std::memory_order_acquire));
        h->remote_frees.fetch_add(1U, std::memory_order_relaxed);
    }

    FreeResult FreePointer(void* ptr) noexcept {
        if (ptr == nullptr) {
            return FreeResult::kNullPointer;
        }
        const uptr address = reinterpret_cast<uptr>(ptr);
        const uptr begin = reinterpret_cast<uptr>(h->data_base);
        const uptr end = reinterpret_cast<uptr>(h->data_end);
        if (address < begin || address >= end) {
            h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
            return FreeResult::kOutOfArena;
        }
        if ((address & (kMinClassSize - 1U)) != 0U) {
            h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
            return FreeResult::kMisaligned;
        }
        const u32 page_index =
            static_cast<u32>((address - begin) / kPageSize);
        const u32 slab_index = h->pages[page_index].slab_index;
        if (slab_index == kNoSlab) {
            h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
            return FreeResult::kNoOwningSlab;
        }

        SlabHeader* const slab = &h->slabs[slab_index];
        const usize cls = static_cast<usize>(slab->size_class);
        const usize object_size = kClassSizes[cls];
        const usize stride = StrideForClass(cls);
        const u8* const base = static_cast<u8*>(slab->base);
        const uptr offset =
            static_cast<uptr>(reinterpret_cast<u8*>(ptr) - base);
        if ((offset % stride) != 0U) {
            h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
            return FreeResult::kNotObjectStart;
        }
        const usize slot = offset / stride;
        if (slot >= static_cast<usize>(slab->num_objects)) {
            h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
            return FreeResult::kNotObjectStart;
        }

        if (h->debug_checks != 0U) {
            const usize word = slot / 64U;
            const u64 bit = 1ULL << (slot % 64U);
            const u64 before =
                slab->bitmap[word].fetch_and(~bit, std::memory_order_acq_rel);
            if ((before & bit) == 0U) {
                // Restore the marker so the corruption remains observable.
                slab->bitmap[word].fetch_or(bit, std::memory_order_acq_rel);
                h->double_frees_detected.fetch_add(1U,
                                                    std::memory_order_relaxed);
                h->rejected_frees.fetch_add(1U, std::memory_order_relaxed);
                return FreeResult::kDoubleFree;
            }
        }

        const u32 live_after =
            slab->live.fetch_sub(1U, std::memory_order_acq_rel) - 1U;
        h->bytes_in_use.fetch_sub(object_size, std::memory_order_relaxed);
        h->live_objects.fetch_sub(1U, std::memory_order_relaxed);
        h->total_frees.fetch_add(1U, std::memory_order_relaxed);

        FreeNode* const node = static_cast<FreeNode*>(ptr);
        const u32 owner_id =
            (t_tls.impl_raw == this) ? t_tls.owner_id : kNoOwner;

        if (slab->owner_thread.load(std::memory_order_acquire) != owner_id ||
            owner_id == kNoOwner) {
            PushRemote(slab, node);
            return FreeResult::kOk;
        }

        node->next = slab->local_free;
        slab->local_free = node;

        if (live_after == 0U) {
            DrainRemote(slab);
            if (slab->live.load(std::memory_order_acquire) != 0U) {
                return FreeResult::kOk;
            }
            // In debug builds, keep fully-idle slabs (and their page table
            // entries) alive so a later double free is still recognizable;
            // release builds return them to the central pool immediately.
            if (h->debug_checks != 0U) {
                return FreeResult::kOk;
            }
            ThreadCache& cache = h->threads[owner_id - 1U];
            h->central.Lock();
            SlabHeader** link = &cache.partial[cls];
            while (*link != slab) {
                link = &((*link)->local_next);
            }
            *link = slab->local_next;
            ReturnSlabLocked(slab);
            h->central.Unlock();
        }
        return FreeResult::kOk;
    }

    void ReclaimForThread() noexcept {
        const u32 owner_id =
            (t_tls.impl_raw == this) ? t_tls.owner_id : kNoOwner;
        if (owner_id == kNoOwner) {
            return;
        }
        ThreadCache& cache = h->threads[owner_id - 1U];
        for (usize cls = 0U; cls < kNumClasses; ++cls) {
            SlabHeader* slab = cache.partial[cls];
            while (slab != nullptr) {
                DrainRemote(slab);
                slab = slab->local_next;
            }
        }
    }

    void ReleaseIdleForThread() noexcept {
        const u32 owner_id =
            (t_tls.impl_raw == this) ? t_tls.owner_id : kNoOwner;
        if (owner_id == kNoOwner) {
            return;
        }
        ThreadCache& cache = h->threads[owner_id - 1U];
        h->central.Lock();
        for (usize cls = 0U; cls < kNumClasses; ++cls) {
            SlabHeader** link = &cache.partial[cls];
            while (*link != nullptr) {
                SlabHeader* const slab = *link;
                DrainRemote(slab);
                if (slab->live.load(std::memory_order_acquire) == 0U) {
                    *link = slab->local_next;
                    ReturnSlabLocked(slab);
                } else {
                    link = &slab->local_next;
                }
            }
        }
        h->central.Unlock();
    }

    AllocatorStats SnapshotStats() const noexcept {
        AllocatorStats stats;
        stats.arena_bytes = arena_size;
        stats.metadata_bytes =
            static_cast<usize>(h->data_base - static_cast<u8*>(arena_base));
        stats.data_bytes =
            static_cast<usize>(h->data_end - h->data_base);
        stats.bytes_free =
            static_cast<usize>(h->free_bytes.load(std::memory_order_relaxed));
        stats.bytes_reserved =
            static_cast<usize>(h->bytes_reserved.load(std::memory_order_relaxed));
        stats.bytes_allocated =
            static_cast<usize>(h->bytes_allocated.load(std::memory_order_relaxed));
        stats.bytes_in_use =
            static_cast<usize>(h->bytes_in_use.load(std::memory_order_relaxed));
        stats.live_objects =
            static_cast<usize>(h->live_objects.load(std::memory_order_relaxed));
        stats.live_slabs =
            static_cast<usize>(h->live_slabs.load(std::memory_order_relaxed));
        stats.total_allocations =
            static_cast<usize>(h->total_allocations.load(std::memory_order_relaxed));
        stats.total_frees =
            static_cast<usize>(h->total_frees.load(std::memory_order_relaxed));
        stats.remote_frees =
            static_cast<usize>(h->remote_frees.load(std::memory_order_relaxed));
        stats.remote_drains =
            static_cast<usize>(h->remote_drains.load(std::memory_order_relaxed));
        stats.slab_refills =
            static_cast<usize>(h->slab_refills.load(std::memory_order_relaxed));
        stats.slab_returns =
            static_cast<usize>(h->slab_returns.load(std::memory_order_relaxed));
        stats.buddy_merges =
            static_cast<usize>(h->buddy_merges.load(std::memory_order_relaxed));
        stats.failed_allocations =
            static_cast<usize>(h->failed_allocations.load(std::memory_order_relaxed));
        stats.rejected_frees =
            static_cast<usize>(h->rejected_frees.load(std::memory_order_relaxed));
        stats.double_frees_detected = static_cast<usize>(
            h->double_frees_detected.load(std::memory_order_relaxed));
        return stats;
    }
};

TlsState::~TlsState() {
    if (impl_raw != nullptr) {
        DetailDetachTls(impl_raw, owner_id);
        impl_raw = nullptr;
        owner_id = kNoOwner;
    }
}

void DetailDetachTls(void* impl_raw, unsigned int owner_id) noexcept {
    static_cast<Allocator::Impl*>(impl_raw)->DetachThread(owner_id);
}

Allocator::Allocator(void* base, usize size, const AllocatorConfig& config)
    : impl_(nullptr) {
    if (base == nullptr) {
        throw std::invalid_argument("slab_alloc: arena base must not be null");
    }
    if ((reinterpret_cast<uptr>(base) & (kPageSize - 1U)) != 0U) {
        throw std::invalid_argument("slab_alloc: arena base must be page aligned");
    }
    if (size == 0U || (size & (kPageSize - 1U)) != 0U) {
        throw std::invalid_argument(
            "slab_alloc: arena size must be a positive page multiple");
    }

    auto* const impl = new Impl();
    impl->arena_base = base;
    impl->arena_size = size;

    u8* const arena = static_cast<u8*>(base);
    const u32 max_threads = config.max_threads == 0U ? kDefaultMaxThreads
                                                      : config.max_threads;

    // Fixed point: metadata size depends on the data page count, which in
    // turn depends on the metadata size.
    u32 data_pages = static_cast<u32>(size / kPageSize);
    usize metadata_bytes = 0U;
    for (int iteration = 0; iteration < 8; ++iteration) {
        metadata_bytes = Impl::MetadataBytes(data_pages, max_threads);
        const usize remaining =
            size - RoundUp(metadata_bytes, kPageSize);
        const u32 new_data_pages = static_cast<u32>(remaining / kPageSize);
        if (new_data_pages == data_pages) {
            break;
        }
        data_pages = new_data_pages;
    }
    metadata_bytes = Impl::MetadataBytes(data_pages, max_threads);
    const usize metadata_paged = RoundUp(metadata_bytes, kPageSize);
    if (metadata_paged >= size || data_pages == 0U) {
        delete impl;
        throw std::bad_alloc();
    }

    u8* cursor = arena;
    GlobalHeader* const header = new (cursor) GlobalHeader();
    cursor += RoundUp(sizeof(GlobalHeader), kCacheLine);

    PageInfo* const pages = reinterpret_cast<PageInfo*>(cursor);
    cursor += RoundUp(static_cast<usize>(data_pages) * sizeof(PageInfo),
                      kCacheLine);
    SlabHeader* const slabs = reinterpret_cast<SlabHeader*>(cursor);
    cursor += RoundUp(static_cast<usize>(data_pages) * sizeof(SlabHeader),
                      kCacheLine);
    ThreadCache* const threads = reinterpret_cast<ThreadCache*>(cursor);

    u8* const data_base = arena + metadata_paged;
    const usize data_bytes = static_cast<usize>(data_pages) * kPageSize;
    u8* const data_end = data_base + data_bytes;

    for (u32 i = 0U; i < max_threads; ++i) {
        new (&threads[i]) ThreadCache();
    }

    header->magic = kArenaMagic;
    header->data_base = data_base;
    header->data_end = data_end;
    header->num_data_pages = data_pages;
    header->max_order = FloorLog2(data_pages);
    header->slab_capacity = data_pages;
    header->max_threads = max_threads;
    header->debug_checks = config.debug_checks ? 1U : 0U;
    header->pages = pages;
    header->slabs = slabs;
    header->threads = threads;

    for (usize cls = 0U; cls < kNumClasses; ++cls) {
        header->orphan_head[cls] = nullptr;
        usize wanted_pages = RoundUpPow2(
            (kClassSizes[cls] * 8U + kPageSize - 1U) / kPageSize);
        if (wanted_pages == 0U) {
            wanted_pages = 1U;
        }
        if (wanted_pages > kMaxSlabPages) {
            wanted_pages = kMaxSlabPages;
        }
        header->class_order[cls] =
            static_cast<u8>(FloorLog2(static_cast<u32>(wanted_pages)));
    }

    for (u32 i = 0U; i < data_pages; ++i) {
        SlabHeader& slab = slabs[i];
        slab.pool_next = (i + 1U < data_pages) ? (i + 1U) : kNoSlab;
    }
    header->free_slab_head = 0U;

    impl->h = header;
    header->free_bytes.store(static_cast<u64>(data_bytes),
                             std::memory_order_relaxed);
    impl->BuddyInit(data_pages);
    impl_ = impl;
}

Allocator::~Allocator() {
    if (t_tls.impl_raw == impl_) {
        impl_->DetachThread(t_tls.owner_id);
    }
    delete impl_;
}

void* Allocator::Allocate(usize bytes) noexcept {
    return impl_->AllocateBytes(bytes);
}

void* Allocator::Callocate(usize count, usize element_size) noexcept {
    if (element_size != 0U && count > (static_cast<usize>(-1) / element_size)) {
        impl_->h->failed_allocations.fetch_add(1U, std::memory_order_relaxed);
        return nullptr;
    }
    void* const ptr = impl_->AllocateBytes(count * element_size);
    if (ptr != nullptr) {
        std::memset(ptr, 0, count * element_size);
    }
    return ptr;
}

FreeResult Allocator::Free(void* ptr) noexcept {
    return impl_->FreePointer(ptr);
}

void Allocator::ReclaimRemoteFrees() noexcept {
    impl_->ReclaimForThread();
}

void Allocator::ReleaseIdleSlabs() noexcept {
    impl_->ReleaseIdleForThread();
}

AllocatorStats Allocator::GetStats() const noexcept {
    return impl_->SnapshotStats();
}

usize Allocator::NumSizeClasses() noexcept { return kNumClasses; }

usize Allocator::SizeClassBytes(usize class_index) noexcept {
    if (class_index >= kNumClasses) {
        return 0U;
    }
    return kClassSizes[class_index];
}

}  // namespace slab_alloc
