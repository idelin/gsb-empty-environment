// ARM64 CCA offline isolation verification: common public types.
// C++17, zero third-party dependencies.
#ifndef CCA_VERIFY_TYPES_H
#define CCA_VERIFY_TYPES_H

#include <cstdint>
#include <functional>
#include <string>

namespace cca_verify {

// Platform Physical Address Space (PAS) state of a 4 KiB granule, as recorded
// by the Granule Protection Table (GPT).
enum class Pas : uint8_t {
  kNs = 0,      // Non-Secure
  kRealm = 1,   // Delegated to Realm world
  kRoot = 2,    // Root world
  kSecure = 3,  // Secure world
};

// High-level IPA state of an RTT entry.
enum class Hipas : uint8_t {
  kInvalid = 0,
  kUnassigned = 1,
  kAssigned = 2,
};

// RMM-visible (Realm-visible) state of an RTT entry.
enum class Ripas : uint8_t {
  kEmpty = 0,
  kRam = 1,
  kDestroyed = 2,
};

// Lifecycle state of a Realm Descriptor.
enum class RealmState : uint8_t {
  kNew = 0,
  kActive = 1,
};

inline constexpr uint64_t kGranuleSize = 4096ULL;
inline constexpr uint64_t kGranuleMask = kGranuleSize - 1ULL;
inline constexpr uint32_t kMinIpaBits = 32;
inline constexpr uint32_t kMaxIpaBits = 48;
inline constexpr int kRttEntriesPerTable = 512;

// Returns true when the physical/IPA address is 4 KiB aligned.
inline bool IsGranuleAligned(uint64_t addr) {
  return (addr & kGranuleMask) == 0;
}

// A Realm Execution Context (REC) descriptor and its auxiliary granules.
struct RecDescriptor {
  uint64_t rec_pa = 0;                 // PA of the REC granule
  uint64_t mpidr = 0;                  // Affinity of the vCPU
  // Auxiliary data granules owned by the REC (e.g. REC auxiliary pages).
  const uint64_t* aux_pas = nullptr;
  uint32_t aux_count = 0;
};

// A Realm Descriptor (RD) together with its owned REC set.
struct RealmDescriptor {
  uint64_t rd_pa = 0;                  // PA of the RD granule
  RealmState state = RealmState::kNew;
  uint32_t vmid = 0;
  uint32_t ipa_bits = 0;               // Must fall within [32, 48]
  uint64_t rtt_base = 0;               // PA of the root RTT granule
  uint32_t rtt_num_start = 4;          // Number of RTT levels (3 or 4)
  uint8_t hash_algo = 0;
  uint64_t flags = 0;
  uint32_t rec_count = 0;
  const RecDescriptor* recs = nullptr;
};

// Callback used to read a physical granule. It must fill `out` (4096 bytes)
// with the contents of the granule at physical address `pa` and return true;
// return false when the granule cannot be read.
using PhysReadFn =
    std::function<bool(uint64_t pa, uint8_t out[kGranuleSize])>;

// Result of a verification pass. `ok` is true exactly when no violation was
// reported.
struct VerificationError {
  enum class Code : uint8_t {
    kNone = 0,
    kGptLookupFailed,
    kPhysReadFailed,
    kBadIpaBits,
    kBadAlignment,
    kVmidDuplicate,
    kPasNotRealm,
    kGranuleReuse,
    kRecCountMismatch,
    kRttChildNotRealm,
    kRttChildWrongOwner,
    kRttReservedBitSet,
    kRttBadEntry,
    kRttBadBlockAlignment,
    kIpaOutOfRange,
    kProtectedTargetsNonRealm,
    kUnprotectedRipasRam,
    kUnprotectedTargetsNonNs,
    kProtectedAlias,
    kMetadataMappedAsData,
    kReplayOutOfRangeIpa,
    kReplayBadLifecycle,
    kReplayBadSlotState,
    kReplayPaStolen,
    kReplayBadPas,
    kReplayRamStillUnassigned,
  };

  Code code = Code::kNone;
  std::string message;

  bool ok() const { return code == Code::kNone; }
  explicit operator bool() const { return ok(); }
};

}  // namespace cca_verify

#endif  // CCA_VERIFY_TYPES_H
