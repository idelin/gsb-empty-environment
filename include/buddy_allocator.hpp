#ifndef BUDDY_ALLOCATOR_HPP
#define BUDDY_ALLOCATOR_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace buddy {

inline constexpr uint8_t MAX_ORDER = 63;
inline constexpr uint64_t INVALID_PFN = UINT64_MAX;

// Per-page metadata. A block is described solely by its head page; tail pages
// stay inert (no flags). Free blocks additionally live in an intrusive list.
struct Page {
    uint64_t prev = INVALID_PFN;
    uint64_t next = INVALID_PFN;
    uint8_t order = 0;
    uint8_t flags = 0;
};

// Half-open physical range [begin, end) that must never be handed out.
struct ReservedRange {
    uint64_t begin = 0;
    uint64_t end = 0;
};

struct FreeBlock {
    uint64_t pfn = 0;
    uint8_t order = 0;
};

class BuddyAllocator {
public:
    static inline constexpr uint8_t FLAG_FREE = 1;
    static inline constexpr uint8_t FLAG_RESERVED = 2;
    // Head of an allocation whose size is not a power of two (AllocExact /
    // AllocAligned); it must be released with FreeExact.
    static inline constexpr uint8_t FLAG_EXACT = 4;

    BuddyAllocator() = default;
    ~BuddyAllocator() = default;

    BuddyAllocator(const BuddyAllocator&) = delete;
    BuddyAllocator& operator=(const BuddyAllocator&) = delete;

    BuddyAllocator(BuddyAllocator&& other) noexcept { moveFrom(other); }
    BuddyAllocator& operator=(BuddyAllocator&& other) noexcept {
        if (this != &other) {
            moveFrom(other);
        }
        return *this;
    }

    // Owned-storage initialization; metadata is allocated internally.
    bool Init(uint64_t total_pages,
              const ReservedRange* ranges = nullptr,
              size_t range_count = 0) {
        if (!validateInputs(total_pages, ranges, range_count)) {
            return false;
        }
        owned_pages_.resize(static_cast<size_t>(total_pages));
        owned_lists_.resize(static_cast<size_t>(MAX_ORDER) + 1U);
        owns_storage_ = true;
        return initImpl(total_pages, ranges, range_count,
                        owned_pages_.data(), owned_lists_.data());
    }

    bool Init(uint64_t total_pages, const std::vector<ReservedRange>& ranges) {
        return Init(total_pages, ranges.data(), ranges.size());
    }

    // Embedded mode: caller provides `pages` (total_pages entries) and
    // `free_lists` (MAX_ORDER + 1 entries). No heap allocation is performed.
    bool InitExternal(uint64_t total_pages,
                      const ReservedRange* ranges,
                      size_t range_count,
                      Page* pages,
                      uint64_t* free_lists) {
        if (pages == nullptr || free_lists == nullptr ||
            !validateInputs(total_pages, ranges, range_count)) {
            return false;
        }
        owns_storage_ = false;
        return initImpl(total_pages, ranges, range_count, pages, free_lists);
    }

    static std::optional<BuddyAllocator> Create(
            uint64_t total_pages,
            const ReservedRange* ranges = nullptr,
            size_t range_count = 0) {
        BuddyAllocator allocator;
        if (!allocator.Init(total_pages, ranges, range_count)) {
            return std::nullopt;
        }
        return allocator;
    }

    static std::optional<BuddyAllocator> Create(
            uint64_t total_pages,
            const std::vector<ReservedRange>& ranges) {
        return Create(total_pages, ranges.data(), ranges.size());
    }

    static uint64_t blockSize(uint8_t order) noexcept {
        return uint64_t{1} << order;
    }

    // Smallest order whose block can hold num_pages; returns 64 if too large.
    static uint8_t ceilLog2(uint64_t num_pages) noexcept {
        if (num_pages <= 1U) {
            return 0;
        }
        if (num_pages > (uint64_t{1} << MAX_ORDER)) {
            return static_cast<uint8_t>(MAX_ORDER + 1U);
        }
        uint8_t order = 0;
        uint64_t size = 1;
        while (size < num_pages) {
            size <<= 1U;
            order = static_cast<uint8_t>(order + 1U);
        }
        return order;
    }

    static uint8_t floorLog2(uint64_t value) noexcept {
        uint8_t order = 0;
        while (value > 1U) {
            value >>= 1U;
            order = static_cast<uint8_t>(order + 1U);
        }
        return order;
    }

    // Allocate a naturally aligned block of 2^order contiguous pages.
    // Splits higher-order blocks recursively, pushing the right halves back.
    std::optional<uint64_t> Alloc(uint8_t order) {
        if (order > max_order_) {
            return std::nullopt;
        }
        uint8_t found = order;
        while (found <= max_order_ && free_list_[found] == INVALID_PFN) {
            found = static_cast<uint8_t>(found + 1U);
        }
        if (found > max_order_) {
            return std::nullopt;
        }

        uint64_t pfn = listPop(found);
        clearFlag(pfn, FLAG_FREE);
        free_pages_ -= blockSize(found);

        uint8_t current = found;
        while (current > order) {
            current = static_cast<uint8_t>(current - 1U);
            uint64_t right = pfn + blockSize(current);
            pages_[right].order = current;
            pages_[right].flags = FLAG_FREE;
            pages_[right].prev = INVALID_PFN;
            pages_[right].next = INVALID_PFN;
            listPush(current, right);
            free_pages_ += blockSize(current);
        }
        pages_[pfn].order = order;
        return pfn;
    }

    // Allocate exactly num_pages contiguous pages: take the smallest covering
    // power-of-two block and return every tail power-of-two chunk immediately.
    std::optional<uint64_t> AllocExact(uint64_t num_pages) {
        if (num_pages == 0U) {
            return std::nullopt;
        }
        uint8_t order = ceilLog2(num_pages);
        if (order > max_order_) {
            return std::nullopt;
        }
        std::optional<uint64_t> pfn = Alloc(order);
        if (!pfn.has_value()) {
            return std::nullopt;
        }
        setFlag(*pfn, FLAG_EXACT);
        uint64_t tail_begin = *pfn + num_pages;
        uint64_t tail_end = *pfn + blockSize(order);
        releaseRange(tail_begin, tail_end);
        return *pfn;
    }

    // Allocate num_pages contiguous pages whose start pfn is a multiple of
    // alignment (alignment must be a non-zero power of two).
    std::optional<uint64_t> AllocAligned(uint64_t num_pages,
                                         uint64_t alignment) {
        if (num_pages == 0U || alignment == 0U ||
            (alignment & (alignment - 1U)) != 0U) {
            return std::nullopt;
        }
        uint8_t order = ceilLog2(num_pages);
        if (order > max_order_) {
            return std::nullopt;
        }
        uint64_t align_mask = alignment - 1U;

        for (uint8_t scan = order; scan <= max_order_;
             scan = static_cast<uint8_t>(scan + 1U)) {
            // A block smaller than the requested alignment cannot contain a
            // window starting at an aligned boundary.
            if (blockSize(scan) < alignment) {
                if (scan == max_order_) {
                    break;
                }
                continue;
            }
            uint64_t cursor = free_list_[scan];
            while (cursor != INVALID_PFN) {
                uint64_t block_end = cursor + blockSize(scan);
                uint64_t aligned = (cursor + align_mask) & ~align_mask;
                if (aligned >= block_end) {
                    cursor = pages_[cursor].next;
                    continue;
                }
                // The candidate window must fit inside the block and stay
                // clear of reserved pages embedded in it (including the
                // portions returned on either side of the window).
                if (aligned + num_pages <= block_end &&
                    !rangeTouchesReserved(cursor, block_end)) {
                    listRemove(cursor);
                    clearFlag(cursor, FLAG_FREE);
                    free_pages_ -= blockSize(scan);
                    setFlag(aligned, FLAG_EXACT);
                    releaseRange(cursor, aligned);
                    releaseRange(aligned + num_pages, block_end);
                    return aligned;
                }
                cursor = pages_[cursor].next;
                if (scan == max_order_) {
                    break;
                }
            }
        }
        return std::nullopt;
    }

    // Release a power-of-two allocation previously returned by Alloc.
    // Rejects double frees, misaligned / out-of-range / reserved / tail pfns
    // and exact allocations (which require FreeExact).
    bool Free(uint64_t pfn, uint8_t order) {
        if (!isFreeableHead(pfn, order)) {
            return false;
        }
        if (hasFlag(pfn, FLAG_EXACT)) {
            return false;
        }
        freeChunk(pfn, order);
        return true;
    }

    // Release an exact allocation previously returned by AllocExact /
    // AllocAligned, decomposing it back into maximal power-of-two chunks.
    bool FreeExact(uint64_t pfn, uint64_t num_pages) {
        if (num_pages == 0U || pfn >= total_pages_ ||
            num_pages > total_pages_ - pfn) {
            return false;
        }
        if (!hasFlag(pfn, FLAG_EXACT) || hasFlag(pfn, FLAG_FREE) ||
            hasFlag(pfn, FLAG_RESERVED)) {
            return false;
        }
        clearFlag(pfn, FLAG_EXACT);
        releaseRange(pfn, pfn + num_pages);
        return true;
    }

    uint64_t TotalPages() const noexcept { return total_pages_; }
    uint64_t FreePages() const noexcept { return free_pages_; }
    uint64_t ReservedPages() const noexcept { return reserved_pages_; }
    uint64_t AllocatedPages() const noexcept {
        return total_pages_ - reserved_pages_ - free_pages_;
    }
    uint8_t MaxOrder() const noexcept { return max_order_; }

    bool IsReserved(uint64_t pfn) const noexcept {
        return pfn < total_pages_ && hasFlag(pfn, FLAG_RESERVED);
    }

    bool IsFreeHead(uint64_t pfn) const noexcept {
        return pfn < total_pages_ && hasFlag(pfn, FLAG_FREE);
    }

    uint64_t FreeListCount(uint8_t order) const noexcept {
        if (order > max_order_) {
            return 0U;
        }
        uint64_t count = 0U;
        uint64_t cursor = free_list_[order];
        while (cursor != INVALID_PFN) {
            ++count;
            cursor = pages_[cursor].next;
        }
        return count;
    }

    std::vector<FreeBlock> FreeSnapshot() const {
        std::vector<FreeBlock> snapshot;
        for (uint8_t order = 0; order <= max_order_;
             order = static_cast<uint8_t>(order + 1U)) {
            uint64_t cursor = free_list_[order];
            while (cursor != INVALID_PFN) {
                snapshot.push_back(FreeBlock{cursor, order});
                cursor = pages_[cursor].next;
            }
        }
        std::sort(snapshot.begin(), snapshot.end(),
                  [](const FreeBlock& lhs, const FreeBlock& rhs) noexcept {
                      return lhs.pfn < rhs.pfn;
                  });
        return snapshot;
    }

private:
    bool validateInputs(uint64_t total_pages,
                        const ReservedRange* ranges,
                        size_t range_count) const {
        if (total_pages == 0U) {
            return false;
        }
        for (size_t i = 0; i < range_count; ++i) {
            const ReservedRange& range = ranges[i];
            if (range.begin > range.end || range.end > total_pages) {
                return false;
            }
        }
        return true;
    }

    bool initImpl(uint64_t total_pages,
                  const ReservedRange* ranges,
                  size_t range_count,
                  Page* pages,
                  uint64_t* free_lists) {
        total_pages_ = total_pages;
        pages_ = pages;
        free_list_ = free_lists;
        max_order_ = floorLog2(total_pages);
        if (max_order_ > MAX_ORDER) {
            max_order_ = MAX_ORDER;
        }
        free_pages_ = 0U;
        reserved_pages_ = 0U;

        for (uint64_t i = 0; i < total_pages; ++i) {
            pages_[i] = Page{};
        }
        for (uint8_t order = 0; order <= MAX_ORDER;
             order = static_cast<uint8_t>(order + 1U)) {
            free_list_[order] = INVALID_PFN;
        }

        std::vector<ReservedRange> merged;
        if (range_count != 0U) {
            merged.assign(ranges, ranges + range_count);
            std::sort(merged.begin(), merged.end(),
                      [](const ReservedRange& lhs,
                         const ReservedRange& rhs) noexcept {
                          return lhs.begin < rhs.begin;
                      });
            size_t write = 0U;
            for (size_t read = 1U; read < merged.size(); ++read) {
                if (merged[read].begin <= merged[write].end) {
                    merged[write].end =
                            std::max(merged[write].end, merged[read].end);
                } else {
                    ++write;
                    merged[write] = merged[read];
                }
            }
            merged.resize(write + 1U);
        }

        for (const ReservedRange& range : merged) {
            for (uint64_t pfn = range.begin; pfn < range.end; ++pfn) {
                setFlag(pfn, FLAG_RESERVED);
                ++reserved_pages_;
            }
        }

        // Walk the legal gaps between reserved holes and decompose each gap
        // into the largest aligned power-of-two chunks. freeChunk merges them
        // further, so the final layout is the maximal possible buddy blocks.
        uint64_t cursor = 0U;
        for (const ReservedRange& range : merged) {
            releaseRange(cursor, range.begin);
            cursor = range.end;
        }
        releaseRange(cursor, total_pages);
        return true;
    }

    // Greedy maximal-aligned power-of-two decomposition of [begin, end);
    // every produced chunk is handed to the buddy machinery (which merges it
    // with any free buddy as far as possible).
    void releaseRange(uint64_t begin, uint64_t end) {
        uint64_t cursor = begin;
        while (cursor < end) {
            uint8_t order = max_order_;
            uint64_t remaining = end - cursor;
            while (order > 0U &&
                   ((cursor & (blockSize(order) - 1U)) != 0U ||
                    blockSize(order) > remaining)) {
                order = static_cast<uint8_t>(order - 1U);
            }
            freeChunk(cursor, order);
            cursor += blockSize(order);
        }
    }

    // Insert a freshly released chunk and cascade-merge with free buddies.
    // The buddy must be a free head of the same order; reserved pages never
    // carry FLAG_FREE, so merges can never cross a reserved hole.
    void freeChunk(uint64_t pfn, uint8_t order) {
        uint8_t current = order;
        uint64_t head = pfn;
        while (current < max_order_) {
            uint64_t buddy = head ^ blockSize(current);
            if (buddy >= total_pages_ || !hasFlag(buddy, FLAG_FREE) ||
                pages_[buddy].order != current ||
                hasFlag(buddy, FLAG_RESERVED)) {
                break;
            }
            listRemove(buddy);
            clearFlag(buddy, FLAG_FREE);
            free_pages_ -= blockSize(current);
            head = std::min(head, buddy);
            current = static_cast<uint8_t>(current + 1U);
        }
        pages_[head].order = current;
        pages_[head].flags = FLAG_FREE;
        pages_[head].prev = INVALID_PFN;
        pages_[head].next = INVALID_PFN;
        listPush(current, head);
        free_pages_ += blockSize(current);
    }

    bool isFreeableHead(uint64_t pfn, uint8_t order) const noexcept {
        if (order > max_order_ || pfn >= total_pages_ ||
            (pfn & (blockSize(order) - 1U)) != 0U) {
            return false;
        }
        if (hasFlag(pfn, FLAG_FREE) || hasFlag(pfn, FLAG_RESERVED)) {
            return false;
        }
        if (pfn + blockSize(order) > total_pages_) {
            return false;
        }
        return true;
    }

    bool rangeTouchesReserved(uint64_t begin, uint64_t end) const noexcept {
        for (uint64_t pfn = begin; pfn < end; ++pfn) {
            if (hasFlag(pfn, FLAG_RESERVED)) {
                return true;
            }
        }
        return false;
    }

    // Intrusive doubly linked list helpers (head insertion / removal).
    void listPush(uint8_t order, uint64_t pfn) {
        uint64_t old_head = free_list_[order];
        pages_[pfn].prev = INVALID_PFN;
        pages_[pfn].next = old_head;
        if (old_head != INVALID_PFN) {
            pages_[old_head].prev = pfn;
        }
        free_list_[order] = pfn;
    }

    void listRemove(uint64_t pfn) {
        uint8_t order = pages_[pfn].order;
        uint64_t prev = pages_[pfn].prev;
        uint64_t next = pages_[pfn].next;
        if (prev != INVALID_PFN) {
            pages_[prev].next = next;
        } else {
            free_list_[order] = next;
        }
        if (next != INVALID_PFN) {
            pages_[next].prev = prev;
        }
        pages_[pfn].prev = INVALID_PFN;
        pages_[pfn].next = INVALID_PFN;
    }

    uint64_t listPop(uint8_t order) {
        uint64_t pfn = free_list_[order];
        listRemove(pfn);
        return pfn;
    }

    bool hasFlag(uint64_t pfn, uint8_t flag) const noexcept {
        return (pages_[pfn].flags & flag) != 0U;
    }

    void setFlag(uint64_t pfn, uint8_t flag) {
        pages_[pfn].flags =
                static_cast<uint8_t>(pages_[pfn].flags | flag);
    }

    void clearFlag(uint64_t pfn, uint8_t flag) {
        pages_[pfn].flags =
                static_cast<uint8_t>(pages_[pfn].flags &
                                     static_cast<uint8_t>(~flag));
    }

    void moveFrom(BuddyAllocator& other) noexcept {
        owned_pages_ = std::move(other.owned_pages_);
        owned_lists_ = std::move(other.owned_lists_);
        total_pages_ = other.total_pages_;
        max_order_ = other.max_order_;
        free_pages_ = other.free_pages_;
        reserved_pages_ = other.reserved_pages_;
        owns_storage_ = other.owns_storage_;
        if (owns_storage_) {
            pages_ = owned_pages_.data();
            free_list_ = owned_lists_.data();
        } else {
            pages_ = other.pages_;
            free_list_ = other.free_list_;
        }
        other.pages_ = nullptr;
        other.free_list_ = nullptr;
        other.total_pages_ = 0U;
        other.free_pages_ = 0U;
        other.reserved_pages_ = 0U;
        other.max_order_ = 0U;
        other.owns_storage_ = false;
    }

    Page* pages_ = nullptr;
    uint64_t* free_list_ = nullptr;
    std::vector<Page> owned_pages_;
    std::vector<uint64_t> owned_lists_;
    uint64_t total_pages_ = 0U;
    uint64_t free_pages_ = 0U;
    uint64_t reserved_pages_ = 0U;
    uint8_t max_order_ = 0U;
    bool owns_storage_ = false;
};

}  // namespace buddy

#endif  // BUDDY_ALLOCATOR_HPP
