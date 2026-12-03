//
// GpaMemoryMap -- caller-injected legal guest-physical-address map.
//
// The VMM/backend owns the real guest memory and must tell the guard which
// GPA intervals are legal and what access the device is allowed to perform
// on them. Descriptor tables, available/used rings and indirect tables are
// read through an injected callback (so the library never touches host memory
// directly and works with any shared-memory / vhost memory backend).

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace vsafe {

// Access rights granted to the emulated device for a GPA interval.
enum class GpaAccess : uint8_t {
    Read = 0x1,
    Write = 0x2,
    ReadWrite = Read | Write,
};

inline GpaAccess operator|(GpaAccess a, GpaAccess b) {
    return static_cast<GpaAccess>(static_cast<uint8_t>(a) |
                                  static_cast<uint8_t>(b));
}

inline bool hasRead(GpaAccess access) {
    return (static_cast<uint8_t>(access) & static_cast<uint8_t>(GpaAccess::Read)) != 0;
}

inline bool hasWrite(GpaAccess access) {
    return (static_cast<uint8_t>(access) & static_cast<uint8_t>(GpaAccess::Write)) != 0;
}

struct GpaRegion {
    uint64_t base = 0;   // Inclusive start GPA.
    uint64_t size = 0;   // Byte length; [base, base + size).
    GpaAccess access = GpaAccess::ReadWrite;
};

// Reads `length` bytes of guest memory at `gpa` into `dst`.
// Returns false on a translation / fault failure. The guard only invokes the
// callback after the range has been authorized against the region table.
using GpaReadCallback =
    std::function<bool(uint64_t gpa, void* dst, uint64_t length)>;

class GpaMemoryMap {
public:
    GpaMemoryMap() = default;

    // Registers a legal interval. Returns false when `base + size` wraps or
    // the interval overlaps an already registered region.
    bool addRegion(uint64_t base, uint64_t size, GpaAccess access);
    bool addRegion(const GpaRegion& region);

    // Installs the guest-memory read path used to decode descriptors/rings.
    void setReadCallback(GpaReadCallback callback);
    bool hasReadCallback() const;

    const std::vector<GpaRegion>& regions() const;

    // Overflow-safe end address: true when `addr + length` does not wrap.
    static bool addNoOverflow(uint64_t addr, uint64_t length, uint64_t& end);

    // Returns true iff [addr, addr + length) is fully contained in a single
    // registered region that grants Read (requireWrite == false) or Write
    // (requireWrite == true, i.e. Write or ReadWrite).
    bool contains(uint64_t addr, uint64_t length, bool requireWrite) const;

    // Like contains() but returns the covering region (nullptr when absent or
    // under-privileged). When `requireWrite` is false the region needs Read.
    const GpaRegion* findRegion(uint64_t addr, uint64_t length,
                                bool requireWrite) const;

    // Reads bytes via the injected callback. Fails if no callback is set or
    // the callback reports a fault.
    bool read(uint64_t gpa, void* dst, uint64_t length) const;
    bool readLe16(uint64_t gpa, uint16_t& out) const;
    bool readLe32(uint64_t gpa, uint32_t& out) const;
    bool readLe64(uint64_t gpa, uint64_t& out) const;

private:
    std::vector<GpaRegion> regions_;
    GpaReadCallback readCallback_;
};

} // namespace vsafe
