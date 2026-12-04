#include "minitest.hpp"
#include "manifest_fixture.hpp"

#include "rot_verify/manifest.hpp"

#include <vector>

using namespace rot_verify;
using namespace rotvtest;

namespace {

Result<Manifest> parse_built(const BuiltManifest& built, uint32_t quota = 1u << 20) {
    return parse_manifest(ByteSpan(built.image.data(), built.image.size()), quota);
}

}  // namespace

MT_TEST(manifest_parses_all_three_stage_magics) {
    for (StageKind kind : {StageKind::RomExt, StageKind::Fmc, StageKind::Rt}) {
        ManifestSpec spec;
        spec.kind = kind;
        BuiltManifest built = build_manifest(spec);
        auto result = parse_built(built);
        MT_CHECK(result.ok());
        if (result.ok()) {
            MT_CHECK_EQ(result.value().stage, kind);
            MT_CHECK_EQ(result.value().magic,
                        kind == StageKind::RomExt   ? kMagicRomExt
                        : kind == StageKind::Fmc    ? kMagicFmc
                                                     : kMagicRt);
            MT_CHECK_EQ(result.value().length, static_cast<uint32_t>(built.image.size()));
            MT_CHECK_EQ(result.value().code_start, built.code_start);
            MT_CHECK_EQ(result.value().entry_point, built.entry_point);
        }
    }
}

MT_TEST(manifest_rejects_truncated_buffer) {
    BuiltManifest built = build_manifest(ManifestSpec{});
    std::vector<uint8_t> truncated(built.image.begin(), built.image.end() - 1);
    auto result = parse_manifest(ByteSpan(truncated.data(), truncated.size()), 1u << 20);
    MT_CHECK(!result.ok());
    MT_CHECK_EQ(result.error(), Error::LengthMismatch);

    std::vector<uint8_t> tiny(16, 0);
    auto tiny_result = parse_manifest(ByteSpan(tiny.data(), tiny.size()), 1u << 20);
    MT_CHECK_EQ(tiny_result.error(), Error::BufferTooSmall);
}

MT_TEST(manifest_rejects_bad_magic_and_version) {
    BuiltManifest bad_magic = build_manifest(ManifestSpec{});
    patch_u32(bad_magic.image, manifest_header::kMagic, 0xDEADBEEFu);
    MT_CHECK_EQ(parse_built(bad_magic).error(), Error::BadMagic);

    BuiltManifest bad_version = build_manifest(ManifestSpec{});
    patch_u32(bad_version.image, manifest_header::kStructVersion, 99u);
    MT_CHECK_EQ(parse_built(bad_version).error(), Error::UnsupportedStructVersion);

    BuiltManifest bad_header_size = build_manifest(ManifestSpec{});
    patch_u32(bad_header_size.image, manifest_header::kHeaderSize, 48u);
    MT_CHECK_EQ(parse_built(bad_header_size).error(), Error::HeaderFieldInvalid);
}

MT_TEST(manifest_enforces_length_equals_buffer_and_quota) {
    BuiltManifest built = build_manifest(ManifestSpec{});

    // Declared length field disagrees with the actual buffer size.
    patch_u32(built.image, manifest_header::kLength,
              static_cast<uint32_t>(built.image.size() + 4));
    MT_CHECK_EQ(parse_built(built).error(), Error::LengthMismatch);

    BuiltManifest quota_image = build_manifest(ManifestSpec{});
    auto too_large = parse_manifest(ByteSpan(quota_image.image.data(),
                                             quota_image.image.size()),
                                    static_cast<uint32_t>(quota_image.image.size()) - 1);
    MT_CHECK_EQ(too_large.error(), Error::ImageTooLarge);

    auto at_quota = parse_manifest(ByteSpan(quota_image.image.data(),
                                            quota_image.image.size()),
                                   static_cast<uint32_t>(quota_image.image.size()));
    MT_CHECK(at_quota.ok());
}

MT_TEST(manifest_enforces_alignment_and_code_entry_bounds) {
    BuiltManifest aligned = build_manifest(ManifestSpec{});
    MT_CHECK(parse_built(aligned).ok());

    // Misaligned code_start.
    BuiltManifest mis_aligned = build_manifest(ManifestSpec{});
    patch_u32(mis_aligned.image, manifest_header::kCodeStart,
              mis_aligned.code_start + 2);
    MT_CHECK_EQ(parse_built(mis_aligned).error(), Error::MisalignedBoundary);

    // entry_point unaligned.
    BuiltManifest entry_unaligned = build_manifest(ManifestSpec{});
    patch_u32(entry_unaligned.image, manifest_header::kEntryPoint,
              entry_unaligned.entry_point + 2);
    MT_CHECK_EQ(parse_built(entry_unaligned).error(), Error::MisalignedBoundary);

    // Entry redirected to code_end (one past the code segment): entry outside
    // the signed/verified code region.
    BuiltManifest entry_past_end = build_manifest(ManifestSpec{});
    patch_u32(entry_past_end.image, manifest_header::kEntryPoint,
              entry_past_end.code_end);
    MT_CHECK_EQ(parse_built(entry_past_end).error(),
                Error::EntryPointOutOfRange);

    // Entry before code_start.
    BuiltManifest entry_before = build_manifest(ManifestSpec{});
    patch_u32(entry_before.image, manifest_header::kEntryPoint,
              entry_before.code_start);
    // entry == code_start is valid; shift code_start up instead to make the
    // entry fall below it while keeping alignment.
    patch_u32(entry_before.image, manifest_header::kCodeStart,
              entry_before.code_start + 4);
    MT_CHECK_EQ(parse_built(entry_before).error(),
                Error::EntryPointOutOfRange);
}

MT_TEST(manifest_code_cannot_escape_signed_region) {
    BuiltManifest built = build_manifest(ManifestSpec{});
    const uint32_t sro = built.signed_region_offset;

    // code_start pushed before signed_region_offset: the code segment escapes
    // the signed coverage interval (the classic admission-review gap).
    BuiltManifest escaped = build_manifest(ManifestSpec{});
    patch_u32(escaped.image, manifest_header::kCodeStart, sro - 4);
    MT_CHECK_EQ(parse_built(escaped).error(),
                Error::CodeOutsideSignedRegion);

    // code_end beyond image length.
    BuiltManifest beyond = build_manifest(ManifestSpec{});
    patch_u32(beyond.image, manifest_header::kCodeEnd, beyond.code_end + 16);
    MT_CHECK_EQ(parse_built(beyond).error(), Error::CodeRangeInvalid);

    // code_start >= code_end.
    BuiltManifest inverted = build_manifest(ManifestSpec{});
    patch_u32(inverted.image, manifest_header::kCodeEnd, inverted.code_start);
    MT_CHECK_EQ(parse_built(inverted).error(), Error::CodeRangeInvalid);

    // signed_region_offset beyond length.
    BuiltManifest bad_sro = build_manifest(ManifestSpec{});
    patch_u32(bad_sro.image, manifest_header::kSignedRegionOffset,
              static_cast<uint32_t>(bad_sro.image.size()) + 8);
    MT_CHECK_EQ(parse_built(bad_sro).error(), Error::SignedRegionInvalid);
}

MT_TEST(manifest_extension_table_parsing_and_known_extensions) {
    ManifestSpec spec;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, kExtensionFlagCritical,
                std::vector<uint8_t>{0x01, 0x02, 0x03, 0x04}});
    spec.extensions.push_back(
        ExtSpec{kExtTypeDebugPolicy, 0,
                std::vector<uint8_t>{0xAA, 0xBB}});
    BuiltManifest built = build_manifest(spec);
    auto result = parse_built(built);
    MT_CHECK(result.ok());
    if (result.ok()) {
        MT_CHECK_EQ(result.value().extensions.size(), 2u);
        MT_CHECK(result.value().extensions[0].critical);
        MT_CHECK(!result.value().extensions[1].critical);
    }
}

MT_TEST(manifest_rejects_unknown_critical_extension) {
    ManifestSpec spec;
    spec.extensions.push_back(
        ExtSpec{0xC0FFEEu, kExtensionFlagCritical,
                std::vector<uint8_t>{1, 2, 3, 4, 5}});
    BuiltManifest built = build_manifest(spec);
    MT_CHECK_EQ(parse_built(built).error(), Error::UnknownCriticalExtension);

    // Unknown type without the critical flag is tolerated and retained.
    ManifestSpec non_critical;
    non_critical.extensions.push_back(
        ExtSpec{0xBADFu, 0, std::vector<uint8_t>{9, 9, 9}});
    BuiltManifest tolerated = build_manifest(non_critical);
    auto result = parse_built(tolerated);
    MT_CHECK(result.ok());
    if (result.ok()) {
        MT_CHECK_EQ(result.value().extensions.size(), 1u);
        MT_CHECK_EQ(result.value().extensions[0].type, 0xBADFu);
    }

    // Reserved/unknown flag bits are rejected fail-closed.
    ManifestSpec bad_flags;
    bad_flags.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, 0x02u, std::vector<uint8_t>{1}});
    BuiltManifest flagged = build_manifest(bad_flags);
    MT_CHECK_EQ(parse_built(flagged).error(), Error::ExtensionFlagsUnsupported);
}

MT_TEST(manifest_detects_overlapping_extensions) {
    ManifestSpec spec;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, 0, std::vector<uint8_t>(16, 0x11)});
    spec.extensions.push_back(
        ExtSpec{kExtTypeDebugPolicy, 0, std::vector<uint8_t>(16, 0x22)});
    BuiltManifest built = build_manifest(spec);
    MT_CHECK(parse_built(built).ok());

    // Repoint the second extension payload at the first payload's offset so
    // the two intervals overlap.
    const uint32_t table_entry_1 = kManifestHeaderSize + kExtensionEntrySize;
    patch_u32(built.image, table_entry_1 + extension_entry::kOffset,
              built.manifest.extensions[0].offset);
    MT_CHECK_EQ(parse_built(built).error(), Error::ExtensionOverlap);
}

MT_TEST(manifest_rejects_extension_outside_signed_region) {
    ManifestSpec spec;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, 0, std::vector<uint8_t>(8, 0x33)});
    BuiltManifest built = build_manifest(spec);
    const uint32_t first_entry = kManifestHeaderSize;

    // Move the payload before signed_region_offset.
    patch_u32(built.image, first_entry + extension_entry::kOffset,
              built.signed_region_offset - 16);
    MT_CHECK_EQ(parse_built(built).error(),
                Error::ExtensionOutOfSignedRegion);

    // Length that runs past the image end.
    BuiltManifest truncated_payload = build_manifest(spec);
    patch_u32(truncated_payload.image, first_entry + extension_entry::kLength,
              0xFFFF0000u);
    MT_CHECK_EQ(parse_built(truncated_payload).error(),
                Error::ExtensionOutOfSignedRegion);
}

MT_TEST(manifest_rejects_extension_overlapping_code) {
    ManifestSpec spec;
    spec.extensions.push_back(
        ExtSpec{kExtTypeDiceBinding, 0, std::vector<uint8_t>(16, 0x44)});
    BuiltManifest built = build_manifest(spec);
    const uint32_t first_entry = kManifestHeaderSize;

    // Place the extension payload directly on top of the code segment,
    // covering the entry-point neighborhood.
    patch_u32(built.image, first_entry + extension_entry::kOffset,
              built.code_start);
    patch_u32(built.image, first_entry + extension_entry::kLength,
              built.code_end - built.code_start);
    MT_CHECK_EQ(parse_built(built).error(),
                Error::ExtensionOverlapsCode);
}

MT_TEST(manifest_rejects_out_of_bounds_extension_table) {
    BuiltManifest built = build_manifest(ManifestSpec{});
    patch_u32(built.image, manifest_header::kExtTableOffset,
              static_cast<uint32_t>(built.image.size()) - 2);
    patch_u32(built.image, manifest_header::kExtCount, 4);
    patch_u32(built.image, manifest_header::kExtTableBytes, 64);
    MT_CHECK_EQ(parse_built(built).error(),
                Error::ExtensionTableOutOfBounds);

    // count * entry size disagrees with table_bytes.
    BuiltManifest inconsistent = build_manifest(ManifestSpec{});
    patch_u32(inconsistent.image, manifest_header::kExtCount, 3);
    MT_CHECK_EQ(parse_built(inconsistent).error(),
                Error::ExtensionTableMalformed);
}
