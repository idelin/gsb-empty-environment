#include "buddy_allocator.hpp"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s (%s:%d)\n", expression, file, line);
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

using buddy::BuddyAllocator;
using buddy::FreeBlock;
using buddy::Page;
using buddy::ReservedRange;

bool sameSnapshot(const std::vector<FreeBlock>& lhs,
                  const std::vector<FreeBlock>& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (size_t i = 0; i < lhs.size(); ++i) {
        if (lhs[i].pfn != rhs[i].pfn || lhs[i].order != rhs[i].order) {
            return false;
        }
    }
    return true;
}

void expectSnapshot(const BuddyAllocator& allocator,
                    const std::vector<FreeBlock>& expected,
                    const char* name) {
    CHECK(sameSnapshot(allocator.FreeSnapshot(), expected));
    uint64_t bytes = 0U;
    for (const FreeBlock& block : expected) {
        bytes += BuddyAllocator::blockSize(block.order);
    }
    CHECK(allocator.FreePages() == bytes);
    if (!sameSnapshot(allocator.FreeSnapshot(), expected)) {
        std::fprintf(stderr, "  snapshot mismatch in %s\n", name);
    }
}

// Test 1: non-power-of-two capacity decomposes into maximal aligned blocks.
void testNonPowerOfTwoInit() {
    auto maybe_allocator = BuddyAllocator::Create(10U);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;

    CHECK(allocator.TotalPages() == 10U);
    CHECK(allocator.MaxOrder() == 3U);
    CHECK(allocator.FreePages() == 10U);
    CHECK(allocator.ReservedPages() == 0U);
    expectSnapshot(allocator,
                   std::vector<FreeBlock>{
                           FreeBlock{0U, static_cast<uint8_t>(3)},
                           FreeBlock{8U, static_cast<uint8_t>(1)}},
                   "testNonPowerOfTwoInit");

    // Invalid constructions are rejected instead of corrupting state.
    CHECK(!BuddyAllocator::Create(0U).has_value());
    CHECK(!BuddyAllocator::Create(5U,
                                  std::vector<ReservedRange>{
                                          ReservedRange{2U, 6U}})
                   .has_value());
    CHECK(BuddyAllocator::Create(5U,
                                 std::vector<ReservedRange>{
                                         ReservedRange{2U, 5U}})
                  .has_value());
}

// Test 2: several reserved holes are excluded and never merged across.
void testReservedHoles() {
    std::vector<ReservedRange> holes{
            ReservedRange{3U, 5U},
            ReservedRange{11U, 13U},
            ReservedRange{12U, 14U},  // overlaps the previous hole
    };
    auto maybe_allocator = BuddyAllocator::Create(18U, holes);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;

    CHECK(allocator.ReservedPages() == 5U);
    CHECK(allocator.FreePages() == 13U);
    for (uint64_t pfn = 0U; pfn < allocator.TotalPages(); ++pfn) {
        bool reserved = (pfn >= 3U && pfn < 5U) || (pfn >= 11U && pfn < 14U);
        CHECK(allocator.IsReserved(pfn) == reserved);
    }

    // Legal gaps: [0,3), [5,11), [14,18). Coalescing stops at the largest
    // naturally aligned buddy blocks; the 6-page gap cannot become one block.
    std::vector<FreeBlock> expected{
            FreeBlock{0U, static_cast<uint8_t>(1)},   // [0,2)
            FreeBlock{2U, static_cast<uint8_t>(0)},   // [2,3)
            FreeBlock{5U, static_cast<uint8_t>(0)},   // [5,6)
            FreeBlock{6U, static_cast<uint8_t>(1)},   // [6,8)
            FreeBlock{8U, static_cast<uint8_t>(1)},   // [8,10)
            FreeBlock{10U, static_cast<uint8_t>(0)},  // [10,11)
            FreeBlock{14U, static_cast<uint8_t>(1)},  // [14,16)
            FreeBlock{16U, static_cast<uint8_t>(1)},  // [16,18)
    };
    expectSnapshot(allocator, expected, "testReservedHoles");

    // Rejecting a reserved page must leave the lists untouched.
    CHECK(!allocator.Free(3U, 0U));
    CHECK(sameSnapshot(allocator.FreeSnapshot(), expected));
}

// Test 3: recursive split pushes right halves onto lower-order lists.
void testSplitAndFreeValidation() {
    auto maybe_allocator = BuddyAllocator::Create(16U);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;

    auto pfn = allocator.Alloc(0U);
    CHECK(pfn.has_value() && *pfn == 0U);
    CHECK(allocator.FreeListCount(0U) == 1U);
    CHECK(allocator.FreeListCount(1U) == 1U);
    CHECK(allocator.FreeListCount(2U) == 1U);
    CHECK(allocator.FreeListCount(3U) == 1U);  // pfn 8
    CHECK(allocator.FreeListCount(4U) == 0U);
    CHECK(allocator.FreePages() == 15U);

    // Double free, bad alignment, out of range and tail-page free all fail.
    CHECK(!allocator.Free(1U, 0U));
    CHECK(!allocator.Free(16U, 0U));
    CHECK(!allocator.Free(2U, 1U));
    CHECK(allocator.Free(0U, 0U));
    CHECK(!allocator.Free(0U, 0U));

    auto restored = BuddyAllocator::Create(16U);
    CHECK(restored.has_value());
    CHECK(sameSnapshot(allocator.FreeSnapshot(), restored->FreeSnapshot()));
    CHECK(allocator.FreePages() == 16U);
}

// Test 4: AllocExact returns tail power-of-two chunks immediately.
void testAllocExact() {
    auto maybe_allocator = BuddyAllocator::Create(10U);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;
    auto initial = allocator.FreeSnapshot();

    auto first = allocator.AllocExact(3U);
    CHECK(first.has_value() && *first == 0U);
    CHECK(allocator.AllocatedPages() == 3U);
    CHECK(allocator.FreePages() == 7U);

    auto second = allocator.AllocExact(3U);
    CHECK(second.has_value() && *second == 4U);
    CHECK(allocator.AllocatedPages() == 6U);

    // Exact allocations cannot be released with the power-of-two API.
    CHECK(!allocator.Free(*first, 2U));
    CHECK(allocator.FreeExact(*first, 3U));
    CHECK(allocator.FreeExact(*second, 3U));
    CHECK(!allocator.FreeExact(*first, 3U));  // double free rejected
    CHECK(allocator.AllocatedPages() == 0U);
    CHECK(sameSnapshot(allocator.FreeSnapshot(), initial));

    // Zero and oversized requests fail cleanly.
    CHECK(!allocator.AllocExact(0U).has_value());
    CHECK(!allocator.AllocExact(11U).has_value());
}

// Test 5: aligned reservations honor alignment without touching holes.
void testAllocAligned() {
    std::vector<ReservedRange> holes{ReservedRange{4U, 8U}};
    auto maybe_allocator = BuddyAllocator::Create(16U, holes);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;
    auto initial = allocator.FreeSnapshot();

    auto aligned = allocator.AllocAligned(3U, 8U);
    CHECK(aligned.has_value());
    CHECK((*aligned % 8U) == 0U);
    CHECK(*aligned == 8U);
    for (uint64_t pfn = *aligned; pfn < *aligned + 3U; ++pfn) {
        CHECK(!allocator.IsReserved(pfn));
    }
    CHECK(!allocator.AllocAligned(1U, 0U).has_value());
    CHECK(!allocator.AllocAligned(1U, 3U).has_value());  // not power of two
    CHECK(allocator.FreeExact(*aligned, 3U));
    CHECK(sameSnapshot(allocator.FreeSnapshot(), initial));
}

// Test 6: buddies on either side of a hole must never coalesce.
void testNoMergeAcrossHole() {
    std::vector<ReservedRange> holes{ReservedRange{4U, 8U}};
    auto maybe_allocator = BuddyAllocator::Create(16U, holes);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;
    auto initial = allocator.FreeSnapshot();

    auto left = allocator.Alloc(2U);
    auto right = allocator.Alloc(2U);
    CHECK(left.has_value() && *left == 0U);
    CHECK(right.has_value() && *right == 8U);

    // pfn 0 and pfn 8 are XOR buddies at order 3, but the reserved hole
    // blocks every cross-hole coalesce.
    CHECK(allocator.Free(*left, 2U));
    CHECK(allocator.Free(*right, 2U));
    CHECK(sameSnapshot(allocator.FreeSnapshot(), initial));
}

// Test 7: external (caller-provided) metadata storage, no heap dependency.
void testExternalStorage() {
    constexpr uint64_t kTotal = 20U;
    std::vector<Page> pages(static_cast<size_t>(kTotal));
    std::vector<uint64_t> lists(static_cast<size_t>(buddy::MAX_ORDER) + 1U);
    ReservedRange holes[] = {ReservedRange{2U, 4U}, ReservedRange{9U, 10U}};

    BuddyAllocator allocator;
    CHECK(allocator.InitExternal(kTotal, holes, 2U, pages.data(),
                                 lists.data()));
    auto owned = BuddyAllocator::Create(kTotal,
                                        std::vector<ReservedRange>{
                                                holes[0], holes[1]});
    CHECK(owned.has_value());
    CHECK(sameSnapshot(allocator.FreeSnapshot(), owned->FreeSnapshot()));
    CHECK(allocator.ReservedPages() == owned->ReservedPages());

    BuddyAllocator moved(std::move(*owned));
    CHECK(sameSnapshot(moved.FreeSnapshot(), allocator.FreeSnapshot()));

    CHECK(!allocator.InitExternal(kTotal, nullptr, 0U, nullptr, lists.data()));
}

// Test 8b: MAX_ORDER cap, oversized requests and fully-reserved ranges.
void testOrderCapAndEdges() {
    // 256 pages exceed the largest representable block when capped; the
    // allocator must still initialize and split into MAX_ORDER chunks.
    constexpr uint64_t kLarge = 256U;
    auto large = BuddyAllocator::Create(kLarge);
    CHECK(large.has_value());
    CHECK(large->MaxOrder() <= buddy::MAX_ORDER);
    CHECK(large->FreePages() == kLarge);
    CHECK(large->AllocExact(kLarge + 1U) == std::nullopt);
    uint8_t impossible =
            static_cast<uint8_t>(large->MaxOrder() + 1U);
    CHECK(large->Alloc(impossible) == std::nullopt);

    // A whole-range reservation leaves zero free pages and no list heads.
    auto full = BuddyAllocator::Create(8U,
                                       std::vector<ReservedRange>{
                                               ReservedRange{0U, 8U}});
    CHECK(full.has_value());
    CHECK(full->ReservedPages() == 8U);
    CHECK(full->FreePages() == 0U);
    CHECK(full->FreeSnapshot().empty());
    CHECK(full->Alloc(0U) == std::nullopt);

    // Empty reserved list is tolerated; touching the end boundary is safe.
    auto plain = BuddyAllocator::Create(7U);
    CHECK(plain.has_value());
    CHECK(plain->Free(7U, 0U) == false);
    CHECK(plain->Free(0U, 3U) == false);  // block would run past the end

    // Capacity larger than one maximum-order block still serves allocations
    // and restores the exact initial layout after release.
    auto capped = BuddyAllocator::Create(300U);
    CHECK(capped.has_value());
    auto capped_initial = capped->FreeSnapshot();
    std::vector<std::pair<uint64_t, uint8_t>> held;
    while (true) {
        auto block = capped->Alloc(0U);
        if (!block.has_value()) {
            break;
        }
        held.emplace_back(*block, static_cast<uint8_t>(0U));
    }
    CHECK(capped->FreePages() == 0U);
    for (const auto& block : held) {
        CHECK(capped->Free(block.first, block.second));
    }
    CHECK(capped->AllocatedPages() == 0U);
    CHECK(sameSnapshot(capped->FreeSnapshot(), capped_initial));
}

// Test 8: high-intensity randomized traffic with full conservation checks.
void testRandomStress() {
    constexpr uint64_t kTotal = 4096U;
    std::vector<ReservedRange> holes{
            ReservedRange{17U, 41U},
            ReservedRange{1000U, 1030U},
            ReservedRange{3000U, 3007U},
    };
    auto maybe_allocator = BuddyAllocator::Create(kTotal, holes);
    CHECK(maybe_allocator.has_value());
    BuddyAllocator& allocator = *maybe_allocator;
    auto initial = allocator.FreeSnapshot();

    std::mt19937_64 rng(0x4d473ee8e2ULL);
    std::vector<uint8_t> occupied(static_cast<size_t>(kTotal), 0U);

    struct Slot {
        uint64_t pfn = 0U;
        uint64_t size = 0U;
        bool exact = false;
        bool used = false;
    };
    std::vector<Slot> slots(128U);

    auto touches_hole = [&](uint64_t pfn, uint64_t size) {
        for (uint64_t p = pfn; p < pfn + size; ++p) {
            if (allocator.IsReserved(p)) {
                return true;
            }
        }
        return false;
    };

    for (int round = 0; round < 60; ++round) {
        for (int iteration = 0; iteration < 20000; ++iteration) {
            int action = static_cast<int>(rng() % 4U);
            if (action < 2) {  // allocate
                size_t index = 0U;
                while (index < slots.size() && slots[index].used) {
                    ++index;
                }
                if (index == slots.size()) {
                    continue;
                }
                int kind = static_cast<int>(rng() % 3U);
                std::optional<uint64_t> pfn;
                uint64_t size = 0U;
                bool exact = kind != 0;
                if (kind == 0) {
                    uint8_t order =
                            static_cast<uint8_t>(rng() % 6U);  // up to 32
                    pfn = allocator.Alloc(order);
                    size = BuddyAllocator::blockSize(order);
                } else if (kind == 1) {
                    size = 1U + (rng() % 40U);
                    pfn = allocator.AllocExact(size);
                } else {
                    size = 1U + (rng() % 24U);
                    uint64_t alignment =
                            uint64_t{1} << (rng() % 5U);  // 1..16
                    pfn = allocator.AllocAligned(size, alignment);
                    if (pfn.has_value()) {
                        CHECK((*pfn % alignment) == 0U);
                    }
                }
                if (pfn.has_value()) {
                    CHECK(!touches_hole(*pfn, size));
                    for (uint64_t p = *pfn; p < *pfn + size; ++p) {
                        CHECK(occupied[static_cast<size_t>(p)] == 0U);
                        occupied[static_cast<size_t>(p)] = 1U;
                    }
                    slots[index] = Slot{*pfn, size, exact, true};
                }
            } else {  // release a live slot
                std::vector<size_t> live;
                for (size_t i = 0; i < slots.size(); ++i) {
                    if (slots[i].used) {
                        live.push_back(i);
                    }
                }
                if (live.empty()) {
                    continue;
                }
                size_t index = live[static_cast<size_t>(
                        rng() % static_cast<uint64_t>(live.size()))];
                Slot& slot = slots[index];
                bool ok = slot.exact
                                  ? allocator.FreeExact(slot.pfn, slot.size)
                                  : allocator.Free(
                                            slot.pfn,
                                            BuddyAllocator::ceilLog2(
                                                    slot.size));
                CHECK(ok);
                for (uint64_t p = slot.pfn; p < slot.pfn + slot.size; ++p) {
                    CHECK(occupied[static_cast<size_t>(p)] == 1U);
                    occupied[static_cast<size_t>(p)] = 0U;
                }
                slot.used = false;
            }
        }

        // Every round ends with all slots released: space must return fully.
        for (Slot& slot : slots) {
            if (slot.used) {
                bool ok = slot.exact
                                  ? allocator.FreeExact(slot.pfn, slot.size)
                                  : allocator.Free(
                                            slot.pfn,
                                            BuddyAllocator::ceilLog2(
                                                    slot.size));
                CHECK(ok);
                slot.used = false;
            }
        }
        std::fill(occupied.begin(), occupied.end(), uint8_t{0U});
        CHECK(allocator.AllocatedPages() == 0U);
        CHECK(allocator.FreePages() == kTotal - allocator.ReservedPages());
        CHECK(sameSnapshot(allocator.FreeSnapshot(), initial));
    }
}

}  // namespace

int main() {
    testNonPowerOfTwoInit();
    testReservedHoles();
    testSplitAndFreeValidation();
    testAllocExact();
    testAllocAligned();
    testNoMergeAcrossHole();
    testExternalStorage();
    testOrderCapAndEdges();
    testRandomStress();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        return EXIT_FAILURE;
    }
    std::printf("All buddy allocator tests passed.\n");
    return EXIT_SUCCESS;
}
