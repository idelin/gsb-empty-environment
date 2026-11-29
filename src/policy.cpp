#include "internal.hpp"

#include <algorithm>

namespace dotnet_audit {
namespace detail {
namespace {

constexpr u32 kImageScnMemWrite = 0x80000000u;

const SectionInfo* section_for_rva(const PeContext& pe, u32 rva) {
    for (const SectionInfo& section : pe.sections) {
        const u64 begin = section.rva;
        const u64 end = begin + section.virtual_size;
        if (rva >= begin && rva < end) {
            return &section;
        }
    }
    return nullptr;
}

bool all_bytes_zero(ByteReader& reader, std::size_t offset,
                    std::size_t size) {
    if (!reader.seek(offset)) {
        return true;
    }
    for (std::size_t i = 0; i < size; ++i) {
        if (reader.base()[offset + i] != 0u) {
            return false;
        }
    }
    return true;
}

}  // namespace

void audit_strong_name_and_policy(ByteReader& reader, const PeContext& pe,
                                  const MetadataContext& md,
                                  const AuditPolicy& policy,
                                  const std::vector<u8>& public_key_blob,
                                  AuditReport* report) {
    const bool flag_signed =
        (pe.cor20_flags & kComImageFlagsStrongNameSigned) != 0u;
    const bool require_sn = flag_signed || policy.require_strong_name;

    if (!require_sn) {
        // Even without a strong-name requirement, a bogus half directory is
        // suspicious but not required; pure-managed policy is still evaluated.
    } else {
        if (!flag_signed && policy.require_strong_name) {
            add_error(report, finding_code::kSnNotSigned,
                      "policy requires a strong name but "
                      "COMIMAGE_FLAGS_STRONGNAMESIGNED is clear");
        }

        if (pe.strong_name_rva == 0u ||
            pe.strong_name_size < policy.min_strong_name_size) {
            add_error(report, finding_code::kSnSize,
                      "StrongNameSignature directory is absent or smaller "
                      "than the policy minimum (128 bytes)");
        } else {
            std::size_t sn_offset = 0;
            const bool mapped = map_rva_range(pe, pe.strong_name_rva,
                                              pe.strong_name_size,
                                              &sn_offset);
            const SectionInfo* section =
                section_for_rva(pe, pe.strong_name_rva);
            if (!mapped || section == nullptr) {
                add_error(report, finding_code::kSnRva,
                          "StrongNameSignature RVA cannot be mapped to raw "
                          "section data");
            } else {
                if ((section->characteristics & kImageScnMemWrite) != 0u) {
                    add_error(report, finding_code::kSnSection,
                              "StrongNameSignature must reside in a read-only "
                              "section");
                }

                const Range sn_file{
                    static_cast<u64>(sn_offset),
                    static_cast<u64>(pe.strong_name_size)};
                const Range header_file{
                    0u, static_cast<u64>(pe.size_of_headers)};
                const Range cor20_file{
                    pe.cor20_offset, static_cast<u64>(pe.cor20_cb)};
                const Range md_file{
                    pe.metadata_file_offset,
                    static_cast<u64>(pe.metadata_size)};
                if (ranges_overlap(sn_file, header_file) ||
                    ranges_overlap(sn_file, cor20_file) ||
                    ranges_overlap(sn_file, md_file)) {
                    add_error(report, finding_code::kSnOverlap,
                              "StrongNameSignature overlaps PE headers, "
                              "IMAGE_COR20_HEADER or BSJB metadata");
                }

                if (static_cast<u64>(sn_offset) + pe.strong_name_size >
                    reader.size()) {
                    add_error(report, finding_code::kSnRva,
                              "StrongNameSignature raw range exceeds the "
                              "image size");
                } else if (all_bytes_zero(reader, sn_offset,
                                          pe.strong_name_size)) {
                    add_error(report, finding_code::kSnAllZero,
                              "StrongNameSignature content is all zero "
                              "(delayed-sign placeholder masquerading as a "
                              "signature)");
                }
            }
        }

        // Assembly table PublicKey blob verification.
        if (md.row_counts[kTableAssembly] == 0u) {
            add_error(report, finding_code::kSnPublicKey,
                      "signed assembly must contain an Assembly table row");
        } else if (public_key_blob.empty()) {
            add_error(report, finding_code::kSnPublicKey,
                      "Assembly.PublicKey blob is empty");
        } else {
            const Sha256Digest digest =
                sha256(public_key_blob.data(), public_key_blob.size());
            report->info.has_public_key = true;
            report->info.public_key_sha256 = digest;

            if (policy.enforce_public_key_whitelist) {
                const bool allowed = std::any_of(
                    policy.allowed_public_key_hashes.begin(),
                    policy.allowed_public_key_hashes.end(),
                    [&](const Sha256Digest& trusted) {
                        return trusted == digest;
                    });
                if (!allowed) {
                    add_error(report, finding_code::kSnWhitelist,
                              "Assembly PublicKey SHA-256 is not present in "
                              "the policy whitelist");
                }
            }
        }
    }

    if (policy.require_il_only) {
        if ((pe.cor20_flags & kComImageFlagsIlOnly) == 0u) {
            add_error(report, finding_code::kPolicyIlOnly,
                      "pure-managed policy: COMIMAGE_FLAGS_ILONLY is clear "
                      "(mixed native code)");
        }
        if ((pe.cor20_flags & kComImageFlagsNativeEntryPoint) != 0u) {
            add_error(report, finding_code::kPolicyNativeEntryPoint,
                      "pure-managed policy: COMIMAGE_FLAGS_NATIVE_ENTRYPOINT "
                      "must not be set");
        }
    }
}

}  // namespace detail
}  // namespace dotnet_audit
