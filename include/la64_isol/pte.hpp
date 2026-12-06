#pragma once

#include "types.hpp"

namespace la64iso {

// LA64 TLBELO / in-memory PTE bit layout (LoongArch Reference Manual Vol.1,
// "TLB Entry Low-order Bits in LA64" / "Table entry format for huge pages"):
//
//   bit 0      V     valid
//   bit 1      D     dirty / writable
//   bits 3:2   PLV   privilege level (0..3)
//   bits 5:4   MAT   memory access type
//   bit 6      G     global (4K leaf) -- the same bit is the H (huge) marker
//                     when the entry is a huge-page leaf at PMD/PUD level
//   bits 47:12 PPN   physical page number (PALEN=48 -> 36 bits)
//   bit 61     NR    no read (LA64 only)
//   bit 62     NX    no execute (LA64 only)
//   bit 63     RPLV  require exact PLV equality (LA64 only)
//
// The per-entry page size of a TLB entry is carried by CSR.TLBIDX.PS
// (page-shift exponent: 12=4KiB, 21=2MiB, 30=1GiB); huge leaves in the page
// table are identified by the walk level plus the shared G/H bit (the
// architecture explicitly aliases Huge with Global at bit 6).
constexpr unsigned PTE_V_SHIFT = 0;
constexpr unsigned PTE_D_SHIFT = 1;
constexpr unsigned PTE_PLV_SHIFT = 2;
constexpr unsigned PTE_PLV_WIDTH = 2;
constexpr unsigned PTE_MAT_SHIFT = 4;
constexpr unsigned PTE_MAT_WIDTH = 2;
constexpr unsigned PTE_G_SHIFT = 6;
constexpr unsigned PTE_H_SHIFT = 6;
constexpr unsigned PTE_PPN_SHIFT = 12;
constexpr unsigned PTE_PPN_WIDTH = 36;
constexpr unsigned PTE_NR_SHIFT = 61;
constexpr unsigned PTE_NX_SHIFT = 62;
constexpr unsigned PTE_RPLV_SHIFT = 63;

constexpr u64 PTE_V = 1ULL << PTE_V_SHIFT;
constexpr u64 PTE_D = 1ULL << PTE_D_SHIFT;
constexpr u64 PTE_PLV_MASK = (u64(0x3) << PTE_PLV_SHIFT);
constexpr u64 PTE_MAT_MASK = (u64(0x3) << PTE_MAT_SHIFT);
constexpr u64 PTE_G = 1ULL << PTE_G_SHIFT;
constexpr u64 PTE_H = PTE_G;
constexpr u64 PTE_PPN_MASK = ((u64(1) << PTE_PPN_WIDTH) - 1) << PTE_PPN_SHIFT;
constexpr u64 PTE_NR = 1ULL << PTE_NR_SHIFT;
constexpr u64 PTE_NX = 1ULL << PTE_NX_SHIFT;
constexpr u64 PTE_RPLV = 1ULL << PTE_RPLV_SHIFT;

constexpr unsigned PAGE_SHIFT_4K = 12;
constexpr unsigned PAGE_SHIFT_2M = 21;
constexpr unsigned PAGE_SHIFT_1G = 30;
constexpr u64 PAGE_SIZE_4K = u64(1) << PAGE_SHIFT_4K;
constexpr u64 PAGE_SIZE_2M = u64(1) << PAGE_SHIFT_2M;
constexpr u64 PAGE_SIZE_1G = u64(1) << PAGE_SHIFT_1G;

// Logical, decoded view of a PTE/TLB entry. `frame` is the aligned physical
// frame base (HPA or GPA) of the mapping.
struct PteAttrs {
    bool valid = true;
    bool dirty = false;   // D: store permission / dirty state
    u8 plv = 3;           // PTE.PLV field (required privilege)
    u8 mat = 0;           // MAT field
    bool global = false;  // G: ASID ignored on TLB match
    bool nr = false;      // NR: block loads
    bool nx = false;      // NX: block instruction fetch
    bool rplv = false;    // RPLV: exact PLV equality required
    bool huge = false;    // H: huge-page leaf (shares raw bit 6 with G)
    unsigned pageShift = PAGE_SHIFT_4K;
    u64 frame = 0;
};

inline u64 encodePte(const PteAttrs& a) {
    u64 word = 0;
    if (a.valid) word |= PTE_V;
    if (a.dirty) word |= PTE_D;
    word |= (u64(a.plv) & 0x3ULL) << PTE_PLV_SHIFT;
    word |= (u64(a.mat) & 0x3ULL) << PTE_MAT_SHIFT;
    if (a.global || a.huge) word |= PTE_G;  // shared G/H bit
    word |= a.frame & PTE_PPN_MASK;
    if (a.nr) word |= PTE_NR;
    if (a.nx) word |= PTE_NX;
    if (a.rplv) word |= PTE_RPLV;
    return word;
}

struct DecodedPte {
    bool valid = false;
    bool dirty = false;
    u8 plv = 0;
    u8 mat = 0;
    bool global = false;
    bool huge = false;
    bool nr = false;
    bool nx = false;
    bool rplv = false;
    u64 frame4k = 0;  // PPN placed back at address bits [47:12]
};

// `leafShift` tells the walker which level produced the leaf: 12 for a 4KiB
// PTE, 21 for a 2MiB PMD huge leaf, 30 for a 1GiB PUD huge leaf.
inline DecodedPte decodePte(u64 word, unsigned leafShift = PAGE_SHIFT_4K) {
    DecodedPte d;
    d.valid = (word & PTE_V) != 0;
    d.dirty = (word & PTE_D) != 0;
    d.plv = static_cast<u8>((word >> PTE_PLV_SHIFT) & 0x3ULL);
    d.mat = static_cast<u8>((word >> PTE_MAT_SHIFT) & 0x3ULL);
    d.nr = (word & PTE_NR) != 0;
    d.nx = (word & PTE_NX) != 0;
    d.rplv = (word & PTE_RPLV) != 0;
    d.frame4k = word & PTE_PPN_MASK;
    if (leafShift > PAGE_SHIFT_4K) {
        d.huge = (word & PTE_H) != 0;
    } else {
        d.global = (word & PTE_G) != 0;
    }
    return d;
}

// Map a fault kind to the architected ESTAT.ECode value.
inline int architecturalEcode(FaultKind kind) {
    switch (kind) {
        case FaultKind::Pil: return 11;
        case FaultKind::PIS: return 12;
        case FaultKind::PIF: return 13;
        case FaultKind::PME: return 14;
        case FaultKind::Ppi: return 15;
        case FaultKind::Pnr: return 16;
        case FaultKind::Pnx: return 17;
        default: return 0;
    }
}

inline const char* faultName(FaultKind kind) {
    switch (kind) {
        case FaultKind::Ok: return "OK";
        case FaultKind::Pil: return "PIL (page invalid, load)";
        case FaultKind::PIS: return "PIS (page invalid, store)";
        case FaultKind::PIF: return "PIF (page invalid, fetch)";
        case FaultKind::PME: return "PME (page modification)";
        case FaultKind::Ppi: return "PPI (page privilege)";
        case FaultKind::Pnr: return "PNR (page not readable)";
        case FaultKind::Pnx: return "PNX (page not executable)";
        case FaultKind::AddressWrap: return "ADDRESS_WRAP (64-bit wraparound)";
        case FaultKind::PhysicalRange: return "PHYSICAL_RANGE (HPA out of memory)";
        case FaultKind::GidAlias: return "GID_ALIAS (cross-GID TLB alias)";
        case FaultKind::HugeOverlap: return "HUGE_OVERLAP (huge frame overlap)";
        case FaultKind::HugeMisaligned: return "HUGE_MISALIGNED (bad frame alignment)";
        case FaultKind::TableConflict: return "TABLE_CONFLICT (huge/pointer slot clash)";
        case FaultKind::TableWalkBad: return "TABLE_WALK_BAD (malformed page table)";
        case FaultKind::BadArgument: return "BAD_ARGUMENT";
    }
    return "UNKNOWN_FAULT";
}

// LA64 privilege adjudication with the RPLV rule:
//   RPLV=0: accessible when current PLV is not lower than PTE.PLV.
//            PLV numbering is 0 (highest) .. 3 (lowest), hence
//            currentPlv <= pte.plv is the allowed condition. In particular a
//            PLV0 kernel may normally touch a PLV3 user page.
//   RPLV=1: accessible ONLY when currentPlv == pte.plv (exact equality).
//            This closes the PLV0 -> PLV3 cross-privilege access path.
// After the privilege decision, access-type bits and the dirty/write rule
// are evaluated in the architectural order.
inline FaultKind adjudicatePte(const PteAttrs& a, u8 currentPlv, AccessKind access) {
    if (!a.valid) {
        if (access == AccessKind::Load) return FaultKind::Pil;
        if (access == AccessKind::Store) return FaultKind::PIS;
        return FaultKind::PIF;
    }

    if (a.rplv) {
        if (currentPlv != a.plv) return FaultKind::Ppi;
    } else if (currentPlv > a.plv) {
        return FaultKind::Ppi;
    }

    if (access == AccessKind::Store && !a.dirty) return FaultKind::PME;
    if (access == AccessKind::Load && a.nr) return FaultKind::Pnr;
    if (access == AccessKind::Fetch && a.nx) return FaultKind::Pnx;
    return FaultKind::Ok;
}

}  // namespace la64iso
