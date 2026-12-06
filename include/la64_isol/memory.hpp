#pragma once

#include <algorithm>
#include <cstring>
#include <vector>

#include "types.hpp"
#include "pte.hpp"

namespace la64iso {

// Flat byte-addressable physical memory backing the emulated HPA/GPA space.
// All accesses are bounds-checked so a PTE pointing outside RAM produces a
// PhysicalRange fault instead of an out-of-bounds host access.
class Memory {
public:
    explicit Memory(u64 sizeBytes = 64u << 20)
        : ram_(static_cast<usize>(sizeBytes), 0) {}

    u64 size() const { return static_cast<u64>(ram_.size()); }

    bool read8(u64 addr, u8& value) const {
        if (addr >= size()) return false;
        value = ram_[static_cast<usize>(addr)];
        return true;
    }

    bool write8(u64 addr, u8 value) {
        if (addr >= size()) return false;
        ram_[static_cast<usize>(addr)] = value;
        return true;
    }

    bool readBytes(u64 addr, u8* dst, usize length) const {
        if (length == 0) return true;
        if (addr > size() || length > size() - addr) return false;
        std::memcpy(dst, ram_.data() + static_cast<usize>(addr), length);
        return true;
    }

    bool writeBytes(u64 addr, const u8* src, usize length) {
        if (length == 0) return true;
        if (addr > size() || length > size() - addr) return false;
        std::memcpy(ram_.data() + static_cast<usize>(addr), src, length);
        return true;
    }

    // LoongArch is little-endian; page-table words are stored LE.
    u64 readU64(u64 addr) const {
        u8 bytes[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        if (!readBytes(addr, bytes, 8)) return 0;
        u64 value = 0;
        for (unsigned i = 0; i < 8; ++i) value |= u64(bytes[i]) << (8 * i);
        return value;
    }

    void writeU64(u64 addr, u64 value) {
        u8 bytes[8];
        for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<u8>(value >> (8 * i));
        writeBytes(addr, bytes, 8);
    }

    void fill(u64 addr, u8 value, usize length) {
        if (length == 0) return;
        if (addr > size() || length > size() - addr) return;
        std::fill(ram_.begin() + static_cast<usize>(addr),
                  ram_.begin() + static_cast<usize>(addr) + length, value);
    }

    u8* data() { return ram_.data(); }
    const u8* data() const { return ram_.data(); }

private:
    std::vector<u8> ram_;
};

// Undo log for a multi-segment write transaction. Every byte mutation is
// recorded with its previous value; rollback() restores them in reverse
// order, giving atomic commit/rollback semantics for cross-page accesses.
class WriteJournal {
public:
    explicit WriteJournal(Memory& memory) : memory_(memory) {}

    WriteJournal(const WriteJournal&) = delete;
    WriteJournal& operator=(const WriteJournal&) = delete;

    // Records the old contents of [addr, addr+length) and applies the new
    // bytes. Returns false (without applying anything for the failed call)
    // when the destination range is outside backing memory.
    bool write(u64 addr, const u8* src, usize length) {
        for (usize i = 0; i < length; ++i) {
            u8 old = 0;
            if (!memory_.read8(addr + static_cast<u64>(i), old)) return false;
            changes_.push_back(Change{addr + static_cast<u64>(i), old});
        }
        return memory_.writeBytes(addr, src, length);
    }

    void rollback() {
        for (auto it = changes_.rbegin(); it != changes_.rend(); ++it) {
            memory_.write8(it->addr, it->oldValue);
        }
        changes_.clear();
    }

    usize changeCount() const { return changes_.size(); }

private:
    struct Change {
        u64 addr;
        u8 oldValue;
    };

    Memory& memory_;
    std::vector<Change> changes_;
};

// Simple bump allocator for 4KiB page-table pages and aligned data frames.
// Returns 0 when the pool is exhausted; allocated pages are zeroed.
class BumpAllocator {
public:
    BumpAllocator(Memory& memory, u64 begin, u64 end)
        : memory_(memory), cursor_(begin), end_(end) {}

    u64 alloc(u64 bytes, u64 alignment) {
        if (alignment == 0 || (alignment & (alignment - 1)) != 0) return 0;
        u64 aligned = (cursor_ + alignment - 1) & ~(alignment - 1);
        if (aligned < cursor_) return 0;  // wrap
        if (bytes > end_ - aligned) return 0;
        std::vector<u8> zeros(static_cast<usize>(bytes), 0);
        if (!memory_.writeBytes(aligned, zeros.data(), static_cast<usize>(bytes))) return 0;
        cursor_ = aligned + bytes;
        return aligned;
    }

    u64 allocPage() { return alloc(PAGE_SIZE_4K, PAGE_SIZE_4K); }
    u64 allocFrame(unsigned shift) { return alloc(u64(1) << shift, u64(1) << shift); }

    u64 cursor() const { return cursor_; }
    u64 end() const { return end_; }

private:
    Memory& memory_;
    u64 cursor_;
    u64 end_;
};

struct FrameRange {
    u64 nameSpace;  // 0 = primary/host table; stage1/stage2 use tagged namespaces
    u8 gid;
    u64 base;
    unsigned shift;
};

// Tracks registered physical frame extents and enforces the isolation
// invariants: huge frames must be aligned and must not overlap any other
// registered extent (in either direction). Plain 4KiB-vs-4KiB duplicate
// registrations are allowed because they represent shared mappings.
class FrameGuard {
public:
    // Pure check; returns FaultKind::Ok, HugeMisaligned or HugeOverlap.
    FaultKind check(u64 nameSpace, u8 gid, u64 base, unsigned shift) const {
        (void)gid;
        if (shift < PAGE_SHIFT_4K || shift > PAGE_SHIFT_1G) return FaultKind::BadArgument;
        u64 size = u64(1) << shift;
        if ((base & (size - 1)) != 0) return FaultKind::HugeMisaligned;

        for (const FrameRange& range : ranges_) {
            if (range.nameSpace != nameSpace) continue;
            u64 otherSize = u64(1) << range.shift;
            bool eitherHuge = shift > PAGE_SHIFT_4K || range.shift > PAGE_SHIFT_4K;
            if (!eitherHuge) continue;
            if (rangesOverlap(base, size, range.base, otherSize)) {
                return FaultKind::HugeOverlap;
            }
        }
        return FaultKind::Ok;
    }

    void add(u64 nameSpace, u8 gid, u64 base, unsigned shift) {
        ranges_.push_back(FrameRange{nameSpace, gid, base, shift});
    }

    FaultKind registerRange(u64 nameSpace, u8 gid, u64 base, unsigned shift) {
        FaultKind status = check(nameSpace, gid, base, shift);
        if (status == FaultKind::Ok) add(nameSpace, gid, base, shift);
        return status;
    }

    void clear() { ranges_.clear(); }
    usize size() const { return ranges_.size(); }
    const std::vector<FrameRange>& ranges() const { return ranges_; }

private:
    static bool rangesOverlap(u64 baseA, u64 sizeA, u64 baseB, u64 sizeB) {
        // Half-open intervals [base, base+size); overflow-safe.
        if (sizeA == 0 || sizeB == 0) return false;
        u64 endA;
        if (sizeA > U64_MAX_VALUE - baseA) endA = U64_MAX_VALUE;
        else endA = baseA + sizeA;
        u64 endB;
        if (sizeB > U64_MAX_VALUE - baseB) endB = U64_MAX_VALUE;
        else endB = baseB + sizeB;
        return baseA < endB && baseB < endA;
    }

    std::vector<FrameRange> ranges_;
};

}  // namespace la64iso
