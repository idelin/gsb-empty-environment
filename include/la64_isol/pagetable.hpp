#pragma once

#include "memory.hpp"
#include "pte.hpp"

namespace la64iso {

enum class MapStatus {
    Ok = 0,
    BadArgument,
    BadAlignment,
    OutOfTableMemory,
    TableConflict,
    FrameOverlap,
};

inline const char* mapStatusName(MapStatus status) {
    switch (status) {
        case MapStatus::Ok: return "OK";
        case MapStatus::BadArgument: return "bad page shift/argument";
        case MapStatus::BadAlignment: return "frame/VA not aligned to page size";
        case MapStatus::OutOfTableMemory: return "page-table pool exhausted";
        case MapStatus::TableConflict: return "huge leaf and table pointer clash";
        case MapStatus::FrameOverlap: return "physical frame range overlaps";
    }
    return "unknown map status";
}

struct WalkOutcome {
    bool ok = false;
    FaultKind fault = FaultKind::Ok;
    int ecode = 0;
    u64 faultVa = 0;
    u64 pteAddr = 0;
    PteAttrs attrs{};
    unsigned leafShift = PAGE_SHIFT_4K;
    u64 frameBase = 0;
};

// Four-level LoongArch page table (PGD/PUD/PMD/PTE), 9 indices per level
// over VA bits [47:12]:
//   PGD index = VA[47:39], PUD = VA[38:30],
//   PMD index = VA[29:21], PTE = VA[20:12].
// A leaf reached at the PTE level is a 4KiB page; a valid entry with the
// shared G/H bit set at PMD level is a 2MiB huge leaf; at PUD level a 1GiB
// huge leaf (the level determines hugeness, per the LA64 PTW model).
class PageTable {
public:
    static constexpr unsigned LEVELS = 4;
    static constexpr unsigned INDEX_BITS = 9;
    static constexpr unsigned LEVEL_SHIFTS[LEVELS] = {39, 30, 21, 12};

    PageTable(Memory& memory, BumpAllocator& allocator)
        : memory_(memory), allocator_(allocator), root_(allocator.allocPage()) {}

    u64 root() const { return root_; }
    Memory& memory() { return memory_; }
    const Memory& memory() const { return memory_; }

    static u64 indexAt(u64 va, unsigned level) {
        return (va >> LEVEL_SHIFTS[level]) & ((1ULL << INDEX_BITS) - 1);
    }

    // Install a mapping. `attrs.pageShift` selects the leaf level and the
    // frame alignment requirement (12/21/30). Intermediate table pages are
    // allocated from the supplied bump allocator as needed.
    MapStatus map(u64 va, u64 frame, const PteAttrs& attrs) {
        unsigned shift = attrs.pageShift;
        if (shift != PAGE_SHIFT_4K && shift != PAGE_SHIFT_2M && shift != PAGE_SHIFT_1G) {
            return MapStatus::BadArgument;
        }
        u64 pageSize = u64(1) << shift;
        if ((frame & (pageSize - 1)) != 0) return MapStatus::BadAlignment;
        if (root_ == 0) return MapStatus::OutOfTableMemory;

        unsigned leafLevel = (shift == PAGE_SHIFT_4K) ? 3 : (shift == PAGE_SHIFT_2M ? 2 : 1);
        u64 table = root_;

        for (unsigned level = 0; level < leafLevel; ++level) {
            u64 pteAddr = table + indexAt(va, level) * 8;
            u64 word = memory_.readU64(pteAddr);
            if ((word & PTE_V) == 0) {
                u64 nextTable = allocator_.allocPage();
                if (nextTable == 0) return MapStatus::OutOfTableMemory;
                memory_.writeU64(pteAddr, PTE_V | (nextTable & PTE_PPN_MASK));
                table = nextTable;
            } else {
                // A populated slot at an intermediate level must be a table
                // pointer; the shared G/H bit marks a huge leaf instead.
                if ((word & PTE_G) != 0) return MapStatus::TableConflict;
                table = word & PTE_PPN_MASK;
                if (table == 0 || table + PAGE_SIZE_4K > memory_.size()) {
                    return MapStatus::TableConflict;
                }
            }
        }

        u64 leafAddr = table + indexAt(va, leafLevel) * 8;
        PteAttrs leaf = attrs;
        leaf.frame = frame;
        leaf.pageShift = shift;
        leaf.huge = (shift > PAGE_SHIFT_4K);
        memory_.writeU64(leafAddr, encodePte(leaf));
        return MapStatus::Ok;
    }

    // Walk the table for `va`. Permission adjudication is intentionally left
    // to the engine so the same decoded entry can be re-checked on TLB hits.
    WalkOutcome walk(u64 va, AccessKind access) const {
        WalkOutcome out;
        out.faultVa = va;
        u64 table = root_;

        for (unsigned level = 0; level < LEVELS; ++level) {
            u64 pteAddr = table + indexAt(va, level) * 8;
            out.pteAddr = pteAddr;
            if (pteAddr + 8 > memory_.size()) {
                out.fault = FaultKind::TableWalkBad;
                return out;
            }
            u64 word = memory_.readU64(pteAddr);

            if ((word & PTE_V) == 0) {
                out.fault = (access == AccessKind::Load) ? FaultKind::Pil
                            : (access == AccessKind::Store) ? FaultKind::PIS
                            : FaultKind::PIF;
                out.ecode = architecturalEcode(out.fault);
                return out;
            }

            if (level == 1 || level == 2) {
                unsigned shift = (level == 2) ? PAGE_SHIFT_2M : PAGE_SHIFT_1G;
                if ((word & PTE_H) != 0) {
                    DecodedPte decoded = decodePte(word, shift);
                    u64 base = decoded.frame4k & ~((u64(1) << shift) - 1);
                    out.ok = true;
                    out.leafShift = shift;
                    out.frameBase = base;
                    out.attrs = decodedAttrs(decoded, shift, base);
                    return out;
                }
            }

            if (level == 3) {
                DecodedPte decoded = decodePte(word, PAGE_SHIFT_4K);
                out.ok = true;
                out.leafShift = PAGE_SHIFT_4K;
                out.frameBase = decoded.frame4k;
                out.attrs = decodedAttrs(decoded, PAGE_SHIFT_4K, decoded.frame4k);
                return out;
            }

            // Intermediate table pointer.
            table = word & PTE_PPN_MASK;
            if (table == 0 || table + PAGE_SIZE_4K > memory_.size()) {
                out.fault = FaultKind::TableWalkBad;
                return out;
            }
        }
        return out;
    }

private:
    static PteAttrs decodedAttrs(const DecodedPte& d, unsigned shift, u64 frame) {
        PteAttrs attrs;
        attrs.valid = d.valid;
        attrs.dirty = d.dirty;
        attrs.plv = d.plv;
        attrs.mat = d.mat;
        attrs.global = d.global;
        attrs.nr = d.nr;
        attrs.nx = d.nx;
        attrs.rplv = d.rplv;
        attrs.huge = d.huge;
        attrs.pageShift = shift;
        attrs.frame = frame;
        return attrs;
    }

    Memory& memory_;
    BumpAllocator& allocator_;
    u64 root_;
};

}  // namespace la64iso
