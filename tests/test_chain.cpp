#include "minitest.hpp"
#include "manifest_fixture.hpp"

#include "rot_verify/dice.hpp"
#include "rot_verify/policy.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace rot_verify;
using namespace rotvtest;

namespace {

std::vector<uint8_t> as_bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

const TestKey& key_by_id(const std::vector<TestKey>& keys, uint32_t key_id) {
    for (const TestKey& key : keys) {
        if (key.id == key_id) {
            return key;
        }
    }
    return keys.front();
}

ManifestSpec default_fmc_spec() {
    ManifestSpec spec;
    spec.kind = StageKind::Fmc;
    spec.security_version = 2;
    spec.key_id = 0;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, kExtensionFlagCritical, as_bytes("FMC-DICE-BIND")});
    return spec;
}

ManifestSpec default_rt_spec() {
    ManifestSpec spec;
    spec.kind = StageKind::Rt;
    spec.security_version = 3;
    spec.key_id = 1;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDebugPolicy, 0, as_bytes("RT-DEBUG-POLICY")});
    return spec;
}

OtpPolicy default_policy() {
    OtpPolicy policy;
    policy.lifecycle = Lifecycle::Prod;
    policy.set_min_security_version(StageKind::Fmc, 2);
    policy.set_min_security_version(StageKind::Rt, 3);
    return policy;
}

struct PreparedChain {
    std::vector<PreparedStage> prepared;
    ChainRequest request;
};

PreparedChain prepare_fmc_rt(const std::vector<TestKey>& keys,
                            const HostCallbacks& callbacks,
                            const OtpPolicy& policy, const Cdi& root,
                            const ManifestSpec& fmc_spec,
                            const ManifestSpec& rt_spec) {
    PreparedChain chain;
    PreparedStage fmc =
        prepare_stage(fmc_spec, key_by_id(keys, fmc_spec.key_id), root);
    PreparedStage rt =
        prepare_stage(rt_spec, key_by_id(keys, rt_spec.key_id), fmc.cdi);
    chain.prepared.push_back(fmc);
    chain.prepared.push_back(rt);
    chain.request.policy = policy;
    chain.request.callbacks = callbacks;
    chain.request.root_cdi = root;
    chain.request.stages.push_back(fmc.input);
    chain.request.stages.push_back(rt.input);
    return chain;
}

void print_chain_error(const ChainResult& result) {
    std::printf("    chain rejected: %s (stage %zu)\n",
                error_string(result.error), result.failed_stage);
}

}  // namespace

MT_TEST(chain_valid_three_level_dice_fmc_rt) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());

    ChainResult result = verify_chain(chain.request);
    if (!result.ok()) {
        print_chain_error(result);
    }
    MT_CHECK(result.ok());
    MT_CHECK_EQ(result.error, Error::Ok);
    MT_CHECK_EQ(result.reports.size(), 2u);
    MT_CHECK(result.reports[0].cdi_match);
    MT_CHECK(result.reports[1].cdi_match);
    MT_CHECK(constant_time_equal(result.reports[0].cdi_derived,
                                chain.prepared[0].cdi));
    MT_CHECK(constant_time_equal(result.reports[1].cdi_derived,
                                chain.prepared[1].cdi));
    // Each recursion binds the previous CDI; outputs must differ from anchor.
    MT_CHECK(!constant_time_equal(result.reports[0].cdi_derived, root));
    MT_CHECK(!constant_time_equal(result.reports[1].cdi_derived,
                                result.reports[0].cdi_derived));
    MT_CHECK_EQ(result.reports[0].stage, StageKind::Fmc);
    MT_CHECK_EQ(result.reports[1].stage, StageKind::Rt);
}

MT_TEST(chain_valid_opentitan_romext_rt_variant) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();
    OtpPolicy policy = default_policy();
    policy.set_min_security_version(StageKind::RomExt, 2);

    ManifestSpec rom_ext = default_fmc_spec();
    rom_ext.kind = StageKind::RomExt;

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, policy, root, rom_ext, default_rt_spec());
    ChainResult result = verify_chain(chain.request);
    if (!result.ok()) {
        print_chain_error(result);
    }
    MT_CHECK(result.ok());
    MT_CHECK_EQ(result.reports[0].stage, StageKind::RomExt);
    MT_CHECK(result.reports[0].cdi_match);
    MT_CHECK(result.reports[1].cdi_match);
}

MT_TEST(chain_rejects_entry_point_outside_signed_region) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());

    // Redirect the FMC entry point to code_end: outside [code_start,code_end).
    patch_u32(chain.request.stages[0].image,
              manifest_header::kEntryPoint,
              chain.prepared[0].manifest.code_end);

    ChainResult result = verify_chain(chain.request);
    MT_CHECK(!result.ok());
    MT_CHECK_EQ(result.error, Error::EntryPointOutOfRange);
    MT_CHECK_EQ(result.failed_stage, 0u);
}

MT_TEST(chain_rejects_extension_overlap_and_unknown_critical) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    // Overlapping extensions in the RT stage.
    ManifestSpec rt_spec = default_rt_spec();
    rt_spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, 0, as_bytes("SECOND-EXT-PAYLOAD")});
    PreparedChain overlap_chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), rt_spec);
    const std::size_t second_entry =
        kManifestHeaderSize + kExtensionEntrySize;
    patch_u32(overlap_chain.request.stages[1].image,
              second_entry + extension_entry::kOffset,
              overlap_chain.prepared[1].manifest.extensions[0].offset);
    ChainResult overlap_result = verify_chain(overlap_chain.request);
    MT_CHECK_EQ(overlap_result.error, Error::ExtensionOverlap);
    MT_CHECK_EQ(overlap_result.failed_stage, 1u);

    // Unknown critical extension in the FMC stage.
    ManifestSpec critical_spec = default_fmc_spec();
    critical_spec.extensions.push_back(
        ExtSpec{0x7E57u, kExtensionFlagCritical, as_bytes("unknown-critical")});
    PreparedChain critical_chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        critical_spec, default_rt_spec());
    ChainResult critical_result = verify_chain(critical_chain.request);
    MT_CHECK_EQ(critical_result.error, Error::UnknownCriticalExtension);
    MT_CHECK_EQ(critical_result.failed_stage, 0u);
}

MT_TEST(chain_rejects_revoked_public_key) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());

    // FMC signed by key id 0, which OTP fuses as revoked.
    chain.request.policy.revoked_keys.revoke(0);
    ChainResult fmc_revoked = verify_chain(chain.request);
    MT_CHECK_EQ(fmc_revoked.error, Error::KeyRevoked);
    MT_CHECK_EQ(fmc_revoked.failed_stage, 0u);

    // A fresh chain where only the RT key id 1 is revoked.
    PreparedChain rt_chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());
    rt_chain.request.policy.revoked_keys.revoke(1);
    ChainResult rt_revoked = verify_chain(rt_chain.request);
    MT_CHECK_EQ(rt_revoked.error, Error::KeyRevoked);
    MT_CHECK_EQ(rt_revoked.failed_stage, 1u);

    // Key id outside the 256-slot bitmap is a fail-closed policy error.
    PreparedChain out_of_range = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());
    patch_u32(out_of_range.request.stages[0].image,
              manifest_header::kKeyId, 300);
    ChainResult oor = verify_chain(out_of_range.request);
    MT_CHECK_EQ(oor.error, Error::KeyIdOutOfRange);
}

MT_TEST(chain_detects_security_version_rollback) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    // FMC image SV=2 but OTP baseline for FMC is fused at 5.
    OtpPolicy rollback_policy = default_policy();
    rollback_policy.set_min_security_version(StageKind::Fmc, 5);
    PreparedChain fmc_rollback = prepare_fmc_rt(
        keys, callbacks, rollback_policy, root,
        default_fmc_spec(), default_rt_spec());
    ChainResult fmc_result = verify_chain(fmc_rollback.request);
    MT_CHECK_EQ(fmc_result.error, Error::SecurityVersionRollback);
    MT_CHECK_EQ(fmc_result.failed_stage, 0u);

    // RT image SV=3 below the RT OTP baseline of 9.
    OtpPolicy rt_rollback_policy = default_policy();
    rt_rollback_policy.set_min_security_version(StageKind::Rt, 9);
    PreparedChain rt_rollback = prepare_fmc_rt(
        keys, callbacks, rt_rollback_policy, root,
        default_fmc_spec(), default_rt_spec());
    ChainResult rt_result = verify_chain(rt_rollback.request);
    MT_CHECK_EQ(rt_result.error, Error::SecurityVersionRollback);
    MT_CHECK_EQ(rt_result.failed_stage, 1u);
}

MT_TEST(chain_detects_cross_stage_version_downgrade) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    ManifestSpec high_fmc = default_fmc_spec();
    high_fmc.security_version = 5;
    ManifestSpec low_rt = default_rt_spec();
    low_rt.security_version = 4;

    // OTP baselines are zero, so per-stage rollback passes; the chain-wide
    // monotonicity rule must still catch the downgrade.
    OtpPolicy policy;
    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, policy, root, high_fmc, low_rt);
    ChainResult result = verify_chain(chain.request);
    MT_CHECK_EQ(result.error, Error::CrossStageVersionDowngrade);
    MT_CHECK_EQ(result.failed_stage, 1u);
}

MT_TEST(chain_detects_cdi_mismatch_in_boot_log) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());

    // Corrupt the RT declared CDI transcript value only: the images and
    // signatures remain valid, so the constant-time DICE comparison must
    // reject the mismatch.
    chain.request.stages[1].declared_cdi[0] ^= 0xffu;
    ChainResult rt_mismatch = verify_chain(chain.request);
    MT_CHECK_EQ(rt_mismatch.error, Error::CdiMismatch);
    MT_CHECK_EQ(rt_mismatch.failed_stage, 1u);

    // A stale/incorrect FMC declared CDI is rejected at the first link.
    PreparedChain first_link = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());
    first_link.request.stages[0].declared_cdi.fill(0x5a);
    ChainResult fmc_mismatch = verify_chain(first_link.request);
    MT_CHECK_EQ(fmc_mismatch.error, Error::CdiMismatch);
    MT_CHECK_EQ(fmc_mismatch.failed_stage, 0u);
}

MT_TEST(chain_blocks_skipping_fmc_and_order_violations) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    // RT offered directly after the ROM anchor: FMC/ROM_EXT was skipped.
    PreparedStage rt_only =
        prepare_stage(default_rt_spec(), key_by_id(keys, 1), root);
    ChainRequest rt_only_request;
    rt_only_request.policy = default_policy();
    rt_only_request.callbacks = callbacks;
    rt_only_request.root_cdi = root;
    rt_only_request.stages.push_back(rt_only.input);
    ChainResult result = verify_chain(rt_only_request);
    MT_CHECK_EQ(result.error, Error::ChainOrderViolation);
    MT_CHECK_EQ(result.failed_stage, 0u);

    // Grammar unit checks.
    std::size_t index = 99;
    MT_CHECK_EQ(validate_stage_sequence({}, &index), Error::ChainEmpty);

    MT_CHECK_EQ(validate_stage_sequence({StageKind::Rt}, &index),
                Error::ChainOrderViolation);
    MT_CHECK_EQ(index, 0u);

    MT_CHECK_EQ(validate_stage_sequence({StageKind::Rt, StageKind::Fmc}, &index),
                Error::ChainOrderViolation);
    MT_CHECK_EQ(index, 0u);

    MT_CHECK_EQ(
        validate_stage_sequence({StageKind::Fmc, StageKind::RomExt}, &index),
        Error::ChainOrderViolation);
    MT_CHECK_EQ(index, 1u);

    MT_CHECK_EQ(validate_stage_sequence({StageKind::RomExt, StageKind::Rt}),
                Error::Ok);
    MT_CHECK_EQ(validate_stage_sequence({StageKind::Fmc, StageKind::Rt}),
                Error::Ok);
    MT_CHECK_EQ(validate_stage_sequence({StageKind::RomExt}), Error::Ok);
    MT_CHECK_EQ(validate_stage_sequence({StageKind::Fmc}), Error::Ok);

    ChainRequest empty_request;
    empty_request.callbacks = callbacks;
    MT_CHECK_EQ(verify_chain(empty_request).error, Error::ChainEmpty);
}

MT_TEST(chain_rejects_lifecycle_mismatch) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    ManifestSpec dev_only_fmc = default_fmc_spec();
    dev_only_fmc.lifecycle_mask = kLifecycleBitDev | kLifecycleBitRma;

    OtpPolicy prod_policy = default_policy();
    prod_policy.lifecycle = Lifecycle::Prod;

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, prod_policy, root, dev_only_fmc,
        default_rt_spec());
    ChainResult result = verify_chain(chain.request);
    MT_CHECK_EQ(result.error, Error::LifecycleMismatch);
    MT_CHECK_EQ(result.failed_stage, 0u);
}

MT_TEST(chain_signature_and_tamper_detection) {
    std::vector<TestKey> keys = test_keys();
    HostCallbacks callbacks = make_test_callbacks(keys);
    Cdi root = test_root_cdi();

    PreparedChain chain = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());

    // Corrupt the supplied signature bytes.
    PreparedChain bad_sig = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());
    bad_sig.request.stages[0].signature[0] ^= 0xffu;
    ChainResult sig_result = verify_chain(bad_sig.request);
    MT_CHECK_EQ(sig_result.error, Error::SignatureInvalid);
    MT_CHECK_EQ(sig_result.failed_stage, 0u);

    // Flip one code byte after signing: the manifest digest changes and the
    // host asymmetric callback must reject the stale signature.
    PreparedChain tampered = prepare_fmc_rt(
        keys, callbacks, default_policy(), root,
        default_fmc_spec(), default_rt_spec());
    tampered.request.stages[0].image[
        tampered.prepared[0].manifest.code_start] ^= 0x01u;
    ChainResult tamper_result = verify_chain(tampered.request);
    MT_CHECK_EQ(tamper_result.error, Error::SignatureInvalid);

    // Host hash callback failure is propagated as a crypto callback error.
    HostCallbacks failing_hash = callbacks;
    failing_hash.sha384 =
        [](ByteSpan, Digest48&) -> bool { return false; };
    chain.request.callbacks = failing_hash;
    ChainResult callback_result = verify_chain(chain.request);
    MT_CHECK_EQ(callback_result.error, Error::CryptoCallbackFailed);

    // Missing callbacks are rejected before any processing.
    ChainRequest no_callbacks;
    no_callbacks.stages.push_back(chain.request.stages[0]);
    MT_CHECK_EQ(verify_chain(no_callbacks).error,
                Error::CryptoCallbackFailed);
}

MT_TEST(chain_dice_is_irreversible_binding) {
    // Changing any one input of the DICE recursion changes the output CDI.
    Cdi previous = test_root_cdi();
    Digest48 manifest_digest = sha384_hash(as_bytes("manifest-bytes"));
    Digest48 code_digest = sha384_hash(as_bytes("code-bytes"));

    Cdi base = derive_cdi(previous, manifest_digest, code_digest);

    Cdi changed_prev = derive_cdi(
        sha384_hash(as_bytes("different-rom")), manifest_digest, code_digest);
    MT_CHECK(!constant_time_equal(base, changed_prev));

    Digest48 changed_manifest = sha384_hash(as_bytes("manifest-tampered"));
    Cdi changed_tci_manifest =
        derive_cdi(previous, changed_manifest, code_digest);
    MT_CHECK(!constant_time_equal(base, changed_tci_manifest));

    Digest48 changed_code = sha384_hash(as_bytes("code-tampered"));
    Cdi changed_tci_code =
        derive_cdi(previous, manifest_digest, changed_code);
    MT_CHECK(!constant_time_equal(base, changed_tci_code));
}
