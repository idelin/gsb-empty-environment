#pragma once

#include <array>

#include "pte.hpp"

namespace la64iso {

struct TlbEntry {
    bool valid = false;
    u8 gid = 0;            // 8-bit LVZ guest tag
    u16 asid = 0;          // 10-bit address-space tag
    u64 vaBase = 0;        // virtual base aligned to pageShift
    unsigned pageShift = PAGE_SHIFT_4K;
    u64 frameBase = 0;     // aligned physical frame base
    PteAttrs attrs{};      // decoded PTE attributes (re-checked on hit)
    u64 stamp = 0;         // LRU timestamp
};

// Fully-associative tagged TLB model (MTLB-like, multiple page sizes).
// Matching rules:
//   * GID is ALWAYS compared: entries of another guest can never alias.
//   * ASID is compared unless the cached PTE has G=1 (global), matching the
//     architectural global-bit semantics within the same GID.
//   * The virtual region must match the entry page size.
class Tlb {
public:
    static constexpr usize CAPACITY = 64;

    TlbEntry* lookup(u8 gid, u16 asid, u64 va) {
        TlbEntry* match = nullptr;
        for (TlbEntry& entry : entries_) {
            if (!entry.valid) continue;
            u64 mask = (u64(1) << entry.pageShift) - 1;
            if ((va & ~mask) != entry.vaBase) continue;

            if (entry.gid != gid) {
                ++gidRejects_;
                continue;  // Never return another GID's translation.
            }
            if (!entry.attrs.global && entry.asid != asid) {
                ++asidRejects_;
                continue;
            }
            match = &entry;
            break;
        }
        if (match != nullptr) {
            ++hits_;
            match->stamp = ++clock_;
        } else {
            ++misses_;
        }
        return match;
    }

    void insert(u8 gid, u16 asid, u64 vaBase, unsigned pageShift,
                u64 frameBase, const PteAttrs& attrs) {
        for (TlbEntry& entry : entries_) {
            if (entry.valid && entry.gid == gid && entry.asid == asid &&
                entry.vaBase == vaBase && entry.pageShift == pageShift) {
                entry.frameBase = frameBase;
                entry.attrs = attrs;
                entry.stamp = ++clock_;
                return;
            }
        }

        TlbEntry* slot = nullptr;
        for (TlbEntry& entry : entries_) {
            if (!entry.valid) {
                slot = &entry;
                break;
            }
        }
        if (slot == nullptr) {
            u64 oldest = U64_MAX_VALUE;
            for (TlbEntry& entry : entries_) {
                if (entry.stamp < oldest) {
                    oldest = entry.stamp;
                    slot = &entry;
                }
            }
            ++evictions_;
        }

        slot->valid = true;
        slot->gid = gid;
        slot->asid = asid;
        slot->vaBase = vaBase;
        slot->pageShift = pageShift;
        slot->frameBase = frameBase;
        slot->attrs = attrs;
        slot->stamp = ++clock_;
    }

    void flushAll() {
        for (TlbEntry& entry : entries_) entry.valid = false;
    }

    void invalidateGid(u8 gid) {
        for (TlbEntry& entry : entries_) {
            if (entry.valid && entry.gid == gid) entry.valid = false;
        }
    }

    void invalidateAsid(u8 gid, u16 asid) {
        for (TlbEntry& entry : entries_) {
            if (entry.valid && entry.gid == gid && entry.asid == asid) {
                entry.valid = false;
            }
        }
    }

    void invalidateVirtualAddress(u8 gid, u64 va) {
        for (TlbEntry& entry : entries_) {
            if (!entry.valid || entry.gid != gid) continue;
            u64 mask = (u64(1) << entry.pageShift) - 1;
            if ((va & ~mask) == entry.vaBase) entry.valid = false;
        }
    }

    u64 hits() const { return hits_; }
    u64 misses() const { return misses_; }
    u64 gidMismatchRejects() const { return gidRejects_; }
    u64 asidMismatchRejects() const { return asidRejects_; }
    u64 evictions() const { return evictions_; }

    const std::array<TlbEntry, CAPACITY>& entries() const { return entries_; }

private:
    std::array<TlbEntry, CAPACITY> entries_{};
    u64 clock_ = 0;
    u64 hits_ = 0;
    u64 misses_ = 0;
    u64 gidRejects_ = 0;
    u64 asidRejects_ = 0;
    u64 evictions_ = 0;
};

}  // namespace la64iso
