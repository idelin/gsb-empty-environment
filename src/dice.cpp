#include "rot_verify/dice.hpp"

#include "rot_verify/sha384.hpp"

#include <string_view>
#include <utility>
#include <vector>

namespace rot_verify {
namespace {

// Domain separation tags keep the DICE KDF construction unambiguous and
// bind the derivation to this library's transcript format.
constexpr std::string_view kCdiDomainPrefix{"ROTV-DICE-CDI-v1"};
constexpr std::string_view kRootDomainPrefix{"ROTV-DICE-ROOT-v1"};

Digest48 dice_recurse_with(const Sha384Fn& hash_function, const Cdi& previous_cdi,
                           const Digest48& tci_manifest,
                           const Digest48& tci_code) {
    std::vector<uint8_t> preimage;
    preimage.reserve(kCdiDomainPrefix.size() + kCdiSize * 3);

    auto append_bytes = [&preimage](const uint8_t* data, std::size_t length) {
        preimage.insert(preimage.end(), data, data + length);
    };

    append_bytes(reinterpret_cast<const uint8_t*>(kCdiDomainPrefix.data()),
                 kCdiDomainPrefix.size());
    append_bytes(previous_cdi.data(), previous_cdi.size());
    append_bytes(tci_manifest.data(), tci_manifest.size());
    append_bytes(tci_code.data(), tci_code.size());

    Digest48 next_cdi{};
    hash_function(ByteSpan(preimage.data(), preimage.size()), next_cdi);
    return next_cdi;
}

}  // namespace

Cdi derive_cdi(const Cdi& previous_cdi, const Digest48& tci_manifest,
               const Digest48& tci_code) {
    return dice_recurse_with(bundled_sha384_callback, previous_cdi,
                             tci_manifest, tci_code);
}

Cdi derive_root_cdi(ByteSpan rom_measurement) {
    Sha384 hasher;
    hasher.update(reinterpret_cast<const uint8_t*>(kRootDomainPrefix.data()),
                  kRootDomainPrefix.size());
    hasher.update(rom_measurement);
    return hasher.finalize();
}

Error validate_stage_sequence(const std::vector<StageKind>& stages,
                              std::size_t* violation_index) {
    if (stages.empty()) {
        return Error::ChainEmpty;
    }

    for (std::size_t index = 0; index < stages.size(); ++index) {
        const StageKind stage = stages[index];
        const uint32_t rank = stage_rank(stage);
        if (rank == 0) {
            if (violation_index != nullptr) {
                *violation_index = index;
            }
            return Error::ChainOrderViolation;
        }

        if (index == 0) {
            // RT must never be the first manifest stage: that is the
            // "skip FMC/ROM_EXT and load RT directly" break.
            if (stage == StageKind::Rt) {
                if (violation_index != nullptr) {
                    *violation_index = index;
                }
                return Error::ChainOrderViolation;
            }
        } else if (rank <= stage_rank(stages[index - 1])) {
            // Ranks must strictly increase: no duplicates, no rank-1 pair
            // (ROM_EXT vs FMC are alternatives), no RT -> earlier stage.
            if (violation_index != nullptr) {
                *violation_index = index;
            }
            return Error::ChainOrderViolation;
        }
    }

    return Error::Ok;
}

ChainResult verify_chain(const ChainRequest& request) {
    ChainResult result;

    if (request.stages.empty()) {
        result.error = Error::ChainEmpty;
        return result;
    }
    if (!request.callbacks.sha384 || !request.callbacks.verify_signature) {
        result.error = Error::CryptoCallbackFailed;
        return result;
    }

    // Phase 1: decode and arbitrate every manifest structurally before any
    // policy or crypto decision, so malformed images are reported precisely.
    std::vector<Manifest> manifests;
    manifests.reserve(request.stages.size());
    for (std::size_t index = 0; index < request.stages.size(); ++index) {
        const StageInput& stage_input = request.stages[index];
        ByteSpan image_span(stage_input.image.data(), stage_input.image.size());
        Result<Manifest> parsed =
            parse_manifest(image_span, stage_input.max_image_bytes);
        if (!parsed.ok()) {
            result.error = parsed.error();
            result.failed_stage = index;
            return result;
        }
        manifests.push_back(std::move(parsed).take());
    }

    // Phase 2: enforce the ROM -> ROM_EXT/FMC -> RT ordering grammar.
    std::vector<StageKind> kinds;
    kinds.reserve(manifests.size());
    for (const Manifest& manifest : manifests) {
        kinds.push_back(manifest.stage);
    }
    std::size_t violation_index = 0;
    Error sequence_error = validate_stage_sequence(kinds, &violation_index);
    if (sequence_error != Error::Ok) {
        result.error = sequence_error;
        result.failed_stage = violation_index;
        return result;
    }

    // Phase 3: per-stage OTP policy, signature and DICE recursion.
    Cdi previous_cdi = request.root_cdi;
    result.reports.reserve(request.stages.size());

    for (std::size_t index = 0; index < request.stages.size(); ++index) {
        const Manifest& manifest = manifests[index];
        const StageInput& stage_input = request.stages[index];

        StageReport report;
        report.stage = manifest.stage;
        report.security_version = manifest.security_version;
        report.key_id = manifest.key_id;
        report.lifecycle_mask = manifest.lifecycle_mask;

        auto fail = [&](Error error) -> ChainResult {
            result.error = error;
            result.failed_stage = index;
            return result;
        };

        // Lifecycle must match the OTP-decoded silicon state.
        if ((manifest.lifecycle_mask &
             lifecycle_bit(request.policy.lifecycle)) == 0) {
            return fail(Error::LifecycleMismatch);
        }

        // Signing key must exist in the revocation bitmap and must not be
        // fused revoked.
        if (!request.policy.revoked_keys.key_id_in_range(manifest.key_id)) {
            return fail(Error::KeyIdOutOfRange);
        }
        if (request.policy.revoked_keys.is_revoked(manifest.key_id)) {
            return fail(Error::KeyRevoked);
        }

        // Monotonic anti-rollback against the per-stage OTP baseline.
        if (manifest.security_version <
            request.policy.min_security_version_for(manifest.stage)) {
            return fail(Error::SecurityVersionRollback);
        }

        // Chain-wide monotonicity blocks cross-stage version downgrade.
        if (request.policy.enforce_chain_sv_monotonic && index > 0 &&
            manifest.security_version <
                manifests[index - 1].security_version) {
            return fail(Error::CrossStageVersionDowngrade);
        }

        // TCI_manifest: SHA-384 over the complete manifest image, which binds
        // magic/version/boundaries/extension table and all payloads.
        ByteSpan image_span(stage_input.image.data(), stage_input.image.size());
        if (!request.callbacks.sha384(image_span, report.tci_manifest)) {
            return fail(Error::CryptoCallbackFailed);
        }

        // TCI_code: SHA-384 over the validated code segment only.
        const uint8_t* code_pointer =
            stage_input.image.data() + manifest.code_start;
        ByteSpan code_span(code_pointer,
                           manifest.code_end - manifest.code_start);
        if (!request.callbacks.sha384(code_span, report.tci_code)) {
            return fail(Error::CryptoCallbackFailed);
        }

        // Host asymmetric verification over the manifest digest. The callback
        // owns the actual RSA/ECDSA implementation and key trust store.
        ByteSpan digest_span(report.tci_manifest.data(),
                             report.tci_manifest.size());
        ByteSpan signature_span(stage_input.signature.data(),
                                stage_input.signature.size());
        if (!request.callbacks.verify_signature(manifest.key_id, digest_span,
                                                 signature_span)) {
            return fail(Error::SignatureInvalid);
        }

        // DICE recursion from the previous CDI and this layer's two TCIs.
        report.cdi_derived = dice_recurse_with(
            request.callbacks.sha384, previous_cdi, report.tci_manifest,
            report.tci_code);

        // Constant-time transcript comparison against the boot-log claim.
        report.cdi_match =
            constant_time_equal(report.cdi_derived, stage_input.declared_cdi);
        if (!report.cdi_match) {
            return fail(Error::CdiMismatch);
        }

        previous_cdi = report.cdi_derived;
        result.reports.push_back(std::move(report));
    }

    result.error = Error::Ok;
    result.failed_stage = static_cast<std::size_t>(-1);
    return result;
}

}  // namespace rot_verify
