#ifndef TCG_ATTESTATION_ATTESTATION_VERIFIER_H
#define TCG_ATTESTATION_ATTESTATION_VERIFIER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tcg_attestation {

using Bytes = std::vector<uint8_t>;
using Sha256Digest = std::array<uint8_t, 32>;
using PcrSnapshot = std::array<Sha256Digest, 8>;
using TrustedDigestList = std::vector<Sha256Digest>;

constexpr uint32_t EV_NO_ACTION = 0x00000003U;
constexpr uint32_t EV_SEPARATOR = 0x00000004U;
constexpr uint32_t EV_EFI_BOOT_SERVICES_DRIVER = 0x80000003U;
constexpr uint32_t EV_EFI_BOOT_SERVICES_APPLICATION = 0x80000004U;

constexpr uint16_t TPM_ALG_SHA1 = 0x0004U;
constexpr uint16_t TPM_ALG_SHA256 = 0x000BU;
constexpr uint16_t TPM_ALG_SHA384 = 0x000CU;

enum class VerificationStatus {
    Success,
    InvalidArgument,
    MalformedSpecId,
    UnsupportedAlgorithm,
    DuplicateAlgorithm,
    InvalidDigestSize,
    VendorInfoOverflow,
    MalformedEventLog,
    AlgorithmSetMismatch,
    EventLogTruncated,
    EventLogTailSmuggling,
    PcrReplayMismatch,
    MissingSeparator,
    DuplicateSeparator,
    InvalidSeparatorPayload,
    SeparatorDigestMismatch,
    MalformedUefiImage,
    PostSeparatorDriverLoad,
    UntrustedEfiDriverDigest
};

struct VerificationResult {
    VerificationStatus status = VerificationStatus::Success;
    size_t event_index = 0;
    size_t offset = 0;
    uint32_t pcr_index = 0;
    const char* message = "success";

    bool ok() const noexcept {
        return status == VerificationStatus::Success;
    }
};

Sha256Digest sha256(const uint8_t* data, size_t size);
Sha256Digest sha256(const Bytes& data);

VerificationResult verify_pfp2_event_log(
    const uint8_t* event_log,
    size_t event_log_size,
    const PcrSnapshot& hardware_pcrs,
    const TrustedDigestList& trusted_efi_digests
);

VerificationResult verify_pfp2_event_log(
    const Bytes& event_log,
    const PcrSnapshot& hardware_pcrs,
    const TrustedDigestList& trusted_efi_digests
);

const char* status_to_string(VerificationStatus status) noexcept;

}  // namespace tcg_attestation

#endif
