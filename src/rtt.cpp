#include "cca_verify/rtt.h"

namespace cca_verify {

namespace {

uint64_t EncodePa(uint64_t pa) {
  return (pa & (rtt_bits::kPaMask << rtt_bits::kPaShift));
}

}  // namespace

uint64_t RttMakeTable(uint64_t next_rtt_pa) {
  return rtt_bits::kValid | EncodePa(next_rtt_pa);
}

uint64_t RttMakeLeaf(uint64_t out_pa, Hipas hipas, Ripas ripas) {
  uint64_t raw = rtt_bits::kValid | rtt_bits::kLeaf;
  if (hipas == Hipas::kAssigned) {
    raw |= rtt_bits::kAssigned;
  }
  if (ripas == Ripas::kRam) {
    raw |= rtt_bits::kRam;
  }
  raw |= EncodePa(out_pa);
  return raw;
}

bool RttDecode(uint64_t raw, RttEntry* out) {
  RttEntry e;
  if (raw == 0) {
    e.valid = false;
    e.leaf = false;
    e.hipas = Hipas::kInvalid;
    e.ripas = Ripas::kEmpty;
    e.out_pa = 0;
    *out = e;
    return true;
  }

  if ((raw & rtt_bits::kReservedMask) != 0) {
    return false;
  }
  if ((raw & rtt_bits::kValid) == 0) {
    return false;
  }

  e.valid = true;
  e.leaf = (raw & rtt_bits::kLeaf) != 0;
  e.out_pa = raw & (rtt_bits::kPaMask << rtt_bits::kPaShift);

  if (!IsGranuleAligned(e.out_pa)) {
    return false;
  }

  if (!e.leaf) {
    // Table descriptors carry no HIPAS/RIPAS state.
    if ((raw & (rtt_bits::kAssigned | rtt_bits::kRam)) != 0) {
      return false;
    }
    if (e.out_pa == 0) {
      return false;
    }
    e.hipas = Hipas::kInvalid;
    e.ripas = Ripas::kEmpty;
    *out = e;
    return true;
  }

  e.hipas = (raw & rtt_bits::kAssigned) ? Hipas::kAssigned
                                        : Hipas::kUnassigned;
  e.ripas = (raw & rtt_bits::kRam) ? Ripas::kRam : Ripas::kEmpty;

  // (UNASSIGNED, RAM) is architecturally impossible; an unassigned leaf must
  // not carry an output address.
  if (e.hipas == Hipas::kUnassigned && e.ripas == Ripas::kRam) {
    return false;
  }
  if (e.hipas == Hipas::kUnassigned && e.out_pa != 0) {
    return false;
  }
  if (e.hipas == Hipas::kAssigned && e.out_pa == 0) {
    return false;
  }

  *out = e;
  return true;
}

}  // namespace cca_verify
