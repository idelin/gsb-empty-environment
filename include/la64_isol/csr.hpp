#pragma once

#include "types.hpp"

namespace la64iso {

constexpr unsigned DMW_COUNT = 4;

// CSR.DMWn (CSR numbers 0x180..0x183) direct-mapping window encoding:
//   bits [63:60] VSEG   - compared against VA[63:60]
//   bits [3:0]   PLVx   - per-privilege enable, bit p enables PLVp
//   bits [5:4]   MAT    - memory access type
// On a hit in host mode the physical address is VA[PALEN-1:0] (direct map).
// In guest mode (GSTAT.PGM=1) the engine treats the direct result as a GPA
// and still forces the stage-2 page-table walk (see IsolationEngine).
constexpr unsigned DMW_VSEG_SHIFT = 60;
constexpr u64 DMW_VSEG_MASK = 0xFULL << DMW_VSEG_SHIFT;
constexpr unsigned DMW_PLV_ENABLE_SHIFT = 0;
constexpr u64 DMW_PLV_ENABLE_MASK = 0xFULL;
constexpr unsigned DMW_MAT_SHIFT = 4;
constexpr u64 DMW_MAT_MASK = 0x3ULL << DMW_MAT_SHIFT;

struct DmwWindow {
    u64 raw = 0;

    static DmwWindow parse(u64 raw) { return DmwWindow{raw}; }

    u8 vseg() const { return static_cast<u8>((raw >> DMW_VSEG_SHIFT) & 0xFULL); }

    u8 mat() const { return static_cast<u8>((raw >> DMW_MAT_SHIFT) & 0x3ULL); }

    bool plvEnabled(u8 plv) const {
        return plv < 4 && (raw & (1ULL << plv)) != 0;
    }

    // Architectural hit test: top 4 VA bits equal VSEG and the current PLV
    // has its enable bit set in this window.
    bool matches(u64 va, u8 currentPlv) const {
        if (static_cast<u8>((va >> DMW_VSEG_SHIFT) & 0xFULL) != vseg()) return false;
        return plvEnabled(currentPlv);
    }
};

// Minimal but faithful CSR file for the isolation engine. Only the fields
// participating in translation / isolation are modelled; raw register words
// are retained so embedders can load values straight from a CSR snapshot.
struct CsrFile {
    u64 crmd = 0;     // CSR 0x00 CRMD  (PLV[1:0] at bits 0..1)
    u64 gstat = 0;    // CSR 0x50 GSTAT (PGM bit 0; GID[23:16])
    u64 asidReg = 0;  // CSR 0x18 ASID   (ASID[9:0])
    u64 dmw[DMW_COUNT] = {0, 0, 0, 0};  // CSR 0x180..0x183

    static constexpr unsigned GSTAT_PGM_BIT = 0;
    static constexpr unsigned GSTAT_GID_SHIFT = 16;
    static constexpr u64 GSTAT_GID_MASK = 0xFFULL << GSTAT_GID_SHIFT;
    static constexpr u64 ASID_MASK = 0x3FFULL;  // 10-bit ASID

    u8 plv() const { return static_cast<u8>(crmd & 0x3ULL); }
    void setPlv(u8 plv) { crmd = (crmd & ~0x3ULL) | (u64(plv) & 0x3ULL); }

    bool pgm() const { return (gstat & (1ULL << GSTAT_PGM_BIT)) != 0; }
    void setPgm(bool on) {
        if (on) gstat |= (1ULL << GSTAT_PGM_BIT);
        else gstat &= ~(1ULL << GSTAT_PGM_BIT);
    }

    u8 gid() const { return static_cast<u8>((gstat >> GSTAT_GID_SHIFT) & 0xFFULL); }
    void setGid(u8 gid) {
        gstat = (gstat & ~GSTAT_GID_MASK) | (u64(gid) << GSTAT_GID_SHIFT);
    }

    u16 asid() const { return static_cast<u16>(asidReg & ASID_MASK); }
    void setAsid(u16 asid) { asidReg = (asidReg & ~ASID_MASK) | (u64(asid) & ASID_MASK); }

    void setGuest(bool guest, u8 guestId) {
        setPgm(guest);
        setGid(guestId);
    }

    CpuContext context() const { return CpuContext{plv(), pgm(), gid(), asid()}; }

    DmwWindow dmwWindow(unsigned index) const {
        return DmwWindow::parse(index < DMW_COUNT ? dmw[index] : 0);
    }

    void setDmw(unsigned index, u64 raw) {
        if (index < DMW_COUNT) dmw[index] = raw;
    }
};

}  // namespace la64iso
