// SPDX-License-Identifier: MIT
//
// HPA <-> DPA interleave arithmetic, following CXL 3.0 section 8.2.4.20.
//
// Address model
// -------------
// Given a decoder window [base, base+size) and an offset `off` inside it:
//
//   x = off / IG                 granule index inside the window
//   o = off % IG                 byte offset inside the granule (passed through)
//
// The granule index `x` is split into a *target slot* and a *packed granule
// index*:
//
//   power-of-two IW (= 2^k)   slot = x & (IW-1)          (bit extraction)
//                             packed = x >> k            (interleave bits deleted)
//
//   modulo-3  IW (= 3 * 2^k)  the low k bits select the target inside a group
//                             (power-of-two component), the remaining high
//                             part is folded with integer division / modulo 3:
//                                 q      = x >> k
//                                 slot   = (q % 3) * 2^k + (x & (2^k - 1))
//                                 packed = q / 3
//
// Both cases satisfy the identity  x == packed * IW + slot, with
// 0 <= slot < IW, which makes the mapping a bijection and makes the reverse
// direction exact.  The device physical address is then
//
//   DPA = dpa_skip + packed * IG + o
//
// For the modulo-3 variants the low-order power-of-two ways and the high-order
// modulo-3 group are combined exactly as described in the requirement: the
// power-of-two component uses the low-order address bits and the modulo-3
// component the high-order bits.
#ifndef CXL_INTERLEAVE_HPP
#define CXL_INTERLEAVE_HPP

#include <cstddef>

#include "cxl/types.hpp"

namespace cxl {

// Result of folding a granule index into (target slot, packed index).
struct Fold {
  u32 slot;      // target index in [0, IW)
  u64 packed;    // granule index within the target's slice
};

// Fold one granule index into a target slot and packed granule index.
// `iw` must be one of 1,2,3,4,6,8,12,16.
inline Fold fold_granule(u64 x, u32 iw) noexcept {
  if (iw == 1u) {
    return Fold{0u, x};
  }
  if (is_pow2_ways(iw)) {
    const u32 k = ctz(static_cast<u64>(iw));
    const u64 mask = static_cast<u64>(iw) - 1ull;
    // Interleave bits [k-1:0] of the granule index select the target and are
    // deleted from the device address.
    return Fold{static_cast<u32>(x & mask), x >> k};
  }
  // iw == 3 * 2^k.
  const u32 k = ctz(static_cast<u64>(iw) / 3ull);
  const u64 p2 = 1ull << k;
  const u64 q = x >> k;              // high-order part, folded modulo 3
  const u64 low = x & (p2 - 1ull);   // low-order power-of-two component
  const u32 slot = static_cast<u32>((q % 3ull) * p2 + low);
  return Fold{slot, q / 3ull};
}

// Inverse of fold_granule: rebuild the granule index from the target slot and
// the packed granule index.
inline u64 unfold_granule(u64 packed, u32 slot, u32 iw) noexcept {
  if (iw == 1u) {
    return packed;
  }
  if (is_pow2_ways(iw)) {
    const u32 k = ctz(static_cast<u64>(iw));
    return (packed << k) | static_cast<u64>(slot);
  }
  const u32 k = ctz(static_cast<u64>(iw) / 3ull);
  const u64 p2 = 1ull << k;
  const u64 group = static_cast<u64>(slot) >> k;          // modulo-3 group
  const u64 low = static_cast<u64>(slot) & (p2 - 1ull);   // in-group target
  const u64 q = packed * 3ull + group;
  return (q << k) | low;
}

// A resolved interleave step: which target receives the access and the offset
// inside that target's slice.
struct Split {
  u32 slot;      // target index
  u64 offset;    // slice-relative byte offset (granule bits removed)
};

// Map a window offset to (target slot, slice offset).  `ig` must be a power of
// two in [256, 16384].
inline Split split_offset(u64 off, u32 ig, u32 iw) noexcept {
  const u32 gw = ctz(static_cast<u64>(ig));
  const u64 granule = off >> gw;
  const u64 within = off & (static_cast<u64>(ig) - 1ull);
  const Fold f = fold_granule(granule, iw);
  return Split{f.slot, (f.packed << gw) | within};
}

// Inverse of split_offset: rebuild the window offset from a slice offset and
// the target slot the slice was routed to.
inline u64 join_offset(u64 slice_off, u32 slot, u32 ig, u32 iw) noexcept {
  const u32 gw = ctz(static_cast<u64>(ig));
  const u64 packed = slice_off >> gw;
  const u64 within = slice_off & (static_cast<u64>(ig) - 1ull);
  const u64 granule = unfold_granule(packed, slot, iw);
  return (granule << gw) | within;
}

// Number of granules covered by a window of `size` bytes at granularity `ig`.
inline u64 window_granules(u64 size, u32 ig) noexcept {
  return div_ceil(size, static_cast<u64>(ig));
}

// Number of granules that land on `slot` for a window covering `granules`
// granules.  Uses x == packed * iw + slot.
inline u64 granule_count_for_slot(u64 granules, u32 slot, u32 iw) noexcept {
  if (iw == 0u || static_cast<u64>(slot) >= static_cast<u64>(iw) || static_cast<u64>(slot) >= granules) {
    return 0;
  }
  return div_ceil(granules - static_cast<u64>(slot), static_cast<u64>(iw));
}

// Capacity of the slice address space seen by a single target of a window.
inline u64 slice_capacity(u64 size, u32 ig, u32 iw) noexcept {
  const u64 granules = window_granules(size, ig);
  const u64 per_slot = div_ceil(granules, static_cast<u64>(iw));
  return per_slot * static_cast<u64>(ig);
}

// Fully validated forward translation of an HPA inside a decoder window:
//
//   hpa in [base, base+size)  ->  (target slot, dpa)
//
// Returns false when `hpa` is outside the window.
struct WindowForward {
  u32 slot = 0;
  u64 dpa = 0;
};

inline bool forward_window(u64 base, u64 size, u32 ig, u32 iw, u64 dpa_skip, u64 hpa,
                           WindowForward& out) noexcept {
  if (hpa < base || hpa - base >= size) {
    return false;
  }
  const Split s = split_offset(hpa - base, ig, iw);
  out.slot = s.slot;
  out.dpa = dpa_skip + s.offset;
  return true;
}

// Fully validated reverse translation for one selected target slot:
//
//   (slot, dpa)  ->  hpa
//
// Returns false when the DPA does not exist on that target (for example the
// partial last interleave round of a window whose granule count is not a
// multiple of IW).
inline bool reverse_window(u64 base, u64 size, u32 ig, u32 iw, u64 dpa_skip, u64 dpa, u32 slot,
                           u64& hpa_out) noexcept {
  if (slot >= iw || dpa < dpa_skip) {
    return false;
  }
  const u64 local = dpa - dpa_skip;
  if (local >= slice_capacity(size, ig, iw)) {
    return false;
  }
  const u64 off = join_offset(local, slot, ig, iw);
  if (off >= size) {
    return false;
  }
  hpa_out = base + off;
  return true;
}

}  // namespace cxl

#endif  // CXL_INTERLEAVE_HPP
