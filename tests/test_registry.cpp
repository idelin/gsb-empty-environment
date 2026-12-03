#include "mini_test.hpp"

#include "rdma_guard/memory_registry.hpp"

#include <limits>

using namespace rdma_guard;

namespace {

MrDescriptor makeMr(uint64_t base, uint64_t size, uint32_t access,
                    uint32_t rkey = 0) {
    MrDescriptor descriptor;
    descriptor.base_address = base;
    descriptor.length = size;
    descriptor.access = access;
    descriptor.protection_domain = 7;
    descriptor.rkey = rkey;
    return descriptor;
}

}  // namespace

TEST_CASE("register regions with auto and explicit R_Key") {
    MemoryRegistry registry;

    uint32_t auto_rkey = registry.add(makeMr(0x1000, 0x10000, kAccessRemoteWrite));
    CHECK_NE(auto_rkey, 0u);
    CHECK_EQ(registry.size(), 1u);

    const MemoryRegion* region = registry.findByRkey(auto_rkey);
    CHECK_TRUE(region != nullptr);
    CHECK_EQ(region->base_address, 0x1000ull);
    CHECK_EQ(region->length, 0x10000ull);
    CHECK_EQ(region->protection_domain, 7u);

    uint32_t explicit_rkey =
        registry.add(makeMr(0x2000, 0x4000, kAccessRemoteRead, 0xCAFE0001u));
    CHECK_EQ(explicit_rkey, 0xCAFE0001u);
    CHECK_TRUE(registry.findByRkey(0xCAFE0001u) != nullptr);

    // Duplicate explicit R_Key is rejected.
    CHECK_EQ(registry.add(makeMr(0x3000, 0x1000, kAccessNone, 0xCAFE0001u)), 0u);
    // Zero-length and address-space-overflow descriptors are rejected.
    CHECK_EQ(registry.add(makeMr(0x1000, 0, kAccessRemoteWrite)), 0u);
    CHECK_EQ(registry.add(makeMr(std::numeric_limits<uint64_t>::max() - 8,
                                 64, kAccessRemoteWrite)),
             0u);
    // Unknown R_Key lookup.
    CHECK_TRUE(registry.findByRkey(0x12345678u) == nullptr);
}

TEST_CASE("QP binding allowlist is maintained per R_Key") {
    MemoryRegistry registry;
    uint32_t rkey = registry.add(makeMr(0x10000, 0x10000, kAccessRemoteAll));
    const MemoryRegion* region = registry.findByRkey(rkey);

    CHECK_TRUE(!registry.isBoundToQp(*region, 100));
    CHECK_TRUE(registry.bindQp(rkey, 100));
    region = registry.findByRkey(rkey);  // refresh pointer after mutation
    CHECK_TRUE(registry.isBoundToQp(*region, 100));
    CHECK_TRUE(!registry.isBoundToQp(*region, 200));

    // Invalid QP numbers and unknown keys are rejected.
    CHECK_TRUE(!registry.bindQp(rkey, 0));
    CHECK_TRUE(!registry.bindQp(rkey, 0x1000000u));
    CHECK_TRUE(!registry.bindQp(0xDEADBEEFu, 100));

    CHECK_TRUE(registry.unbindQp(rkey, 100));
    region = registry.findByRkey(rkey);
    CHECK_TRUE(!registry.isBoundToQp(*region, 100));
    CHECK_TRUE(!registry.unbindQp(rkey, 100));

    CHECK_TRUE(registry.remove(rkey));
    CHECK_TRUE(registry.findByRkey(rkey) == nullptr);
    CHECK_TRUE(!registry.remove(rkey));
}

TEST_CASE("range check accepts contained and boundary transfers") {
    MemoryRegistry registry;
    uint32_t rkey = registry.add(makeMr(0x10000, 0x10000, kAccessRemoteAll));
    const MemoryRegion& region = *registry.findByRkey(rkey);
    uint64_t offset = 0;

    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x10000, 0, offset)),
             static_cast<int>(Reason::Ok));
    CHECK_EQ(offset, 0ull);

    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x10000, 64, offset)),
             static_cast<int>(Reason::Ok));
    CHECK_EQ(offset, 0ull);

    // Exact end boundary: last byte is base + size - 1.
    CHECK_EQ(static_cast<int>(registry.checkRange(region, 0x1FFC0, 0x40, offset)),
             static_cast<int>(Reason::Ok));
    CHECK_EQ(offset, 0xFFC0ull);

    // Zero-length at the exclusive end address is accepted.
    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x20000, 0, offset)),
             static_cast<int>(Reason::Ok));
}

TEST_CASE("range check rejects out-of-bounds and overflow transfers") {
    MemoryRegistry registry;
    uint32_t rkey = registry.add(makeMr(0x10000, 0x10000, kAccessRemoteAll));
    const MemoryRegion& region = *registry.findByRkey(rkey);
    uint64_t offset = 0;

    // Starts before the region.
    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x0FFFF, 16, offset)),
             static_cast<int>(Reason::RangeOutOfBounds));

    // End exceeds the region (off-by-one past the end).
    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x1FFFE, 4, offset)),
             static_cast<int>(Reason::RangeOutOfBounds));

    // Length itself larger than the whole region.
    CHECK_EQ(static_cast<int>(
                 registry.checkRange(region, 0x10000, 0x10001, offset)),
             static_cast<int>(Reason::RangeOutOfBounds));

    // 64-bit wrap in va + length.
    CHECK_EQ(static_cast<int>(registry.checkRange(
                                  region, std::numeric_limits<uint64_t>::max(),
                                  16, offset)),
             static_cast<int>(Reason::AddressOverflow));
}

TEST_CASE("descriptor bindings are applied at registration") {
    MrDescriptor descriptor = makeMr(0x40000, 0x2000, kAccessRemoteWrite);
    descriptor.bind_qps = {11, 22, 33};
    MemoryRegistry registry;
    uint32_t rkey = registry.add(descriptor);
    const MemoryRegion* region = registry.findByRkey(rkey);
    CHECK_TRUE(registry.isBoundToQp(*region, 11));
    CHECK_TRUE(registry.isBoundToQp(*region, 22));
    CHECK_TRUE(registry.isBoundToQp(*region, 33));
    CHECK_TRUE(!registry.isBoundToQp(*region, 44));

    std::vector<MemoryRegion> snapshot = registry.snapshot();
    CHECK_EQ(snapshot.size(), 1u);
    CHECK_EQ(snapshot[0].bound_qps.size(), 3u);
}
