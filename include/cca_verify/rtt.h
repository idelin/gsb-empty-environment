// Realm Translation Table (RTT) entry encoding and traversal helpers.
//
// The verifier consumes an abstract 64-bit RTT entry encoding. It is a
// self-contained representation of the hardware/architecture RTT descriptor
// that carries the HIPAS/RIPAS state plus the output physical address:
//
//   bits[63:56] reserved (must be zero)
//   bit  [1]    valid
//   bit  [2]    leaf (descriptor terminates a walk); otherwise a table entry
//   bit  [3]    HIPAS == ASSIGNED (only meaningful on leaf entries)
//   bit  [4]    RIPAS == RAM (only meaningful on leaf entries)
//   bits[51:12] output physical address (4 KiB aligned)
//   all remaining bits are reserved and must be zero
//
// A zero word is an empty/invalid descriptor (HIPAS_INVALID, RIPAS_EMPTY).
#ifndef CCA_VERIFY_RTT_H
#define CCA_VERIFY_RTT_H

#include <cstdint>

#include "cca_verify/types.h"

namespace cca_verify {

namespace rtt_bits {
inline constexpr uint64_t kValid = 1ULL << 1;
inline constexpr uint64_t kLeaf = 1ULL << 2;
inline constexpr uint64_t kAssigned = 1ULL << 3;
inline constexpr uint64_t kRam = 1ULL << 4;
inline constexpr uint64_t kPaShift = 12;
inline constexpr uint64_t kPaMask = (1ULL << 40) - 1ULL;  // bits[51:12]
inline constexpr uint64_t kReservedMask =
    ~((kValid | kLeaf | kAssigned | kRam) | (kPaMask << kPaShift));
}  // namespace rtt_bits

// Encodes an RTT descriptor. `pa` must be 4 KiB aligned.
uint64_t RttMakeTable(uint64_t next_rtt_pa);
uint64_t RttMakeLeaf(uint64_t out_pa, Hipas hipas, Ripas ripas);

struct RttEntry {
  bool valid = false;
  bool leaf = false;
  Hipas hipas = Hipas::kInvalid;
  Ripas ripas = Ripas::kEmpty;
  uint64_t out_pa = 0;  // Next RTT PA or leaf target PA
};

// Decodes a raw descriptor word. Returns false when a reserved bit is set or
// the combination of control bits is architecturally invalid.
bool RttDecode(uint64_t raw, RttEntry* out);

}  // namespace cca_verify

#endif  // CCA_VERIFY_RTT_H
