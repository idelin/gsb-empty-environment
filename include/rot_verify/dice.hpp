#pragma once

#include "rot_verify/manifest.hpp"
#include "rot_verify/policy.hpp"
#include "rot_verify/sha384.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rot_verify {

// A DICE CDI is a 48-byte SHA-384 value.
using Cdi = Digest48;
inline constexpr std::size_t kCdiSize = kSha384DigestSize;

// DICE recursion (domain-separated):
//   CDI_next = SHA384("ROTV-DICE-CDI-v1" || CDI_prev || TCI_manifest || TCI_code)
// The binding is irreversible: any change to the previous CDI, the manifest
// measurement or the code measurement yields a unrelated CDI.
Cdi derive_cdi(const Cdi& previous_cdi, const Digest48& tci_manifest,
               const Digest48& tci_code);

// Root CDI anchor established by the immutable ROM from its own measurement:
//   CDI_ROM = SHA384("ROTV-DICE-ROOT-v1" || ROM measurement)
Cdi derive_root_cdi(ByteSpan rom_measurement);

// Validate the load-order grammar of decoded stages.
// Returns ChainOrderViolation (with violation_index set when non-null) for:
// empty lists, RT first (skipping ROM_EXT/FMC), non-increasing stage ranks
// (e.g. RT followed by FMC, or two rank-1 stages).
Error validate_stage_sequence(const std::vector<StageKind>& stages,
                              std::size_t* violation_index = nullptr);

// One stage offered to the chain engine: the complete manifest image, the
// host-supplied asymmetric signature over its SHA-384 manifest digest, and
// the CDI value declared by the boot/DICE transcript for this stage.
struct StageInput {
    std::vector<uint8_t> image;
    uint32_t max_image_bytes = UINT32_MAX;
    std::vector<uint8_t> signature;
    Cdi declared_cdi{};
};

// Per-stage arbitration evidence returned to the host.
struct StageReport {
    StageKind stage = StageKind::Fmc;
    uint32_t security_version = 0;
    uint32_t key_id = 0;
    uint32_t lifecycle_mask = 0;
    Digest48 tci_manifest{};
    Digest48 tci_code{};
    Cdi cdi_derived{};
    bool cdi_match = false;
};

struct ChainRequest {
    OtpPolicy policy;
    HostCallbacks callbacks;
    // Trusted ROM-established CDI that seeds the first manifest stage.
    Cdi root_cdi{};
    // Stages in load order, e.g. [FMC, RT] (Caliptra-style) or
    // [ROM_EXT, RT] (OpenTitan-style).
    std::vector<StageInput> stages;
};

struct ChainResult {
    Error error = Error::Ok;
    std::size_t failed_stage = static_cast<std::size_t>(-1);
    std::vector<StageReport> reports;

    bool ok() const noexcept { return error == Error::Ok; }
};

// Run the full offline arbitration: structural manifest decode, sequence
// grammar, OTP lifecycle/key-revocation/anti-rollback policy, host signature
// verification, and the DICE CDI recursion with constant-time transcript
// comparison. Fail-closed: the first rejected stage stops the chain.
ChainResult verify_chain(const ChainRequest& request);

}  // namespace rot_verify
