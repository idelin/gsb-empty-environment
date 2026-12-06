#pragma once

#include <map>
#include <memory>
#include <vector>

#include "csr.hpp"
#include "memory.hpp"
#include "pagetable.hpp"
#include "tlb.hpp"

namespace la64iso {

// Embeddable LA64/LVZ memory-isolation engine.
//
// Pipeline for one (possibly cross-page) access:
//   1. 64-bit wraparound / range split into 4KiB segments.
//   2. Per segment: CSR.DMW match (VSEG[63:60] + PLV enable).
//      - host mode (GSTAT.PGM=0): DMW hit -> direct PA = VA[PALEN-1:0].
//      - guest mode (GSTAT.PGM=1): DMW hit -> direct GPA, then mandatory
//        stage-2 walk (GID-tagged) GPA -> HPA.
//      - no DMW, guest mode: stage-1 GVA -> GPA (GID+ASID TLB/table),
//        then stage-2 GPA -> HPA (per-GID table).
//      - no DMW, host mode: single table walk VA -> HPA.
//   3. PTE adjudication (V/PLV/RPLV/D/NR/NX) on every walk and TLB hit.
//   4. Writes are applied through an undo journal segment by segment; any
//      fault rolls back all bytes already written for the access.
class IsolationEngine {
public:
    explicit IsolationEngine(u64 memoryBytes = 64u << 20,
                             unsigned physicalAddressBits = 48);

    IsolationEngine(const IsolationEngine&) = delete;
    IsolationEngine& operator=(const IsolationEngine&) = delete;

    Memory& memory() { return memory_; }
    const Memory& memory() const { return memory_; }
    Tlb& tlb() { return tlb_; }
    const Tlb& tlb() const { return tlb_; }
    CsrFile& csr() { return csr_; }
    const CsrFile& csr() const { return csr_; }
    FrameGuard& frames() { return frames_; }

    // Convenience CSR/context setters.
    void setPlv(u8 plv) { csr_.setPlv(plv); }
    u8 plv() const { return csr_.plv(); }
    void setAsid(u16 asid) { csr_.setAsid(asid); }
    void setGuest(bool guest, u8 gid) { csr_.setGuest(guest, gid); }
    void setDmw(unsigned index, u64 raw) { csr_.setDmw(index, raw); }
    CpuContext context() const { return csr_.context(); }

    // Allocate a zeroed 4KiB frame from the low data-frame bump pool.
    u64 allocFrame();

    // Page-table roots (lazily created inside the backing memory).
    PageTable& primaryTable();
    PageTable& stage1Table();       // guest lower-half GVA table (VA[47]=0)
    PageTable& stage1HighTable();    // guest higher-half GVA table (VA[47]=1)
    PageTable& stage2Table(u8 gid);  // per-GID host stage-2 table

    // Mapping helpers: install a PTE and register the physical frame with
    // the overlap guard. The TLB is flushed after every table mutation.
    MapStatus mapPrimary(u64 va, u64 frame, const PteAttrs& attrs);
    MapStatus mapStage1(u64 gva, u64 gpa, const PteAttrs& attrs);
    MapStatus mapStage2(u8 gid, u64 gpa, u64 hpa, const PteAttrs& attrs);

    // Data-plane entry points using the current CSR context.
    AccessResult read(u64 va, void* dst, usize length,
                      AccessKind kind = AccessKind::Load);
    AccessResult write(u64 va, const void* src, usize length);
    AccessResult fetch(u64 va, usize length);

    // Full entry point with an explicit context (for the super-admin host
    // invoking the engine on behalf of a target guest/privilege context).
    // buf is destination for Load, source for Store, unused for Fetch.
    AccessResult access(const CpuContext& context, AccessKind kind,
                        u64 va, void* buf, usize length);

    const Fault& lastFault() const { return lastFault_; }
    u64 rollbackCount() const { return rollbacks_; }
    u64 accessCount() const { return accesses_; }

private:
    struct Segment {
        u64 va;
        u32 length;
    };

    static bool split4kSegments(u64 va, u64 size,
                                std::vector<Segment>& segments, Fault& wrapFault);

    Fault makeFault(FaultKind kind, u64 va, const CpuContext& context,
                    AccessKind access, std::string message) const;

    AccessResult translateOne(const CpuContext& context, u64 va, AccessKind kind);
    AccessResult translatePaged(const CpuContext& context, PageTable& table,
                               u8 gid, u16 asid, u64 va, AccessKind kind);

    MapStatus installMapping(u64 nameSpace, u8 gid, PageTable& table,
                             u64 va, u64 frame, const PteAttrs& attrs);

    Memory memory_;
    BumpAllocator tableAllocator_;
    BumpAllocator frameAllocator_;
    Tlb tlb_;
    CsrFile csr_;
    FrameGuard frames_;
    u64 directAddressMask_;

    std::unique_ptr<PageTable> primary_;
    std::unique_ptr<PageTable> stage1_;
    std::unique_ptr<PageTable> stage1High_;
    std::map<u8, std::unique_ptr<PageTable>> stage2_;

    Fault lastFault_;
    u64 rollbacks_ = 0;
    u64 accesses_ = 0;
};

}  // namespace la64iso
