#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace la64iso {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using usize = std::size_t;

constexpr u64 U64_MAX_VALUE = ~u64(0);

// Memory access class used by the translation/permission machinery.
enum class AccessKind : u8 {
    Load = 0,
    Store = 1,
    Fetch = 2,
};

// Fault kinds. The first seven carry the architectural LoongArch64 ECode
// values (CSR.ESTAT.ECode) for the MMU/page-fault family. The remaining
// values are engine-level isolation rejections (wrap, aliasing, overlap...).
enum class FaultKind : u16 {
    Ok = 0,

    // Architectural LA64 page faults (ECode 11..17).
    Pil = 11,  // Page Invalid for Load
    PIS = 12,  // Page Invalid for Store
    PIF = 13,  // Page Invalid for Instruction fetch
    PME = 14,  // Page Modification Exception (store to D=0 page)
    Ppi = 15,  // Page Privilege Illegal (PLV / RPLV adjudication)
    Pnr = 16,  // Page Not Readable (NR=1 on load)
    Pnx = 17,  // Page Not eXecutable (NX=1 on fetch)

    // Engine-level guards.
    AddressWrap = 100,   // [va, va+size) crosses the 64-bit address boundary
    PhysicalRange = 101, // resolved HPA lies outside the backing memory
    GidAlias = 102,      // a translation tagged with another GID was rejected
    HugeOverlap = 103,   // huge-page frame range overlaps another frame
    HugeMisaligned = 104,// huge frame/entry is not aligned to its page size
    TableConflict = 105, // huge leaf / table pointer clash in one page slot
    TableWalkBad = 106,  // malformed page-table traversal state
    BadArgument = 107,
};

struct Fault {
    FaultKind kind = FaultKind::Ok;
    int ecode = 0;  // Architectural ECode for P* faults, 0 for engine faults.
    u64 va = 0;     // Faulting virtual/guest address.
    u8 plv = 0;     // Privilege level of the access context.
    u8 gid = 0;     // Guest id of the access context (8-bit GID).
    AccessKind access = AccessKind::Load;
    std::string message;

    bool ok() const { return kind == FaultKind::Ok; }
};

struct AccessResult {
    bool ok = false;
    Fault fault;
    u64 hpa = 0;    // Resolved physical address of the first verified segment.
    u64 bytes = 0;  // Number of bytes transferred/verified.
};

// Snapshot of the CPU/CSR context that drives a translation. Mirrors the
// architected state used by the LA64 MMU + LVZ:
//   plv : CSR.CRMD.PLV[1:0]  (0 = highest/PLV0 ... 3 = lowest/PLV3)
//   pgm : CSR.GSTAT.PGM      (1 = guest mode, LVZ two-stage translation)
//   gid : CSR.GSTAT.GID[23:16] (8-bit guest identifier)
//   asid: CSR.ASID[9:0]      (10-bit address space identifier)
struct CpuContext {
    u8 plv = 3;
    bool pgm = false;
    u8 gid = 0;
    u16 asid = 0;
};

}  // namespace la64iso
