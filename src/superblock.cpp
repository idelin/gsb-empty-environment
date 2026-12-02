#include "jfsverify/superblock.hpp"

#include <array>
#include <cstring>
#include <sstream>

namespace jfsverify {

namespace {

bool is_power_of_two(std::uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

std::string hex_magic(const std::uint8_t magic[4]) {
    std::ostringstream out;
    out << static_cast<int>(magic[0]) << ' ' << static_cast<int>(magic[1])
        << ' ' << static_cast<int>(magic[2]) << ' ' << static_cast<int>(magic[3]);
    return out.str();
}

}  // namespace

bool parse_superblock(const ImageView& image, std::size_t offset,
                      const char* label, SuperblockInfo& info, Report& report) {
    info = SuperblockInfo{};
    info.offset = offset;

    std::string context = std::string(label) + " @byte offset " +
                          std::to_string(offset);

    if (image.size() < offset || image.size() - offset < kSbRequiredSize) {
        report.error(IssueCode::SbTruncated,
                     "superblock region is truncated (need " +
                         std::to_string(kSbRequiredSize) + " bytes)",
                     context);
        return false;
    }

    if (!image.read_bytes(offset + kSbOffMagic, info.magic, 4)) {
        report.error(IssueCode::SbTruncated, "cannot read s_magic", context);
        return false;
    }

    info.magic_valid =
        info.magic[0] == kJfsMagic[0] && info.magic[1] == kJfsMagic[1] &&
        info.magic[2] == kJfsMagic[2] && info.magic[3] == kJfsMagic[3];

    if (!info.magic_valid) {
        report.error(IssueCode::SbMagicInvalid,
                     "bad JFS magic bytes {" + hex_magic(info.magic) +
                         "}, expected \"JFS1\" (0x4A 0x46 0x53 0x31)",
                     context);
        return false;
    }

    if (!image.get_le32(offset + kSbOffVersion, info.version) ||
        !image.get_le64(offset + kSbOffSize, info.size_blocks) ||
        !image.get_le32(offset + kSbOffBsize, info.block_size) ||
        !image.get_le16(offset + kSbOffL2Bsize, info.l2_block_size) ||
        !image.get_le16(offset + kSbOffL2Bfactor, info.l2_block_factor) ||
        !image.get_le32(offset + kSbOffPbsize, info.physical_block_size) ||
        !image.get_le16(offset + kSbOffL2Pbsize,
                        info.l2_physical_block_size) ||
        !image.get_le32(offset + kSbOffAgsize, info.ag_size)) {
        report.error(IssueCode::SbTruncated,
                     "cannot decode core superblock fields", context);
        return false;
    }

    bool geometry_valid = true;

    if (info.version != kJfsVersion) {
        report.warning(IssueCode::SbFieldInvalid,
                       "unexpected s_version=" + std::to_string(info.version) +
                           " (expected " + std::to_string(kJfsVersion) + ")",
                       context);
    }

    if (!is_power_of_two(info.block_size) || info.block_size < 512U ||
        info.block_size > 65536U) {
        report.error(IssueCode::SbFieldInvalid,
                     "s_bsize=" + std::to_string(info.block_size) +
                         " is not a supported power-of-two block size",
                     context);
        geometry_valid = false;
    } else {
        const int expected_l2 = floor_log2(info.block_size);
        if (static_cast<int>(info.l2_block_size) != expected_l2) {
            report.error(IssueCode::SbFieldInvalid,
                         "s_l2bsize=" + std::to_string(info.l2_block_size) +
                             " inconsistent with s_bsize=" +
                             std::to_string(info.block_size) +
                             " (expected log2=" + std::to_string(expected_l2) +
                             ")",
                         context);
            geometry_valid = false;
        }
        if (info.physical_block_size != 0 &&
            is_power_of_two(info.physical_block_size)) {
            const int expected_factor =
                floor_log2(info.block_size / info.physical_block_size);
            if (static_cast<int>(info.l2_block_factor) != expected_factor) {
                report.warning(IssueCode::SbFieldInvalid,
                               "s_l2bfactor=" +
                                   std::to_string(info.l2_block_factor) +
                                   " inconsistent with s_bsize/s_pbsize",
                               context);
            }
        }
    }

    if (info.size_blocks == 0) {
        report.error(IssueCode::SbFieldInvalid,
                     "s_size is zero (aggregate has no blocks)", context);
        geometry_valid = false;
    }

    if (info.ag_size == 0) {
        report.error(IssueCode::SbFieldInvalid,
                     "s_agsize is zero (allocation group size invalid)",
                     context);
        geometry_valid = false;
    } else if (info.size_blocks > 0 && info.ag_size > info.size_blocks) {
        report.warning(IssueCode::SbFieldInvalid,
                       "s_agsize=" + std::to_string(info.ag_size) +
                           " exceeds s_size=" +
                           std::to_string(info.size_blocks),
                       context);
    }

    return geometry_valid;
}

std::uint32_t verify_superblocks(const ImageView& image,
                                 const SuperblockLayout& layout,
                                 std::uint32_t fallback_block_size,
                                 SuperblockInfo& primary, Report& report) {
    const bool primary_valid =
        parse_superblock(image, layout.primary_offset, "primary superblock",
                         primary, report);

    SuperblockInfo backup;
    bool backup_parsed = false;
    if (layout.require_backup) {
        backup_parsed = parse_superblock(image, layout.backup_offset,
                                        "backup superblock", backup, report);
        if (!backup_parsed) {
            // parse_superblock already emitted the detailed error.  Promote
            // the high-level condition to a dedicated code when the backup
            // copy is entirely absent/unreadable.
            const std::string ctx =
                "backup superblock @byte offset " +
                std::to_string(layout.backup_offset);
            if (!report.has_code_with_context(IssueCode::SbMagicInvalid, ctx) &&
                !report.has_code_with_context(IssueCode::SbTruncated, ctx)) {
                report.error(IssueCode::SbBackupMissing,
                             "backup superblock could not be verified", ctx);
            }
        } else if (primary_valid) {
            struct Field {
                const char* name;
                std::uint64_t primary_value;
                std::uint64_t backup_value;
            };
            const Field fields[] = {
                {"s_bsize", primary.block_size, backup.block_size},
                {"s_l2bsize", primary.l2_block_size, backup.l2_block_size},
                {"s_size", primary.size_blocks, backup.size_blocks},
                {"s_agsize", primary.ag_size, backup.ag_size},
                {"s_version", primary.version, backup.version},
            };
            for (const Field& field : fields) {
                if (field.primary_value != field.backup_value) {
                    report.error(
                        IssueCode::SbBackupMismatch,
                        "backup superblock field " + std::string(field.name) +
                            " differs from primary: primary=" +
                            std::to_string(field.primary_value) +
                            " backup=" + std::to_string(field.backup_value),
                        "primary @0x" +
                            [&] {
                                std::ostringstream o;
                                o << std::hex << layout.primary_offset;
                                return o.str();
                            }() +
                            " vs backup @0x" +
                            [&] {
                                std::ostringstream o;
                                o << std::hex << layout.backup_offset;
                                return o.str();
                            }());
                }
            }
            if (std::memcmp(primary.magic, backup.magic, 4) != 0) {
                report.error(IssueCode::SbBackupMismatch,
                             "backup superblock magic differs from primary",
                             "superblock comparison");
            }
        }
    }

    if (primary_valid && is_power_of_two(primary.block_size) &&
        primary.block_size >= 512U) {
        return primary.block_size;
    }
    return fallback_block_size;
}

std::string describe_superblock(const SuperblockInfo& info) {
    std::ostringstream out;
    out << "JFS superblock @0x" << std::hex << info.offset << std::dec
        << ": magic=\"" << kJfsMagic[0] << kJfsMagic[1] << kJfsMagic[2]
        << kJfsMagic[3] << "\" version=" << info.version
        << " s_size=" << info.size_blocks << " blocks"
        << " s_bsize=" << info.block_size
        << " (l2=" << info.l2_block_size << ')'
        << " s_agsize=" << info.ag_size;
    return out.str();
}

}  // namespace jfsverify
