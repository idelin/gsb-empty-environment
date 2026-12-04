// Minimal offline host-admission walkthrough for rot_verify.
//
// It builds an in-memory FMC -> RT chain, wires the bundled SHA-384 as the
// hash callback and a deterministic test double for the asymmetric verifier
// seam, then arbitrates the full chain. A real host replaces the callback
// with its RSA/ECDSA/OTP integration; the library itself has no crypto
// provider dependency.

#include "rot_verify/dice.hpp"
#include "rot_verify/manifest.hpp"
#include "rot_verify/policy.hpp"
#include "rot_verify/sha384.hpp"

#include <array>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

using namespace rot_verify;

namespace {

uint32_t align_up4(uint32_t value) { return (value + 3u) & ~3u; }

void put_u32(std::vector<uint8_t>& image, std::size_t offset, uint32_t value) {
    store_le32(image.data() + offset, value);
}

struct DemoKey {
    uint32_t id = 0;
    std::array<uint8_t, 32> secret{};
};

std::vector<uint8_t> demo_sign(const DemoKey& key, const Digest48& digest) {
    Sha384 hasher;
    hasher.update(ByteSpan(key.secret.data(), key.secret.size()));
    hasher.update(ByteSpan(digest.data(), digest.size()));
    Digest48 signature = hasher.finalize();
    return std::vector<uint8_t>(signature.begin(), signature.end());
}

const DemoKey* find_key(const std::vector<DemoKey>& keys, uint32_t key_id) {
    for (const DemoKey& key : keys) {
        if (key.id == key_id) {
            return &key;
        }
    }
    return nullptr;
}

// Construct a valid v1 image with one critical DICE-binding extension.
std::vector<uint8_t> build_demo_image(StageKind stage, uint32_t security_version,
                                     uint32_t key_id,
                                     const std::vector<uint8_t>& code,
                                     uint32_t& code_start_out,
                                     uint32_t& code_end_out) {
    const uint32_t table_offset = kManifestHeaderSize;
    const uint32_t table_bytes = kExtensionEntrySize;  // one extension
    const uint32_t signed_region_offset = table_offset + table_bytes;
    const uint32_t extension_offset = signed_region_offset;
    const uint32_t extension_length = 8;

    const uint32_t code_start = align_up4(signed_region_offset + extension_length);
    const uint32_t code_end =
        code_start + static_cast<uint32_t>(code.size());

    std::vector<uint8_t> image(code_end, 0);
    const uint32_t magic = stage == StageKind::Fmc ? kMagicFmc : kMagicRt;

    put_u32(image, manifest_header::kMagic, magic);
    put_u32(image, manifest_header::kStructVersion, kManifestStructVersion);
    put_u32(image, manifest_header::kLength, code_end);
    put_u32(image, manifest_header::kSignedRegionOffset,
            signed_region_offset);
    put_u32(image, manifest_header::kCodeStart, code_start);
    put_u32(image, manifest_header::kCodeEnd, code_end);
    put_u32(image, manifest_header::kEntryPoint, code_start + 4u);
    put_u32(image, manifest_header::kSecurityVersion, security_version);
    put_u32(image, manifest_header::kKeyId, key_id);
    put_u32(image, manifest_header::kLifecycleMask, kLifecycleMaskAll);
    put_u32(image, manifest_header::kExtTableOffset, table_offset);
    put_u32(image, manifest_header::kExtCount, 1);
    put_u32(image, manifest_header::kExtTableBytes, table_bytes);
    put_u32(image, manifest_header::kHeaderSize, kManifestHeaderSize);

    const std::size_t entry = table_offset;
    put_u32(image, entry + extension_entry::kType, kExtTypeDiceBinding);
    put_u32(image, entry + extension_entry::kFlags, kExtensionFlagCritical);
    put_u32(image, entry + extension_entry::kOffset, extension_offset);
    put_u32(image, entry + extension_entry::kLength, extension_length);

    static const uint8_t kExtensionPayload[8] = {'D', 'I', 'C', 'E', 'E', 'X', 'T', '1'};
    std::memcpy(image.data() + extension_offset, kExtensionPayload,
                sizeof(kExtensionPayload));
    std::memcpy(image.data() + code_start, code.data(), code.size());

    code_start_out = code_start;
    code_end_out = code_end;
    return image;
}

StageInput make_signed_stage(const std::vector<DemoKey>& keys, StageKind stage,
                             uint32_t security_version, uint32_t key_id,
                             const std::vector<uint8_t>& code,
                             const Cdi& previous_cdi) {
    uint32_t code_start = 0;
    uint32_t code_end = 0;
    std::vector<uint8_t> image =
        build_demo_image(stage, security_version, key_id, code,
                         code_start, code_end);

    Digest48 tci_manifest = sha384_hash(ByteSpan(image.data(), image.size()));
    Digest48 tci_code =
        sha384_hash(image.data() + code_start, code_end - code_start);
    Cdi declared_cdi = derive_cdi(previous_cdi, tci_manifest, tci_code);
    std::vector<uint8_t> signature =
        demo_sign(*find_key(keys, key_id), tci_manifest);

    StageInput stage_input;
    stage_input.image = std::move(image);
    stage_input.max_image_bytes = 1u << 20;
    stage_input.signature = std::move(signature);
    stage_input.declared_cdi = declared_cdi;
    return stage_input;
}

}  // namespace

int main() {
    std::vector<DemoKey> keys(2);
    keys[0].id = 0;
    keys[1].id = 1;
    for (std::size_t i = 0; i < keys[0].secret.size(); ++i) {
        keys[0].secret[i] = static_cast<uint8_t>(0xc0u + i);
        keys[1].secret[i] = static_cast<uint8_t>(0xd0u + i);
    }

    HostCallbacks callbacks;
    callbacks.sha384 = &bundled_sha384_callback;
    callbacks.verify_signature =
        [&keys](uint32_t key_id, ByteSpan digest, ByteSpan signature) -> bool {
            const DemoKey* key = find_key(keys, key_id);
            if (key == nullptr || digest.size() != kSha384DigestSize ||
                signature.size() != kSha384DigestSize) {
                return false;
            }
            Digest48 digest_copy{};
            std::memcpy(digest_copy.data(), digest.data(), kSha384DigestSize);
            std::vector<uint8_t> expected = demo_sign(*key, digest_copy);
            Digest48 signature_copy{};
            std::memcpy(signature_copy.data(), signature.data(),
                        kSha384DigestSize);
            Digest48 expected_digest{};
            std::memcpy(expected_digest.data(), expected.data(),
                        kSha384DigestSize);
            return constant_time_equal(signature_copy, expected_digest);
        };

    static const char kRomMeasurement[] = "ROM-IMMUTABLE-ROOT-MEASUREMENT";
    Cdi root_cdi = derive_root_cdi(ByteSpan(
        reinterpret_cast<const uint8_t*>(kRomMeasurement),
        std::strlen(kRomMeasurement)));

    const std::vector<uint8_t> fmc_code(32, 0xa1);
    const std::vector<uint8_t> rt_code(32, 0xb2);

    ChainRequest request;
    request.callbacks = callbacks;
    request.root_cdi = root_cdi;
    request.policy.lifecycle = Lifecycle::Prod;
    request.policy.set_min_security_version(StageKind::Fmc, 2);
    request.policy.set_min_security_version(StageKind::Rt, 3);

    request.stages.push_back(
        make_signed_stage(keys, StageKind::Fmc, 2, 0, fmc_code, root_cdi));
    request.stages.push_back(make_signed_stage(
        keys, StageKind::Rt, 3, 1, rt_code,
        [&] {
            // The FMC output CDI is the declared CDI of stage 0.
            return request.stages[0].declared_cdi;
        }()));

    ChainResult result = verify_chain(request);
    if (!result.ok()) {
        std::printf("chain admission rejected: %s (stage %zu)\n",
                    error_string(result.error), result.failed_stage);
        return 1;
    }

    std::printf("chain admission OK: %zu stage(s) verified\n",
                result.reports.size());
    for (const StageReport& report : result.reports) {
        std::printf("  %-6s sv=%u key=%u cdi=%s match=%d\n",
                    stage_kind_name(report.stage), report.security_version,
                    report.key_id, to_hex(report.cdi_derived).c_str(),
                    report.cdi_match ? 1 : 0);
    }
    return 0;
}
