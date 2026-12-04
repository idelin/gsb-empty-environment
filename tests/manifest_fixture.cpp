#include "manifest_fixture.hpp"

#include <cstring>

namespace rotvtest {

namespace {

uint32_t align_up4(uint32_t value) { return (value + 3u) & ~3u; }

uint32_t magic_for(rot_verify::StageKind kind) {
    switch (kind) {
        case rot_verify::StageKind::RomExt: return rot_verify::kMagicRomExt;
        case rot_verify::StageKind::Fmc: return rot_verify::kMagicFmc;
        case rot_verify::StageKind::Rt: return rot_verify::kMagicRt;
    }
    return 0;
}

}  // namespace

void patch_u32(std::vector<uint8_t>& image, std::size_t offset, uint32_t value) {
    rot_verify::store_le32(image.data() + offset, value);
}

uint32_t read_u32(const std::vector<uint8_t>& image, std::size_t offset) {
    return rot_verify::load_le32(image.data() + offset);
}

BuiltManifest build_manifest(const ManifestSpec& spec) {
    BuiltManifest result;

    std::vector<uint8_t> code = spec.code;
    if (code.empty()) {
        code.resize(64);
        for (std::size_t i = 0; i < code.size(); ++i) {
            code[i] = static_cast<uint8_t>(0x40u + ((i * 13u + 7u) & 0x3fu));
        }
    }
    while (code.size() < 8 || (code.size() % 4u) != 0) {
        code.push_back(static_cast<uint8_t>(0xcc));
    }

    const uint32_t table_offset = rot_verify::kManifestHeaderSize;
    const uint32_t extension_count = static_cast<uint32_t>(spec.extensions.size());
    const uint32_t table_bytes =
        extension_count * rot_verify::kExtensionEntrySize;
    const uint32_t table_end = table_offset + table_bytes;
    const uint32_t signed_region_offset =
        spec.signed_region_offset_override != UINT32_MAX
            ? spec.signed_region_offset_override
            : table_end;

    struct PlacedExtension {
        const ExtSpec* spec;
        uint32_t offset;
        uint32_t length;
    };
    std::vector<PlacedExtension> placed;
    uint32_t cursor = signed_region_offset;
    for (const ExtSpec& extension : spec.extensions) {
        PlacedExtension placed_extension{&extension, cursor,
                                         static_cast<uint32_t>(extension.payload.size())};
        placed.push_back(placed_extension);
        cursor += placed_extension.length;
        cursor = align_up4(cursor);
    }

    const uint32_t code_start = align_up4(cursor);
    const uint32_t code_end = code_start + static_cast<uint32_t>(code.size());
    const uint32_t entry_point = code_start + 4u;
    const uint32_t total_length = code_end;

    result.image.assign(total_length, 0);
    result.signed_region_offset = signed_region_offset;
    result.code_start = code_start;
    result.code_end = code_end;
    result.entry_point = entry_point;

    uint8_t* header = result.image.data();
    rot_verify::store_le32(header + rot_verify::manifest_header::kMagic,
                           magic_for(spec.kind));
    rot_verify::store_le32(header + rot_verify::manifest_header::kStructVersion,
                           spec.struct_version);
    rot_verify::store_le32(header + rot_verify::manifest_header::kLength,
                           total_length);
    rot_verify::store_le32(header +
                               rot_verify::manifest_header::kSignedRegionOffset,
                           signed_region_offset);
    rot_verify::store_le32(header + rot_verify::manifest_header::kCodeStart,
                           code_start);
    rot_verify::store_le32(header + rot_verify::manifest_header::kCodeEnd,
                           code_end);
    rot_verify::store_le32(header + rot_verify::manifest_header::kEntryPoint,
                           entry_point);
    rot_verify::store_le32(header +
                               rot_verify::manifest_header::kSecurityVersion,
                           spec.security_version);
    rot_verify::store_le32(header + rot_verify::manifest_header::kKeyId,
                           spec.key_id);
    rot_verify::store_le32(header + rot_verify::manifest_header::kLifecycleMask,
                           spec.lifecycle_mask);
    rot_verify::store_le32(header +
                               rot_verify::manifest_header::kExtTableOffset,
                           table_offset);
    rot_verify::store_le32(header + rot_verify::manifest_header::kExtCount,
                           extension_count);
    rot_verify::store_le32(header +
                               rot_verify::manifest_header::kExtTableBytes,
                           table_bytes);
    rot_verify::store_le32(header + rot_verify::manifest_header::kHeaderSize,
                           spec.header_size);
    rot_verify::store_le32(header + rot_verify::manifest_header::kHeaderFlags,
                           spec.header_flags);

    for (uint32_t index = 0; index < extension_count; ++index) {
        const ExtSpec& extension = spec.extensions[index];
        const PlacedExtension& placement = placed[index];
        std::size_t entry =
            static_cast<std::size_t>(table_offset) +
            static_cast<std::size_t>(index) * rot_verify::kExtensionEntrySize;
        rot_verify::store_le32(result.image.data() + entry +
                                   rot_verify::extension_entry::kType,
                               extension.type);
        rot_verify::store_le32(result.image.data() + entry +
                                   rot_verify::extension_entry::kFlags,
                               extension.flags);
        rot_verify::store_le32(result.image.data() + entry +
                                   rot_verify::extension_entry::kOffset,
                               placement.offset);
        rot_verify::store_le32(result.image.data() + entry +
                                   rot_verify::extension_entry::kLength,
                               placement.length);

        if (!extension.payload.empty()) {
            std::memcpy(result.image.data() + placement.offset,
                        extension.payload.data(), extension.payload.size());
        }
    }

    std::memcpy(result.image.data() + code_start, code.data(), code.size());

    auto parsed = rot_verify::parse_manifest(
        rot_verify::ByteSpan(result.image.data(), result.image.size()),
        spec.quota);
    if (parsed.ok()) {
        result.manifest = parsed.value();
    }

    return result;
}

std::vector<TestKey> test_keys() {
    std::vector<TestKey> keys(2);
    keys[0].id = 0;
    keys[1].id = 1;
    for (std::size_t i = 0; i < keys[0].secret.size(); ++i) {
        keys[0].secret[i] = static_cast<uint8_t>(0xa0u + i);
        keys[1].secret[i] = static_cast<uint8_t>(0xb0u + i);
    }
    return keys;
}

std::vector<uint8_t> test_sign_digest(const TestKey& key,
                                     const rot_verify::Digest48& digest) {
    rot_verify::Sha384 hasher;
    hasher.update(rot_verify::ByteSpan(key.secret.data(), key.secret.size()));
    hasher.update(rot_verify::ByteSpan(digest.data(), digest.size()));
    rot_verify::Digest48 signature = hasher.finalize();
    return std::vector<uint8_t>(signature.begin(), signature.end());
}

rot_verify::HostCallbacks make_test_callbacks(const std::vector<TestKey>& keys) {
    rot_verify::HostCallbacks callbacks;
    callbacks.sha384 = [](rot_verify::ByteSpan data,
                           rot_verify::Digest48& digest) -> bool {
        digest = rot_verify::Sha384::hash(data);
        return true;
    };
    callbacks.verify_signature =
        [&keys](uint32_t key_id, rot_verify::ByteSpan digest,
                rot_verify::ByteSpan signature) -> bool {
            const TestKey* matching_key = nullptr;
            for (const TestKey& key : keys) {
                if (key.id == key_id) {
                    matching_key = &key;
                    break;
                }
            }
            if (matching_key == nullptr || digest.size() != 48 ||
                signature.size() != 48) {
                return false;
            }
            rot_verify::Digest48 digest_copy{};
            std::memcpy(digest_copy.data(), digest.data(), 48);
            std::vector<uint8_t> expected =
                test_sign_digest(*matching_key, digest_copy);
            rot_verify::Digest48 signature_copy{};
            std::memcpy(signature_copy.data(), signature.data(), 48);
            rot_verify::Digest48 expected_digest{};
            std::memcpy(expected_digest.data(), expected.data(), 48);
            return rot_verify::constant_time_equal(signature_copy,
                                                    expected_digest);
        };
    return callbacks;
}

PreparedStage prepare_stage(const ManifestSpec& spec, const TestKey& key,
                            const rot_verify::Cdi& previous_cdi) {
    PreparedStage prepared;
    BuiltManifest built = build_manifest(spec);
    prepared.manifest = built.manifest;
    prepared.tci_manifest = rot_verify::sha384_hash(
        rot_verify::ByteSpan(built.image.data(), built.image.size()));
    prepared.tci_code = rot_verify::sha384_hash(
        built.image.data() + built.code_start,
        built.code_end - built.code_start);
    prepared.input.image = std::move(built.image);
    prepared.input.max_image_bytes = spec.quota;
    prepared.input.signature = test_sign_digest(key, prepared.tci_manifest);
    prepared.cdi = rot_verify::derive_cdi(previous_cdi,
                                          prepared.tci_manifest,
                                          prepared.tci_code);
    prepared.input.declared_cdi = prepared.cdi;
    return prepared;
}

rot_verify::Cdi test_root_cdi() {
    static const uint8_t kRomMeasurement[] = {
        'R', 'O', 'M', '-', 'I', 'M', 'M', 'U', 'T', 'A', 'B', 'L', 'E',
        '-', 'R', 'O', 'O', 'T', '-', 'M', 'E', 'A', 'S', 'U', 'R', 'E',
        'M', ' '};
    return rot_verify::derive_root_cdi(
        rot_verify::ByteSpan(kRomMeasurement, sizeof(kRomMeasurement)));
}

}  // namespace rotvtest
