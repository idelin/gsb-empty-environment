#include "rot_verify/manifest.hpp"

#include <cstdint>

namespace rot_verify {

uint32_t load_le32(const uint8_t* pointer) noexcept {
    return static_cast<uint32_t>(pointer[0]) |
           (static_cast<uint32_t>(pointer[1]) << 8) |
           (static_cast<uint32_t>(pointer[2]) << 16) |
           (static_cast<uint32_t>(pointer[3]) << 24);
}

void store_le32(uint8_t* pointer, uint32_t value) noexcept {
    pointer[0] = static_cast<uint8_t>(value & 0xffu);
    pointer[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
    pointer[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
    pointer[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

const char* stage_kind_name(StageKind stage) noexcept {
    switch (stage) {
        case StageKind::RomExt: return "ROM_EXT";
        case StageKind::Fmc: return "FMC";
        case StageKind::Rt: return "RT";
    }
    return "UNKNOWN";
}

bool stage_kind_from_magic(uint32_t magic, StageKind& stage) noexcept {
    switch (magic) {
        case kMagicRomExt: stage = StageKind::RomExt; return true;
        case kMagicFmc: stage = StageKind::Fmc; return true;
        case kMagicRt: stage = StageKind::Rt; return true;
        default: return false;
    }
}

uint32_t stage_rank(StageKind stage) noexcept {
    switch (stage) {
        case StageKind::RomExt: return 1;
        case StageKind::Fmc: return 1;
        case StageKind::Rt: return 2;
    }
    return 0;
}

uint32_t lifecycle_bit(Lifecycle lifecycle) noexcept {
    switch (lifecycle) {
        case Lifecycle::Dev: return kLifecycleBitDev;
        case Lifecycle::Prod: return kLifecycleBitProd;
        case Lifecycle::Rma: return kLifecycleBitRma;
    }
    return 0;
}

const char* lifecycle_name(Lifecycle lifecycle) noexcept {
    switch (lifecycle) {
        case Lifecycle::Dev: return "DEV";
        case Lifecycle::Prod: return "PROD";
        case Lifecycle::Rma: return "RMA";
    }
    return "UNKNOWN";
}

namespace {

// True iff [offset, offset + length) is contained in [0, limit). All values
// are u32 so the u64 arithmetic cannot overflow.
bool interval_fits(uint32_t offset, uint32_t length, uint32_t limit) noexcept {
    const uint64_t end = static_cast<uint64_t>(offset) + length;
    return end <= static_cast<uint64_t>(limit);
}

bool intervals_overlap(uint32_t left_offset, uint32_t left_length,
                       uint32_t right_offset, uint32_t right_length) noexcept {
    const uint64_t left_end = static_cast<uint64_t>(left_offset) + left_length;
    const uint64_t right_end = static_cast<uint64_t>(right_offset) + right_length;
    return static_cast<uint64_t>(left_offset) < right_end &&
           static_cast<uint64_t>(right_offset) < left_end;
}

bool is_known_extension_type(uint32_t type) noexcept {
    return type == kExtTypeDiceBinding || type == kExtTypeDebugPolicy;
}

}  // namespace

Result<Manifest> parse_manifest(ByteSpan image, uint32_t max_image_bytes) {
    return parse_manifest(image, ParseOptions{max_image_bytes});
}

Result<Manifest> parse_manifest(ByteSpan image, const ParseOptions& options) {
    const uint8_t* bytes = image.data();
    const uint32_t image_size = static_cast<uint32_t>(image.size());

    if (bytes == nullptr || image.size() < kManifestHeaderSize) {
        return Error::BufferTooSmall;
    }
    if (image.size() > UINT32_MAX) {
        return Error::ImageTooLarge;
    }

    Manifest manifest;
    manifest.magic = load_le32(bytes + manifest_header::kMagic);
    manifest.struct_version = load_le32(bytes + manifest_header::kStructVersion);
    manifest.length = load_le32(bytes + manifest_header::kLength);
    manifest.signed_region_offset =
        load_le32(bytes + manifest_header::kSignedRegionOffset);
    manifest.code_start = load_le32(bytes + manifest_header::kCodeStart);
    manifest.code_end = load_le32(bytes + manifest_header::kCodeEnd);
    manifest.entry_point = load_le32(bytes + manifest_header::kEntryPoint);
    manifest.security_version =
        load_le32(bytes + manifest_header::kSecurityVersion);
    manifest.key_id = load_le32(bytes + manifest_header::kKeyId);
    manifest.lifecycle_mask = load_le32(bytes + manifest_header::kLifecycleMask);
    manifest.ext_table_offset =
        load_le32(bytes + manifest_header::kExtTableOffset);
    manifest.ext_count = load_le32(bytes + manifest_header::kExtCount);
    manifest.ext_table_bytes =
        load_le32(bytes + manifest_header::kExtTableBytes);
    const uint32_t header_size =
        load_le32(bytes + manifest_header::kHeaderSize);
    manifest.header_flags = load_le32(bytes + manifest_header::kHeaderFlags);

    // Stage magic selects ROM_EXT / FMC / RT and rejects anything else.
    if (!stage_kind_from_magic(manifest.magic, manifest.stage)) {
        return Error::BadMagic;
    }

    if (manifest.struct_version != kManifestStructVersion) {
        return Error::UnsupportedStructVersion;
    }

    if (header_size != kManifestHeaderSize) {
        return Error::HeaderFieldInvalid;
    }

    // The declared total length must describe exactly the supplied buffer and
    // must fit the host on-chip quota.
    if (manifest.length != image_size) {
        return Error::LengthMismatch;
    }
    if (manifest.length > options.max_image_bytes) {
        return Error::ImageTooLarge;
    }

    if (manifest.signed_region_offset > manifest.length) {
        return Error::SignedRegionInvalid;
    }

    // Mandatory 4-byte alignment of every executable boundary.
    if ((manifest.code_start & 0x3u) != 0 || (manifest.code_end & 0x3u) != 0 ||
        (manifest.entry_point & 0x3u) != 0) {
        return Error::MisalignedBoundary;
    }

    // The code segment must live inside the signed/constrained region that
    // reaches the image tail: SRO <= code_start < code_end <= length.
    if (manifest.code_start < manifest.signed_region_offset) {
        return Error::CodeOutsideSignedRegion;
    }
    if (manifest.code_start >= manifest.code_end) {
        return Error::CodeRangeInvalid;
    }
    if (manifest.code_end > manifest.length) {
        return Error::CodeRangeInvalid;
    }

    // Entry point must redirect inside the verified code segment.
    if (manifest.entry_point < manifest.code_start ||
        manifest.entry_point >= manifest.code_end) {
        return Error::EntryPointOutOfRange;
    }

    // Extension table geometry: count * entry size must equal table bytes and
    // the whole table array must be inside the image.
    const uint64_t expected_table_bytes =
        static_cast<uint64_t>(manifest.ext_count) * kExtensionEntrySize;
    if (expected_table_bytes > UINT32_MAX ||
        static_cast<uint32_t>(expected_table_bytes) != manifest.ext_table_bytes) {
        return Error::ExtensionTableMalformed;
    }
    if (!interval_fits(manifest.ext_table_offset, manifest.ext_table_bytes,
                       manifest.length)) {
        return Error::ExtensionTableOutOfBounds;
    }

    const uint32_t table_start = manifest.ext_table_offset;
    for (uint32_t index = 0; index < manifest.ext_count; ++index) {
        const std::size_t entry_offset =
            static_cast<std::size_t>(table_start) +
            static_cast<std::size_t>(index) * kExtensionEntrySize;

        if (entry_offset + kExtensionEntrySize > image.size()) {
            return Error::ExtensionEntryTruncated;
        }

        Extension extension;
        extension.type = load_le32(bytes + entry_offset + extension_entry::kType);
        extension.flags = load_le32(bytes + entry_offset + extension_entry::kFlags);
        extension.offset =
            load_le32(bytes + entry_offset + extension_entry::kOffset);
        extension.length =
            load_le32(bytes + entry_offset + extension_entry::kLength);
        extension.critical = (extension.flags & kExtensionFlagCritical) != 0;

        // Unknown flag bits are not understood: fail closed instead of
        // silently ignoring a mandatory/forward-compatibility marker.
        if ((extension.flags & ~kExtensionFlagKnownMask) != 0) {
            return Error::ExtensionFlagsUnsupported;
        }

        // An unknown extension carrying the critical flag must be rejected;
        // unknown non-critical extensions may be tolerated and skipped.
        if (extension.critical && !is_known_extension_type(extension.type)) {
            return Error::UnknownCriticalExtension;
        }

        // Extension payloads must be strictly within the signed region and the
        // image: SRO <= offset and offset + length <= length.
        if (extension.offset < manifest.signed_region_offset ||
            !interval_fits(extension.offset, extension.length, manifest.length)) {
            return Error::ExtensionOutOfSignedRegion;
        }

        // Extension payloads must not overlap the code segment (no extension
        // may cover/redirect the entry-point neighborhood).
        if (intervals_overlap(extension.offset, extension.length,
                              manifest.code_start,
                              manifest.code_end - manifest.code_start)) {
            return Error::ExtensionOverlapsCode;
        }

        // Extension payloads must be pairwise non-overlapping.
        for (const Extension& previous : manifest.extensions) {
            if (intervals_overlap(extension.offset, extension.length,
                                  previous.offset, previous.length)) {
                return Error::ExtensionOverlap;
            }
        }

        manifest.extensions.push_back(extension);
    }

    return Result<Manifest>(std::move(manifest));
}

}  // namespace rot_verify
