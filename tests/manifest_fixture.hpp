#pragma once

#include "rot_verify/dice.hpp"
#include "rot_verify/manifest.hpp"
#include "rot_verify/policy.hpp"
#include "rot_verify/sha384.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace rotvtest {

struct ExtSpec {
    uint32_t type = rot_verify::kExtTypeDiceBinding;
    uint32_t flags = 0;
    std::vector<uint8_t> payload;
};

struct ManifestSpec {
    rot_verify::StageKind kind = rot_verify::StageKind::Fmc;
    uint32_t struct_version = rot_verify::kManifestStructVersion;
    uint32_t header_size = rot_verify::kManifestHeaderSize;
    uint32_t security_version = 1;
    uint32_t key_id = 0;
    uint32_t lifecycle_mask = rot_verify::kLifecycleMaskAll;
    uint32_t header_flags = 0;
    uint32_t quota = 1u << 20;
    // Empty => deterministic 64-byte code pattern.
    std::vector<uint8_t> code;
    std::vector<ExtSpec> extensions;
    // UINT32_MAX => place the signed region immediately after the table.
    uint32_t signed_region_offset_override = UINT32_MAX;
};

struct BuiltManifest {
    std::vector<uint8_t> image;
    rot_verify::Manifest manifest;
    uint32_t signed_region_offset = 0;
    uint32_t code_start = 0;
    uint32_t code_end = 0;
    uint32_t entry_point = 0;
};

BuiltManifest build_manifest(const ManifestSpec& spec);

void patch_u32(std::vector<uint8_t>& image, std::size_t offset, uint32_t value);
uint32_t read_u32(const std::vector<uint8_t>& image, std::size_t offset);

struct TestKey {
    uint32_t id = 0;
    std::array<uint8_t, 32> secret{};
};

std::vector<TestKey> test_keys();

// Test-double signature: 48-byte SHA-384(secret || manifest digest). This
// stands in for the host asymmetric signer/verifier seam; the library under
// test only sees the callback interface.
std::vector<uint8_t> test_sign_digest(const TestKey& key,
                                     const rot_verify::Digest48& digest);

rot_verify::HostCallbacks make_test_callbacks(const std::vector<TestKey>& keys);

struct PreparedStage {
    rot_verify::StageInput input;
    rot_verify::Manifest manifest;
    rot_verify::Digest48 tci_manifest{};
    rot_verify::Digest48 tci_code{};
    rot_verify::Cdi cdi{};
};

// Build a structurally valid signed stage and compute its expected DICE CDI.
PreparedStage prepare_stage(const ManifestSpec& spec, const TestKey& key,
                            const rot_verify::Cdi& previous_cdi);

// Trusted ROM anchor measurement -> root CDI for the three-level chain.
rot_verify::Cdi test_root_cdi();

}  // namespace rotvtest
