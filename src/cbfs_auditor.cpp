#include "cbfs_audit/cbfs_audit.hpp"
#include "cbfs_format.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cbfs_audit {

using detail::alignUpChecked;
using detail::alignUpU32Wrap;
using detail::checkedAddU64;
using detail::intervalsOverlap;
using detail::readBe32;
using detail::readBe64;

namespace {

std::string dec(std::uint64_t value) {
    return std::to_string(value);
}

std::string hex(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

struct Context {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    AuditOptions opt;
    std::uint64_t base = 0;   // Absolute start of the CBFS region.
    std::uint64_t end = 0;    // Exclusive end of the CBFS region (<= size).
    AuditResult result;
    std::set<std::uint64_t> knownHeaders;

    void add(FindingCode code, Severity severity, std::uint64_t offset,
             const std::string& message) {
        result.findings.push_back(Finding{code, severity, offset, message});
    }

    bool readable(std::uint64_t offset, std::size_t length) const {
        return offset <= static_cast<std::uint64_t>(size) &&
               length <= static_cast<std::size_t>(
                             static_cast<std::uint64_t>(size) - offset);
    }
};

struct Candidate {
    std::uint64_t abs_offset;
    HeaderFlavor flavor;
    HeaderDiscoveryMethod method;
};

bool masterMagicAt(const Context& ctx, std::uint64_t abs_offset, HeaderFlavor& flavor) {
    if (!ctx.readable(abs_offset, 4)) {
        return false;
    }
    const std::uint32_t magic = readBe32(ctx.data + abs_offset);
    if (magic == detail::kMasterMagicModern) {
        flavor = HeaderFlavor::ModernLara;
        return true;
    }
    if (magic == detail::kMasterMagicLegacy) {
        flavor = HeaderFlavor::LegacyOrbc;
        return true;
    }
    return false;
}

bool versionAccepted(HeaderFlavor flavor, std::uint32_t version) {
    if (flavor == HeaderFlavor::ModernLara) {
        return version == detail::kModernHeaderVersionV1 ||
               version == detail::kModernHeaderVersionV2;
    }
    return version == detail::kLegacyHeaderVersion1;
}

// Locate the master header, emitting precise findings for pointer/offset
// attack conditions. Returns no candidate when the image cannot be parsed.
std::optional<Candidate> discoverHeader(Context& ctx) {
    const std::uint64_t region_size = ctx.end - ctx.base;
    const AuditOptions& options = ctx.opt;

    // Explicit header offset (also used by API callers and CLI -H/--header-offset).
    if (options.header_offset >= 0) {
        const std::int64_t requested = options.header_offset;
        if (static_cast<std::uint64_t>(requested) > region_size) {
            ctx.add(FindingCode::HeaderOffsetOutOfBounds, Severity::Critical,
                    ctx.base + std::min<std::uint64_t>(static_cast<std::uint64_t>(requested),
                                                      region_size),
                    "explicit master header offset " + hex(static_cast<std::uint64_t>(requested)) +
                        " is outside CBFS region [" + hex(ctx.base) + ", " + hex(ctx.end) + ")");
            return std::nullopt;
        }
        const std::uint64_t abs_offset =
            ctx.base + static_cast<std::uint64_t>(requested);
        if (region_size - static_cast<std::uint64_t>(requested) <
                detail::kMasterHeaderSize ||
            !ctx.readable(abs_offset, detail::kMasterHeaderSize)) {
            ctx.add(FindingCode::HeaderTruncated, Severity::Error, abs_offset,
                    "master header at " + hex(abs_offset) + " is truncated: need 32 bytes");
            return std::nullopt;
        }
        HeaderFlavor flavor = HeaderFlavor::Unknown;
        if (!masterMagicAt(ctx, abs_offset, flavor)) {
            ctx.add(FindingCode::HeaderMagicMismatch, Severity::Critical, abs_offset,
                    "master header magic mismatch at " + hex(abs_offset) +
                        ": expected LARA (0x4C415241) or ORBC (0x4F524243)");
            return std::nullopt;
        }
        const std::uint32_t version = readBe32(ctx.data + abs_offset + 4);
        if (!versionAccepted(flavor, version)) {
            ctx.add(FindingCode::HeaderVersionUnsupported, Severity::Critical,
                    abs_offset + 4,
                    "unsupported CBFS master header version " + hex(version));
            return std::nullopt;
        }
        return Candidate{abs_offset, flavor, HeaderDiscoveryMethod::Explicit};
    }

    const bool allow_pointer =
        options.discovery == AuditOptions::Discovery::Auto ||
        options.discovery == AuditOptions::Discovery::TrailingPointer;
    const bool allow_scan =
        options.discovery == AuditOptions::Discovery::Auto ||
        options.discovery == AuditOptions::Discovery::MagicScan;

    // Trailing master-header pointer: the last 4 bytes of the region hold a
    // pointer to the master header. Two wire conventions are understood:
    //   * a plain region-relative offset (synthetic/relative pointer),
    //   * the legacy x86 top-aligned physical address (ROM mapped at 2^32-size).
    if (allow_pointer && region_size >= 4) {
        const std::uint64_t slot_relative = region_size - 4;
        const std::uint64_t slot_abs = ctx.end - 4;
        const std::uint32_t pointer_value = readBe32(ctx.data + slot_abs);
        ctx.result.header.trailing_pointer_value = pointer_value;
        ctx.result.header.trailing_pointer_slot = slot_abs;

        bool self_reference = false;
        if (pointer_value == static_cast<std::uint32_t>(slot_relative) &&
            slot_relative <= std::numeric_limits<std::uint32_t>::max()) {
            ctx.add(FindingCode::HeaderPointerSelfReference, Severity::Critical, slot_abs,
                    "trailing master-header pointer " + hex(pointer_value) +
                        " points at the pointer word itself (offset " + hex(slot_abs) + ")");
            self_reference = true;
        }

        if (!self_reference) {
            // Convention 1: direct relative offset.
            if (static_cast<std::uint64_t>(pointer_value) < region_size) {
                const std::uint64_t candidate_abs = ctx.base + pointer_value;
                HeaderFlavor flavor = HeaderFlavor::Unknown;
                if (ctx.readable(candidate_abs, detail::kMasterHeaderSize) &&
                    masterMagicAt(ctx, candidate_abs, flavor)) {
                    const std::uint32_t version = readBe32(ctx.data + candidate_abs + 4);
                    if (versionAccepted(flavor, version)) {
                        return Candidate{candidate_abs, flavor,
                                         HeaderDiscoveryMethod::TrailingPointer};
                    }
                    ctx.add(FindingCode::HeaderVersionUnsupported, Severity::Critical,
                            candidate_abs + 4,
                            "pointer-target master header has unsupported version " +
                                hex(version));
                    return std::nullopt;
                }
            }

            // Convention 2: legacy top-aligned absolute address.
            if (region_size <= std::numeric_limits<std::uint32_t>::max()) {
                const std::uint64_t map_base = (1ULL << 32) - region_size;
                const std::uint64_t pointer_as_u64 = pointer_value;
                if (pointer_as_u64 >= map_base && pointer_as_u64 < (1ULL << 32)) {
                    const std::uint64_t relative = pointer_as_u64 - map_base;
                    if (relative == slot_relative) {
                        ctx.add(FindingCode::HeaderPointerSelfReference, Severity::Critical,
                                slot_abs,
                                "legacy trailing pointer resolves to the pointer slot itself");
                    } else if (relative < region_size) {
                        const std::uint64_t candidate_abs = ctx.base + relative;
                        HeaderFlavor flavor = HeaderFlavor::Unknown;
                        if (ctx.readable(candidate_abs, detail::kMasterHeaderSize) &&
                            masterMagicAt(ctx, candidate_abs, flavor)) {
                            const std::uint32_t version =
                                readBe32(ctx.data + candidate_abs + 4);
                            if (versionAccepted(flavor, version)) {
                                return Candidate{candidate_abs, flavor,
                                                 HeaderDiscoveryMethod::TrailingPointer};
                            }
                            ctx.add(FindingCode::HeaderVersionUnsupported, Severity::Critical,
                                    candidate_abs + 4,
                                    "legacy pointer-target header has unsupported version " +
                                        hex(version));
                            return std::nullopt;
                        }
                        // In-range but not a valid header: corrupted pointer,
                        // fall through to the magic scan.
                    } else {
                        ctx.add(FindingCode::HeaderPointerOutOfBounds, Severity::Critical,
                                slot_abs,
                                "legacy trailing pointer " + hex(pointer_value) +
                                    " resolves to region offset " + hex(relative) +
                                    " outside the CBFS region");
                    }
                } else if (pointer_value != 0xFFFFFFFFu && pointer_value != 0u) {
                    // Neither a relative offset nor a top-aligned mapped address.
                    ctx.add(FindingCode::HeaderPointerOutOfBounds, Severity::Critical,
                            slot_abs,
                            "trailing master-header pointer " + hex(pointer_value) +
                                " cannot resolve into the CBFS region");
                }
            }
        }
    }

    // Fallback / primary discovery for header-at-region-start images:
    // scan u32-aligned slots for either master magic.
    if (allow_scan) {
        std::uint64_t bad_version_offset = std::numeric_limits<std::uint64_t>::max();
        std::uint32_t bad_version = 0;
        for (std::uint64_t offset = ctx.base;
             offset + detail::kMasterHeaderSize <= ctx.size; offset += 4) {
            HeaderFlavor flavor = HeaderFlavor::Unknown;
            if (!masterMagicAt(ctx, offset, flavor)) {
                continue;
            }
            const std::uint32_t version = readBe32(ctx.data + offset + 4);
            if (versionAccepted(flavor, version)) {
                return Candidate{offset, flavor, HeaderDiscoveryMethod::MagicScan};
            }
            if (bad_version_offset == std::numeric_limits<std::uint64_t>::max()) {
                bad_version_offset = offset;
                bad_version = version;
            }
        }
        if (bad_version_offset != std::numeric_limits<std::uint64_t>::max()) {
            ctx.add(FindingCode::HeaderVersionUnsupported, Severity::Critical,
                    bad_version_offset + 4,
                    "master header magic found at " + hex(bad_version_offset) +
                        " but version " + hex(bad_version) + " is unsupported");
            return std::nullopt;
        }
    } else if (!allow_pointer && options.header_offset < 0) {
        ctx.add(FindingCode::HeaderNotFound, Severity::Error, ctx.base,
                "MagicScan discovery disabled and no explicit header offset given");
        return std::nullopt;
    }

    ctx.add(FindingCode::HeaderNotFound, Severity::Error, ctx.base,
            "no valid CBFS master header (LARA/ORBC with supported version) found");
    return std::nullopt;
}

void populateHeader(Context& ctx, const Candidate& candidate) {
    MasterHeaderInfo& header = ctx.result.header;
    header.present = true;
    header.flavor = candidate.flavor;
    header.discovery = candidate.method;
    header.image_offset = candidate.abs_offset;
    header.region_base = ctx.base;
    header.region_size = ctx.end - ctx.base;

    const std::uint8_t* p = ctx.data + candidate.abs_offset;
    header.magic = readBe32(p);
    header.version = readBe32(p + 4);
    header.rom_size = readBe32(p + 8);
    header.bootblock_size = readBe32(p + 12);
    header.align = readBe32(p + 16);
    header.first_file_offset = readBe32(p + 20);

    if (header.align == 0) {
        ctx.add(FindingCode::HeaderFieldInvalid, Severity::Error, candidate.abs_offset + 16,
                "master header alignment is zero: aligned traversal is impossible");
    } else if ((header.align & (header.align - 1u)) != 0) {
        ctx.add(FindingCode::HeaderAlignmentNonPowerOfTwo, Severity::Warning,
                candidate.abs_offset + 16,
                "master header alignment " + dec(header.align) + " is not a power of two");
    }

    if (header.rom_size == 0) {
        ctx.add(FindingCode::HeaderFieldInvalid, Severity::Error, candidate.abs_offset + 8,
                "master header rom_size is zero");
    } else if (ctx.base == 0 && ctx.end == ctx.size &&
               static_cast<std::uint64_t>(header.rom_size) != ctx.size) {
        ctx.add(FindingCode::HeaderRomSizeMismatch, Severity::Info,
                candidate.abs_offset + 8,
                "header rom_size " + dec(header.rom_size) + " does not match image size " +
                    dec(ctx.size));
    }

    if (static_cast<std::uint64_t>(header.first_file_offset) >= header.region_size ||
        header.region_size - static_cast<std::uint64_t>(header.first_file_offset) <
            detail::kFileHeaderSize) {
        ctx.add(FindingCode::HeaderFieldInvalid, Severity::Error,
                candidate.abs_offset + 20,
                "header first-file offset " + hex(header.first_file_offset) +
                    " leaves no room for a cbfs_file header inside the region");
    }
}

// CBFS filenames are NUL-terminated and conventionally use '/' as a hierarchy
// separator (e.g. "fallback/romstage"). Only true traversal/escape sequences
// are rejected so legitimate hierarchical names produce no false positives.
bool filenameHasTraversal(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    if (name[0] == '/' || name[0] == '\\') {
        return true;
    }
    if (name.find('\\') != std::string::npos) {
        return true;
    }
    if (name.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(name[0])) && name[1] == ':') {
        return true; // drive-letter prefix such as "C:..."
    }
    std::string segment;
    for (char c : name) {
        if (c == '/' || c == '\\') {
            if (segment == "..") {
                return true;
            }
            segment.clear();
        } else {
            segment.push_back(c);
        }
    }
    return segment == "..";
}

// Parse one cbfs_file header and everything nested in it. All accesses are
// bounds-checked against the supplied image; malformed content never escapes
// as an out-of-bounds read.
FileRecord parseFile(Context& ctx, std::uint64_t position, bool by_chain, bool by_scan) {
    FileRecord record;
    record.header_offset = position;
    record.found_by_chain = by_chain;
    record.found_by_scan = by_scan;

    if (!ctx.readable(position, detail::kFileHeaderSize)) {
        ctx.add(FindingCode::FileHeaderTruncated, Severity::Error, position,
                "cbfs_file fixed header (24 bytes) is truncated at " + hex(position));
        return record;
    }
    const std::uint8_t* header = ctx.data + position;
    if (std::memcmp(header, detail::kFileMagic, sizeof(detail::kFileMagic)) != 0) {
        ctx.add(FindingCode::FileMagicMismatch, Severity::Warning, position,
                "cbfs_file magic \"LARCHIVE\" mismatch at " + hex(position));
        return record;
    }

    record.data_length = readBe32(header + 8);
    record.type = readBe32(header + 12);
    record.attributes_offset = readBe32(header + 16);
    record.data_offset = readBe32(header + 20);

    // Data interval with checked arithmetic plus explicit 32-bit wrap class.
    std::uint64_t data_abs = 0;
    std::uint64_t data_end = 0;
    const bool range_ok =
        checkedAddU64(position, record.data_offset, data_abs) &&
        checkedAddU64(data_abs, record.data_length, data_end);
    record.data_abs = data_abs;
    record.data_end_abs = data_end;

    if (!range_ok) {
        ctx.add(FindingCode::FileRangeWrap, Severity::Critical, position + 20,
                "file header offset + data offset + length arithmetic overflowed");
    } else {
        if (data_end > std::numeric_limits<std::uint32_t>::max()) {
            ctx.add(FindingCode::FileRangeWrap, Severity::Critical, position + 20,
                    "file span end " + hex(data_end) + " exceeds 2^32: the u32 offset "
                    "arithmetic of a naive parser wraps (header=" + hex(position) +
                    ", data_offset=" + dec(record.data_offset) +
                    ", len=" + dec(record.data_length) + ")");
        }
        if (data_abs >= ctx.end || data_end > ctx.end) {
            ctx.add(FindingCode::FileRangeOutOfBounds, Severity::Critical, position + 8,
                    "file data interval [" + hex(data_abs) + ", " + hex(data_end) +
                    ") exceeds CBFS region [" + hex(ctx.base) + ", " + hex(ctx.end) + ")");
        }
    }

    // Filename: NUL must occur inside the declared metadata region.
    const std::uint64_t name_start = position + detail::kFileHeaderSize;
    std::uint64_t metadata_end = 0;
    if (record.data_offset >= detail::kFileHeaderSize) {
        metadata_end = std::min(position + record.data_offset,
                                static_cast<std::uint64_t>(ctx.size));
    }
    const std::uint64_t scan_end =
        metadata_end != 0 ? metadata_end : static_cast<std::uint64_t>(ctx.size);

    bool terminated = false;
    std::uint64_t name_length = 0;
    if (name_start < static_cast<std::uint64_t>(ctx.size)) {
        for (std::uint64_t i = name_start; i < scan_end; ++i) {
            if (ctx.data[i] == 0) {
                terminated = true;
                name_length = i - name_start;
                break;
            }
        }
    }
    record.name_terminated = terminated;
    const std::uint64_t available = scan_end > name_start ? scan_end - name_start : 0;
    const std::uint64_t take = terminated ? std::min(name_length, 256ULL)
                                           : std::min(available, 256ULL);
    if (take > 0) {
        record.name.assign(reinterpret_cast<const char*>(ctx.data + name_start),
                           static_cast<std::size_t>(take));
    }

    if (!terminated) {
        ctx.add(FindingCode::FilenameUnterminated, Severity::Error, name_start,
                "filename starting at " + hex(name_start) +
                    " has no NUL terminator within the file metadata region");
    } else if (filenameHasTraversal(record.name)) {
        ctx.add(FindingCode::FilenamePathTraversal, Severity::Critical, name_start,
                "filename \"" + record.name +
                    "\" contains path traversal / absolute / separator escape characters");
    }

    // Nested attribute chain: packed tag/len TLVs between the filename and data.
    if (record.attributes_offset != 0) {
        const std::uint32_t attr_offset = record.attributes_offset;
        if (attr_offset < detail::kFileHeaderSize) {
            ctx.add(FindingCode::AttributeOffsetInvalid, Severity::Error, position + 16,
                    "attributes_offset " + dec(attr_offset) +
                        " is smaller than the 24-byte file header");
        } else if (record.data_offset != 0 && attr_offset > record.data_offset) {
            ctx.add(FindingCode::AttributeOffsetInvalid, Severity::Error, position + 16,
                    "attributes_offset " + dec(attr_offset) +
                        " points past the file data offset " + dec(record.data_offset));
        } else {
            std::uint64_t attr_position = position + attr_offset;
            std::uint64_t chain_bound =
                record.data_offset >= attr_offset ? position + record.data_offset
                                                  : static_cast<std::uint64_t>(ctx.size);
            chain_bound = std::min(chain_bound, static_cast<std::uint64_t>(ctx.size));
            std::set<std::uint64_t> visited;
            std::uint32_t iterations = 0;

            while (attr_position + detail::kAttributeHeaderSize <= chain_bound) {
                if (++iterations > ctx.opt.max_attribute_records) {
                    ctx.add(FindingCode::AttributeChainCycle, Severity::Critical,
                            attr_position,
                            "attribute chain exceeds " +
                                dec(ctx.opt.max_attribute_records) +
                                " records: cycle or unbounded chain");
                    break;
                }
                if (!visited.insert(attr_position).second) {
                    ctx.add(FindingCode::AttributeChainCycle, Severity::Critical,
                            attr_position,
                            "attribute chain revisits offset " + hex(attr_position));
                    break;
                }

                const std::uint32_t tag = readBe32(ctx.data + attr_position);
                const std::uint32_t length = readBe32(ctx.data + attr_position + 4);

                if (length == 0) {
                    ctx.add(FindingCode::AttributeChainCycle, Severity::Critical,
                            attr_position,
                            "attribute tag " + hex(tag) +
                                " declares length 0: zero-stride self-loop");
                    break;
                }
                if (length < detail::kAttributeHeaderSize) {
                    ctx.add(FindingCode::AttributeLengthInvalid, Severity::Error,
                            attr_position + 4,
                            "attribute length " + dec(length) +
                                " is smaller than the 8-byte tag+len header");
                    break;
                }

                std::uint64_t next_position = 0;
                if (!checkedAddU64(attr_position, length, next_position) ||
                    next_position > static_cast<std::uint64_t>(ctx.size)) {
                    ctx.add(FindingCode::AttributeLengthOutOfRange, Severity::Error,
                            attr_position + 4,
                            "attribute length " + dec(length) + " at " + hex(attr_position) +
                                " extends beyond the image");
                    break;
                }
                if (next_position > chain_bound) {
                    ctx.add(FindingCode::AttributeLengthOutOfRange, Severity::Error,
                            attr_position + 4,
                            "attribute at " + hex(attr_position) + " with length " +
                                dec(length) +
                                " runs past the file metadata bound " + hex(chain_bound));
                    break;
                }
                if (length % detail::kAttributeAlign != 0) {
                    ctx.add(FindingCode::AttributeAlignment, Severity::Warning,
                            attr_position + 4,
                            "attribute length " + dec(length) + " is not a multiple of 4");
                }

                AttributeRecord attribute;
                attribute.offset = attr_position;
                attribute.tag = tag;
                attribute.length = length;
                if (tag == detail::kAttrTagCompression ||
                    tag == detail::kAttrTagCompressionAlt) {
                    attribute.recognized_compression = true;
                    if (length >= 16) {
                        CompressionInfo compression;
                        compression.algorithm = readBe32(ctx.data + attr_position + 8);
                        compression.decompressed_size =
                            readBe32(ctx.data + attr_position + 12);
                        attribute.compression = compression;
                    } else {
                        ctx.add(FindingCode::AttributeTruncated, Severity::Error,
                                attr_position,
                                "COMPRESSION attribute payload is truncated (length=" +
                                    dec(length) + ")");
                    }
                }
                record.attributes.push_back(std::move(attribute));
                attr_position = next_position;
            }
        }
    }

    // Inline cbfs_stage sub-header for stage components.
    if (record.type == detail::kFileTypeStage) {
        if (!ctx.readable(record.data_abs, detail::kStageHeaderSize)) {
            ctx.add(FindingCode::StageHeaderTruncated, Severity::Error,
                    record.data_abs != 0 ? record.data_abs : position + 8,
                    "stage file data does not contain the full 28-byte cbfs_stage header");
        } else {
            const std::uint8_t* stage_bytes = ctx.data + record.data_abs;
            StageInfo stage;
            stage.header_offset = record.data_abs;
            stage.compression = readBe32(stage_bytes);
            stage.entry = readBe64(stage_bytes + 4);
            stage.load = readBe64(stage_bytes + 12);
            stage.length = readBe32(stage_bytes + 20);
            stage.memlen = readBe32(stage_bytes + 24);
            stage.payload_offset = record.data_abs + detail::kStageHeaderSize;

            std::uint64_t stage_end = 0;
            const bool stage_range_ok =
                checkedAddU64(stage.payload_offset, stage.length, stage_end) &&
                stage_end <= record.data_end_abs &&
                stage_end <= static_cast<std::uint64_t>(ctx.size);
            if (!stage_range_ok) {
                ctx.add(FindingCode::StageLengthOutOfRange, Severity::Error,
                        record.data_abs + 20,
                        "cbfs_stage.length=" + dec(stage.length) +
                            " plus 28-byte header exceeds file data length " +
                            dec(record.data_length));
            } else {
                record.stage = stage;
            }

            if (stage.compression > detail::kCompressionZstd) {
                ctx.add(FindingCode::StageCompressionUnknown, Severity::Warning,
                        record.data_abs,
                        "cbfs_stage reports unknown compression algorithm " +
                            dec(stage.compression));
            }
        }
    }

    return record;
}

// Spec-length driven walk with explicit zero-step / backward / loop guards.
void runChainWalk(Context& ctx, const MasterHeaderInfo& header) {
    std::uint64_t current = ctx.base + header.first_file_offset;
    const std::uint32_t alignment = header.align;
    std::set<std::uint64_t> visited;
    std::uint32_t steps = 0;

    while (true) {
        if (++steps > ctx.opt.max_files) {
            ctx.add(FindingCode::WalkLoopLimit, Severity::Critical, current,
                    "file walk exceeded max_files=" + dec(ctx.opt.max_files) +
                        " iterations; possible infinite traversal");
            return;
        }
        if (current >= ctx.end) {
            return;
        }
        if (!visited.insert(current).second) {
            ctx.add(FindingCode::WalkLoopLimit, Severity::Critical, current,
                    "file walk revisits header offset " + hex(current));
            return;
        }
        if (!ctx.readable(current, detail::kFileHeaderSize)) {
            ctx.add(FindingCode::FileHeaderTruncated, Severity::Error, current,
                    "walk reached truncated cbfs_file header at " + hex(current));
            return;
        }
        const std::uint8_t* file_header = ctx.data + current;
        if (std::memcmp(file_header, detail::kFileMagic,
                        sizeof(detail::kFileMagic)) != 0) {
            // Normal chain termination at free/padding space in well-formed
            // images; reported as a warning so corruption is still visible.
            ctx.add(FindingCode::FileMagicMismatch, Severity::Warning, current,
                    "aligned walk slot " + hex(current) +
                        " lacks LARCHIVE magic; length chain terminates");
            return;
        }

        FileRecord record = parseFile(ctx, current, true, false);
        ctx.result.files.push_back(std::move(record));
        ctx.knownHeaders.insert(current);

        const std::uint32_t file_offset = readBe32(file_header + 20);
        const std::uint32_t file_length = readBe32(file_header + 8);
        std::uint64_t span_end = 0;
        const std::uint64_t delta =
            static_cast<std::uint64_t>(file_offset) + file_length;
        if (!checkedAddU64(current, delta, span_end)) {
            ctx.add(FindingCode::FileRangeWrap, Severity::Critical, current,
                    "walk span arithmetic overflowed");
            return;
        }

        std::uint64_t next = 0;
        if (!alignUpChecked(span_end, alignment, next)) {
            return; // alignment==0 already reported as a header field error.
        }

        // Emulate the uint32 arithmetic used by many legacy parsers to detect
        // zero strides and backward regressions before they become live loops.
        if (current <= std::numeric_limits<std::uint32_t>::max()) {
            const std::uint32_t current32 = static_cast<std::uint32_t>(current);
            const std::uint32_t raw32 = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(current32) + file_offset + file_length) &
                0xFFFFFFFFULL);
            const std::uint32_t next32 = alignUpU32Wrap(raw32, alignment);
            if (next32 <= current32) {
                if (next32 == current32) {
                    ctx.add(FindingCode::WalkZeroStep, Severity::Critical, current,
                            "alignment step at " + hex(current) +
                                " has zero advance (u32 next=" + hex(next32) + ")");
                } else {
                    ctx.add(FindingCode::WalkBackward, Severity::Critical, current,
                            "u32 walk step regresses " + hex(current32) + " -> " +
                                hex(next32) + " (wrapping offset arithmetic)");
                }
                return;
            }
        }

        if (next <= current) {
            ctx.add(FindingCode::WalkZeroStep, Severity::Critical, current,
                    "spec alignment step does not advance: next=" + hex(next));
            return;
        }
        if (next > ctx.end) {
            return; // Next aligned slot is beyond the region: walk complete.
        }
        current = next;
    }
}

// Independent aligned-slot scan guarantees every LARCHIVE header is seen even
// when a malicious length derails the length-driven chain (needed to detect
// aliased/overlapping entries hidden inside another file's range).
void runSlotScan(Context& ctx) {
    const std::uint32_t alignment = ctx.result.header.align;
    if (alignment == 0) {
        return;
    }
    std::uint64_t position = ctx.base;
    while (ctx.readable(position, detail::kFileHeaderSize)) {
        if (!ctx.knownHeaders.count(position) &&
            std::memcmp(ctx.data + position, detail::kFileMagic,
                        sizeof(detail::kFileMagic)) == 0) {
            FileRecord record = parseFile(ctx, position, false, true);
            ctx.result.files.push_back(std::move(record));
            ctx.knownHeaders.insert(position);
        }
        if (position > ctx.end - alignment) {
            break;
        }
        position += alignment;
    }
}

struct Interval {
    std::uint64_t start;
    std::uint64_t end;
    std::uint64_t owner_header;
    std::string label;
    const char* kind;
};

// Pairwise physical-interval overlap detection across files and stage payloads.
void analyzeOverlaps(Context& ctx) {
    std::vector<Interval> intervals;
    intervals.reserve(ctx.result.files.size() * 2);

    for (const FileRecord& file : ctx.result.files) {
        if (file.data_end_abs > file.data_abs &&
            file.data_end_abs <= static_cast<std::uint64_t>(ctx.size)) {
            intervals.push_back({file.data_abs, file.data_end_abs, file.header_offset,
                                 file.name, "file-data"});
        }
        if (file.stage) {
            const StageInfo& stage = *file.stage;
            std::uint64_t stage_end = 0;
            if (checkedAddU64(stage.payload_offset, stage.length, stage_end) &&
                stage_end <= static_cast<std::uint64_t>(ctx.size)) {
                intervals.push_back({stage.payload_offset, stage_end, file.header_offset,
                                     file.name + ":stage", "stage-payload"});
            }
        }
    }

    std::size_t reported = 0;
    for (std::size_t i = 0; i < intervals.size(); ++i) {
        for (std::size_t j = i + 1; j < intervals.size(); ++j) {
            const Interval& a = intervals[i];
            const Interval& b = intervals[j];
            if (a.owner_header == b.owner_header) {
                continue; // Stage payload is naturally inside its own file data.
            }
            if (!intervalsOverlap(a.start, a.end, b.start, b.end)) {
                continue;
            }
            if (reported >= 64) {
                ctx.add(FindingCode::PayloadOverlap, Severity::Critical,
                        std::min(a.start, b.start),
                        "more than 64 overlapping payload intervals; further pairs suppressed");
                return;
            }
            ++reported;
            ctx.add(FindingCode::PayloadOverlap, Severity::Critical,
                    std::min(a.start, b.start),
                    "physical interval overlap (code/data aliasing): " +
                        std::string(a.kind) + " \"" + a.label + "\" [" + hex(a.start) + ", " +
                        hex(a.end) + ") overlaps " + b.kind + " \"" + b.label + "\" [" +
                        hex(b.start) + ", " + hex(b.end) + ")");
        }
    }
}

bool expansionExceedsBudget(std::uint64_t declared, std::uint64_t physical,
                            std::uint64_t budget, std::uint64_t absolute_cap) {
    if (absolute_cap != 0 && declared > absolute_cap) {
        return true;
    }
    if (physical == 0) {
        return declared != 0;
    }
    if (budget == 0) {
        return declared > physical; // Budget 0 means any expansion is suspicious.
    }
    if (budget > std::numeric_limits<std::uint64_t>::max() / physical) {
        return true; // budget*physical would overflow: any u32 declared is over budget.
    }
    return declared > budget * physical;
}

// Firmware decompression-bomb detection: declared output versus physical bytes.
void analyzeCompressionBombs(Context& ctx) {
    const std::uint64_t budget = ctx.opt.max_expansion_ratio;
    const std::uint64_t absolute_cap = ctx.opt.max_decompressed_size;

    for (const FileRecord& file : ctx.result.files) {
        for (const AttributeRecord& attribute : file.attributes) {
            if (!attribute.compression) {
                continue;
            }
            const CompressionInfo& compression = *attribute.compression;
            if (compression.algorithm == detail::kCompressionNone) {
                continue;
            }
            if (expansionExceedsBudget(compression.decompressed_size, file.data_length,
                                       budget, absolute_cap)) {
                ctx.add(FindingCode::CompressionBomb, Severity::Critical,
                        attribute.offset + 8,
                        "compression attribute on file \"" + file.name +
                            "\" declares decompressed size " +
                            dec(compression.decompressed_size) + " against " +
                            dec(file.data_length) + " physical payload bytes; ratio budget " +
                            dec(budget) + " exceeded (firmware decompression bomb)");
            }
        }

        if (file.stage && file.stage->compression != detail::kCompressionNone) {
            const StageInfo& stage = *file.stage;
            if (expansionExceedsBudget(stage.memlen, stage.length, budget, absolute_cap)) {
                ctx.add(FindingCode::CompressionBomb, Severity::Critical,
                        stage.header_offset + 24,
                        "cbfs_stage on file \"" + file.name + "\" declares memlen " +
                            dec(stage.memlen) + " against stage payload length " +
                            dec(stage.length) + "; expansion ratio budget " + dec(budget) +
                            " exceeded (firmware decompression bomb)");
            }
        }
    }
}

} // namespace

AuditResult auditBytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options) {
    Context ctx;
    ctx.data = data;
    ctx.size = size;
    ctx.opt = options;
    ctx.result.image_size = size;

    ctx.base = options.region_base;
    if (options.region_size == 0) {
        ctx.end = static_cast<std::uint64_t>(size);
    } else if (!checkedAddU64(options.region_base, options.region_size, ctx.end)) {
        ctx.result.findings.push_back(
            {FindingCode::HeaderOffsetOutOfBounds, Severity::Error, options.region_base,
             "audit region base+size overflowed 64-bit address arithmetic"});
        ctx.result.accepted = false;
        return std::move(ctx.result);
    }

    if (ctx.base > static_cast<std::uint64_t>(size) ||
        ctx.end > static_cast<std::uint64_t>(size) || ctx.end < ctx.base) {
        ctx.result.findings.push_back(
            {FindingCode::HeaderOffsetOutOfBounds, Severity::Error, ctx.base,
             "audit CBFS region [" + hex(ctx.base) + ", " + hex(ctx.end) +
                 ") is outside the " + dec(size) + "-byte image"});
        ctx.result.accepted = false;
        return std::move(ctx.result);
    }

    const std::optional<Candidate> candidate = discoverHeader(ctx);
    if (candidate.has_value()) {
        populateHeader(ctx, *candidate);
        const MasterHeaderInfo& header = ctx.result.header;
        if (header.align != 0 &&
            static_cast<std::uint64_t>(header.first_file_offset) < header.region_size &&
            header.region_size -
                    static_cast<std::uint64_t>(header.first_file_offset) >=
                detail::kFileHeaderSize) {
            runChainWalk(ctx, header);
            runSlotScan(ctx);
            analyzeOverlaps(ctx);
            analyzeCompressionBombs(ctx);
        }
    }

    std::sort(ctx.result.findings.begin(), ctx.result.findings.end(),
              [](const Finding& a, const Finding& b) {
                  if (a.offset != b.offset) {
                      return a.offset < b.offset;
                  }
                  return static_cast<std::uint32_t>(a.code) <
                         static_cast<std::uint32_t>(b.code);
              });

    ctx.result.accepted = !ctx.result.hasBlockers();
    return std::move(ctx.result);
}

} // namespace cbfs_audit
