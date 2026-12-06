#include "la64_isol/engine.hpp"

#include <algorithm>
#include <utility>

namespace la64iso {

namespace {
constexpr u64 kTablePoolBytes = 4u * 1024 * 1024;
constexpr u64 kDataFrameBase = 0x0010'0000ULL;  // 1 MiB
constexpr u64 kMinTablePoolBytes = 64u * 1024;   // enough for several walks
}  // namespace

IsolationEngine::IsolationEngine(u64 memoryBytes, unsigned physicalAddressBits)
    : memory_(memoryBytes),
      tableAllocator_(memory_,
                      memoryBytes >= kTablePoolBytes
                          ? memoryBytes - kTablePoolBytes
                          : (memoryBytes >= kMinTablePoolBytes
                                 ? memoryBytes - kMinTablePoolBytes
                                 : memoryBytes / 4),
                      memoryBytes),
      frameAllocator_(memory_,
                      std::min(kDataFrameBase,
                               memoryBytes >= kTablePoolBytes
                                   ? memoryBytes - kTablePoolBytes
                                   : (memoryBytes >= kMinTablePoolBytes
                                          ? memoryBytes - kMinTablePoolBytes
                                          : memoryBytes / 4)),
                      memoryBytes >= kTablePoolBytes
                          ? memoryBytes - kTablePoolBytes
                          : (memoryBytes >= kMinTablePoolBytes
                                 ? memoryBytes - kMinTablePoolBytes
                                 : memoryBytes / 4)),
      directAddressMask_((physicalAddressBits >= 64)
                              ? U64_MAX_VALUE
                              : ((u64(1) << physicalAddressBits) - 1)) {}

u64 IsolationEngine::allocFrame() {
    return frameAllocator_.allocPage();
}

PageTable& IsolationEngine::primaryTable() {
    if (!primary_) primary_ = std::make_unique<PageTable>(memory_, tableAllocator_);
    return *primary_;
}

PageTable& IsolationEngine::stage1Table() {
    if (!stage1_) stage1_ = std::make_unique<PageTable>(memory_, tableAllocator_);
    return *stage1_;
}

PageTable& IsolationEngine::stage1HighTable() {
    if (!stage1High_) stage1High_ = std::make_unique<PageTable>(memory_, tableAllocator_);
    return *stage1High_;
}

PageTable& IsolationEngine::stage2Table(u8 gid) {
    auto it = stage2_.find(gid);
    if (it == stage2_.end()) {
        auto table = std::make_unique<PageTable>(memory_, tableAllocator_);
        PageTable* raw = table.get();
        stage2_.emplace(gid, std::move(table));
        return *raw;
    }
    return *it->second;
}

Fault IsolationEngine::makeFault(FaultKind kind, u64 va, const CpuContext& context,
                                AccessKind access, std::string message) const {
    Fault fault;
    fault.kind = kind;
    fault.ecode = architecturalEcode(kind);
    fault.va = va;
    fault.plv = context.plv;
    fault.gid = context.gid;
    fault.access = access;
    fault.message = std::move(message);
    return fault;
}

bool IsolationEngine::split4kSegments(u64 va, u64 size,
                                       std::vector<Segment>& segments,
                                       Fault& wrapFault) {
    segments.clear();
    if (size == 0) return true;

    // The access interval is [va, va + size). It wraps the 64-bit address
    // space iff the highest addressed byte va + size - 1 overflows u64.
    if (va > U64_MAX_VALUE - (size - 1)) {
        wrapFault = Fault{};
        wrapFault.kind = FaultKind::AddressWrap;
        wrapFault.ecode = architecturalEcode(FaultKind::AddressWrap);
        wrapFault.va = va;
        wrapFault.message = "multi-byte access crosses the 64-bit address boundary";
        return false;
    }

    u64 current = va;
    u64 remaining = size;
    while (remaining > 0) {
        u64 offsetInPage = current & (PAGE_SIZE_4K - 1);
        u64 toNextBoundary = PAGE_SIZE_4K - offsetInPage;
        u64 chunk = remaining < toNextBoundary ? remaining : toNextBoundary;
        segments.push_back(Segment{current, static_cast<u32>(chunk)});
        current += chunk;
        remaining -= chunk;
    }
    return true;
}

MapStatus IsolationEngine::installMapping(u64 nameSpace, u8 gid, PageTable& table,
                                          u64 va, u64 frame, const PteAttrs& attrs) {
    FaultKind guardStatus = frames_.check(nameSpace, gid, frame, attrs.pageShift);
    if (guardStatus == FaultKind::HugeMisaligned) return MapStatus::BadAlignment;
    if (guardStatus == FaultKind::HugeOverlap) return MapStatus::FrameOverlap;
    if (guardStatus != FaultKind::Ok) return MapStatus::BadArgument;

    MapStatus status = table.map(va, frame, attrs);
    if (status != MapStatus::Ok) return status;

    frames_.add(nameSpace, gid, frame, attrs.pageShift);
    tlb_.flushAll();  // PTE update invalidates cached translations.
    return MapStatus::Ok;
}

MapStatus IsolationEngine::mapPrimary(u64 va, u64 frame, const PteAttrs& attrs) {
    return installMapping(0, csr_.gid(), primaryTable(), va, frame, attrs);
}

MapStatus IsolationEngine::mapStage1(u64 gva, u64 gpa, const PteAttrs& attrs) {
    PageTable& table = ((gva >> 47) & 1ULL) ? stage1HighTable() : stage1Table();
    constexpr u64 kStage1NamespaceBase = 0x10000ULL;
    return installMapping(kStage1NamespaceBase + csr_.gid(), csr_.gid(),
                          table, gva, gpa, attrs);
}

MapStatus IsolationEngine::mapStage2(u8 gid, u64 gpa, u64 hpa, const PteAttrs& attrs) {
    constexpr u64 kStage2NamespaceBase = 0x20000ULL;
    return installMapping(kStage2NamespaceBase + gid, gid,
                          stage2Table(gid), gpa, hpa, attrs);
}

AccessResult IsolationEngine::translatePaged(const CpuContext& context, PageTable& table,
                                             u8 gid, u16 asid, u64 va, AccessKind kind) {
    AccessResult result;

    if (TlbEntry* cached = tlb_.lookup(gid, asid, va)) {
        FaultKind verdict = adjudicatePte(cached->attrs, context.plv, kind);
        if (verdict != FaultKind::Ok) {
            result.fault = makeFault(verdict, va, context, kind, faultName(verdict));
            return result;
        }
        result.ok = true;
        result.hpa = cached->frameBase + (va - cached->vaBase);
        return result;
    }

    WalkOutcome walk = table.walk(va, kind);
    if (!walk.ok) {
        result.fault = makeFault(walk.fault, va, context, kind, faultName(walk.fault));
        result.fault.ecode = walk.ecode != 0 ? walk.ecode : result.fault.ecode;
        return result;
    }

    FaultKind verdict = adjudicatePte(walk.attrs, context.plv, kind);
    if (verdict != FaultKind::Ok) {
        result.fault = makeFault(verdict, va, context, kind, faultName(verdict));
        return result;
    }

    u64 pageMask = (u64(1) << walk.leafShift) - 1;
    u64 vaBase = va & ~pageMask;
    tlb_.insert(gid, asid, vaBase, walk.leafShift, walk.frameBase, walk.attrs);

    result.ok = true;
    result.hpa = walk.frameBase + (va - vaBase);
    return result;
}

AccessResult IsolationEngine::translateOne(const CpuContext& context, u64 va,
                                           AccessKind kind) {
    // Direct mapping windows are evaluated first.
    for (unsigned i = 0; i < DMW_COUNT; ++i) {
        DmwWindow window = csr_.dmwWindow(i);
        if (window.raw == 0) continue;
        if (!window.matches(va, context.plv)) continue;

        u64 directAddress = va & directAddressMask_;

        if (!context.pgm) {
            // Host mode: DMW is a direct translation and bypasses paging.
            AccessResult result;
            result.ok = true;
            result.hpa = directAddress;
            return result;
        }

        // Guest mode: a DMW hit only short-circuits stage 1. The direct
        // result is a GPA and the host stage-2 table remains mandatory.
        return translatePaged(context, stage2Table(context.gid), context.gid,
                              context.asid, directAddress, kind);
    }

    if (context.pgm) {
        PageTable& stage1 = ((va >> 47) & 1ULL) ? stage1HighTable() : stage1Table();
        AccessResult stage1Result =
            translatePaged(context, stage1, context.gid, context.asid, va, kind);
        if (!stage1Result.ok) return stage1Result;
        return translatePaged(context, stage2Table(context.gid), context.gid,
                              context.asid, stage1Result.hpa, kind);
    }

    return translatePaged(context, primaryTable(), context.gid, context.asid, va, kind);
}

AccessResult IsolationEngine::access(const CpuContext& context, AccessKind kind,
                                     u64 va, void* buffer, usize length) {
    ++accesses_;
    AccessResult overall;
    overall.bytes = length;

    std::vector<Segment> segments;
    Fault wrapFault;
    if (!split4kSegments(va, length, segments, wrapFault)) {
        lastFault_ = wrapFault;
        overall.fault = wrapFault;
        return overall;
    }
    if (length == 0) {
        overall.ok = true;
        return overall;
    }

    auto fail = [&](const AccessResult& failed) -> AccessResult {
        lastFault_ = failed.fault;
        return failed;
    };

    if (kind == AccessKind::Store) {
        const u8* source = static_cast<const u8*>(buffer);
        WriteJournal journal(memory_);
        usize sourceOffset = 0;

        for (const Segment& segment : segments) {
            AccessResult translated = translateOne(context, segment.va, kind);
            if (!translated.ok) {
                journal.rollback();
                ++rollbacks_;
                return fail(translated);
            }

            u64 segmentLength = segment.length;
            if (translated.hpa > memory_.size() ||
                segmentLength > memory_.size() - translated.hpa) {
                Fault fault = makeFault(FaultKind::PhysicalRange, segment.va,
                                        context, kind,
                                        "resolved HPA segment outside backing memory");
                journal.rollback();
                ++rollbacks_;
                AccessResult failed;
                failed.fault = fault;
                return fail(failed);
            }

            if (!journal.write(translated.hpa, source + sourceOffset,
                               static_cast<usize>(segment.length))) {
                Fault fault = makeFault(FaultKind::PhysicalRange, segment.va,
                                        context, kind,
                                        "journal write failed (HPA out of range)");
                journal.rollback();
                ++rollbacks_;
                AccessResult failed;
                failed.fault = fault;
                return fail(failed);
            }

            sourceOffset += segment.length;
            if (overall.hpa == 0) overall.hpa = translated.hpa;
        }

        overall.ok = true;
        return overall;
    }

    // Load / fetch: translate and verify every segment before producing any
    // output, so a fault leaves the destination buffer untouched.
    std::vector<u64> physicalAddresses(segments.size(), 0);
    for (usize i = 0; i < segments.size(); ++i) {
        const Segment& segment = segments[i];
        AccessResult translated = translateOne(context, segment.va, kind);
        if (!translated.ok) return fail(translated);

        u64 segmentLength = segment.length;
        if (translated.hpa > memory_.size() ||
            segmentLength > memory_.size() - translated.hpa) {
            Fault fault = makeFault(FaultKind::PhysicalRange, segment.va,
                                    context, kind,
                                    "resolved HPA segment outside backing memory");
            AccessResult failed;
            failed.fault = fault;
            return fail(failed);
        }
        physicalAddresses[i] = translated.hpa;
        if (i == 0) overall.hpa = translated.hpa;
    }

    if (kind == AccessKind::Load) {
        u8* destination = static_cast<u8*>(buffer);
        usize destinationOffset = 0;
        for (usize i = 0; i < segments.size(); ++i) {
            if (!memory_.readBytes(physicalAddresses[i],
                                   destination + destinationOffset,
                                   static_cast<usize>(segments[i].length))) {
                Fault fault = makeFault(FaultKind::PhysicalRange, segments[i].va,
                                        context, kind, "memory read failed");
                AccessResult failed;
                failed.fault = fault;
                return fail(failed);
            }
            destinationOffset += segments[i].length;
        }
    }

    overall.ok = true;
    return overall;
}

AccessResult IsolationEngine::read(u64 va, void* dst, usize length, AccessKind kind) {
    return access(csr_.context(), kind, va, dst, length);
}

AccessResult IsolationEngine::write(u64 va, const void* src, usize length) {
    return access(csr_.context(), AccessKind::Store, va, const_cast<void*>(src), length);
}

AccessResult IsolationEngine::fetch(u64 va, usize length) {
    return access(csr_.context(), AccessKind::Fetch, va, nullptr, length);
}

}  // namespace la64iso
