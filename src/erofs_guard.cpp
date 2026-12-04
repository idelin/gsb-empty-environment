#include "erofs_guard/erofs_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace erofs_guard {
namespace {

using Byte = std::uint8_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

bool multiply_overflow(u64 left, u64 right, u64& result) {
    if (left != 0 && right > std::numeric_limits<u64>::max() / left) {
        return true;
    }
    result = left * right;
    return false;
}

u64 ceil_div(u64 value, u64 divisor) {
    if (value == 0) {
        return 0;
    }
    if (value > std::numeric_limits<u64>::max() - (divisor - 1)) {
        return std::numeric_limits<u64>::max();
    }
    return (value + divisor - 1) / divisor;
}

void put_le32(std::vector<Byte>& buffer, std::size_t offset, u32 value) {
    for (int i = 0; i < 4; ++i) {
        buffer[offset + static_cast<std::size_t>(i)] =
            static_cast<Byte>((value >> (8 * i)) & 0xffU);
    }
}

class ByteReader {
public:
    explicit ByteReader(const std::vector<Byte>& image) : image_(image) {}

    bool in_range(u64 offset, u64 length) const {
        const u64 size = static_cast<u64>(image_.size());
        return offset <= size && length <= size - offset;
    }

    Byte at(u64 offset) const {
        return image_[static_cast<std::size_t>(offset)];
    }

    u16 le16(u64 offset) const {
        return static_cast<u16>(at(offset)) |
               static_cast<u16>(static_cast<u16>(at(offset + 1)) << 8);
    }

    u32 le32(u64 offset) const {
        return static_cast<u32>(at(offset)) |
               (static_cast<u32>(at(offset + 1)) << 8) |
               (static_cast<u32>(at(offset + 2)) << 16) |
               (static_cast<u32>(at(offset + 3)) << 24);
    }

    u64 le64(u64 offset) const {
        u64 value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<u64>(at(offset + static_cast<u64>(i))) << (8 * i);
        }
        return value;
    }

private:
    const std::vector<Byte>& image_;
};

void add_finding(ScanReport& report,
                FindingCode code,
                Severity severity,
                std::string message,
                u64 offset = 0,
                u64 detail = 0) {
    report.findings.push_back(Finding{
        code,
        severity,
        finding_code_name(code),
        std::move(message),
        offset,
        detail,
    });
}

std::string escape_json(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 2);
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char hex[7];
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(ch));
                    result += hex;
                } else {
                    result.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return result;
}

struct SuperblockInfo {
    bool geometry_valid = false;
    u32 magic = 0;
    u32 stored_checksum = 0;
    u32 feature_compat = 0;
    u8 block_bits = 0;
    u8 sb_extslots = 0;
    u16 root_nid = 0;
    u32 blocks = 0;
    u32 meta_blkaddr = 0;
    u32 xattr_blkaddr = 0;
    u32 feature_incompat = 0;
    u16 available_compr_algs = 0;
    u64 block_size = 0;
    u64 filesystem_bytes = 0;
    u64 meta_offset = 0;
};

struct InodeInfo {
    u64 nid = 0;
    u64 offset = 0;
    bool parsed = false;
    u16 format = 0;
    u8 version = 0;
    InodeLayout layout = InodeLayout::Invalid;
    u64 record_size = 32;
    u16 xattr_icount = 0;
    u64 xattr_bytes = 0;
    u16 mode = 0;
    u16 nlink = 0;
    u64 size = 0;
    u32 compact_size = 0;
    u32 i_u0 = 0;
    u32 i_u1 = 0;
};

struct DirEntryRecord {
    u64 nid = 0;
    u16 nameoff = 0;
    u8 file_type = 0;
    u64 block_offset = 0;
    u64 dirent_offset = 0;
    std::string name;
    bool name_safe = false;
};

struct DirectorySnapshot {
    InodeInfo inode;
    std::vector<DirEntryRecord> entries;
};

struct VisitFrame {
    DirectorySnapshot directory;
    u64 depth = 0;
    std::string path;
    std::size_t cursor = 0;
};

class Scanner {
public:
    Scanner(const std::vector<Byte>& image, const ScanOptions& options, ScanReport& report)
        : image_(image), reader_(image), options_(options), report_(report) {}

    ScanReport run() {
        report_.stats.image_bytes = static_cast<u64>(image_.size());

        if (image_.size() < kSuperblockOffset) {
            add_finding(report_, FindingCode::ImageTooShort, Severity::Critical,
                        "image is shorter than EROFS superblock offset 1024",
                        0, image_.size());
            return report_;
        }
        if (image_.size() < kSuperblockOffset + kSuperblockSize) {
            add_finding(report_, FindingCode::SuperblockTruncated, Severity::Critical,
                        "EROFS superblock requires 128 bytes at offset 1024",
                        kSuperblockOffset, image_.size() - kSuperblockOffset);
            return report_;
        }

        parse_superblock();
        if (!super_.geometry_valid) {
            return report_;
        }

        report_.stats.block_size_bits = super_.block_bits;
        report_.stats.block_size = super_.block_size;
        report_.stats.block_count = super_.blocks;
        report_.stats.root_nid = super_.root_nid;
        report_.stats.filesystem_bytes = super_.filesystem_bytes;

        scan_directory_tree();
        return report_;
    }

private:
    const std::vector<Byte>& image_;
    ByteReader reader_;
    const ScanOptions& options_;
    ScanReport& report_;
    SuperblockInfo super_;
    std::unordered_map<u64, InodeInfo> inode_cache_;
    std::unordered_set<u64> visited_directories_;
    std::vector<u64> active_directory_stack_;

    bool fs_range(u64 offset, u64 length) const {
        return offset <= super_.filesystem_bytes &&
               length <= super_.filesystem_bytes - offset &&
               reader_.in_range(offset, length);
    }

    u64 block_byte_offset(u32 block) const {
        u64 offset = 0;
        multiply_overflow(static_cast<u64>(block), super_.block_size, offset);
        return offset;
    }

    bool block_address_valid(u32 block) const {
        return block < super_.blocks;
    }

    void parse_superblock() {
        const u64 base = kSuperblockOffset;
        super_.magic = reader_.le32(base + 0);
        super_.stored_checksum = reader_.le32(base + 4);
        super_.feature_compat = reader_.le32(base + 8);
        super_.block_bits = reader_.at(base + 12);
        super_.sb_extslots = reader_.at(base + 13);
        super_.root_nid = reader_.le16(base + 14);
        super_.blocks = reader_.le32(base + 32);
        super_.meta_blkaddr = reader_.le32(base + 36);
        super_.xattr_blkaddr = reader_.le32(base + 40);
        super_.feature_incompat = reader_.le32(base + 76);
        super_.available_compr_algs = reader_.le16(base + 80);

        if (super_.magic != kErofsMagic) {
            add_finding(report_, FindingCode::BadMagic, Severity::Critical,
                         "invalid EROFS superblock magic; expected 0xE0F5E1E2",
                         base, super_.magic);
        }

        if (super_.block_bits < kMinBlockBits || super_.block_bits > kMaxBlockBits) {
            add_finding(report_, FindingCode::InvalidBlockBits, Severity::Critical,
                        "blkszbits must be in [9, 16]",
                        base + 12, super_.block_bits);
        } else {
            super_.block_size = 1ULL << super_.block_bits;
        }

        bool overflow = false;
        if (super_.block_size != 0) {
            overflow = multiply_overflow(static_cast<u64>(super_.blocks),
                                         super_.block_size,
                                         super_.filesystem_bytes);
            if (overflow) {
                add_finding(report_, FindingCode::BlockCountOverflow, Severity::Critical,
                            "blocks * (1 << blkszbits) overflows uint64",
                            base + 32, super_.blocks);
            } else if (super_.filesystem_bytes > image_.size()) {
                add_finding(report_, FindingCode::FilesystemSizeExceedsImage,
                            Severity::Critical,
                            "superblock filesystem length exceeds captured image length",
                            base + 32, super_.filesystem_bytes);
            }
        }

        if (super_.meta_blkaddr >= super_.blocks) {
            add_finding(report_, FindingCode::MetaBlockOutOfRange, Severity::Critical,
                        "meta_blkaddr is outside [0, blocks)",
                        base + 36, super_.meta_blkaddr);
        }
        if (super_.xattr_blkaddr >= super_.blocks) {
            add_finding(report_, FindingCode::XattrBlockOutOfRange, Severity::Critical,
                        "xattr_blkaddr is outside [0, blocks)",
                        base + 40, super_.xattr_blkaddr);
        }

        if (options_.verify_superblock_checksum &&
            (super_.feature_compat & kFeatureCompatSuperChecksum) != 0) {
            verify_superblock_crc(base);
        }

        if (super_.block_bits >= kMinBlockBits && super_.block_bits <= kMaxBlockBits &&
            !overflow && super_.magic == kErofsMagic) {
            u64 meta_offset = 0;
            if (!multiply_overflow(static_cast<u64>(super_.meta_blkaddr),
                                   super_.block_size, meta_offset)) {
                super_.meta_offset = meta_offset;
                super_.geometry_valid = true;
            } else {
                add_finding(report_, FindingCode::MetaBlockOutOfRange, Severity::Critical,
                            "meta_blkaddr byte offset overflows uint64",
                            base + 36, super_.meta_blkaddr);
            }
        }
    }

    void verify_superblock_crc(u64 base) {
        std::vector<Byte> checksum_block(image_.begin() + static_cast<std::ptrdiff_t>(base),
                                         image_.begin() + static_cast<std::ptrdiff_t>(base +
                                                                                    kSuperblockSize));
        put_le32(checksum_block, 4, 0);
        const u32 expected = crc32c_castagnoli(checksum_block.data(), checksum_block.size());
        if (expected != super_.stored_checksum) {
            std::ostringstream message;
            message << "CRC32C superblock checksum mismatch: stored=0x" << std::hex
                    << super_.stored_checksum << " calculated=0x" << expected;
            add_finding(report_, FindingCode::SuperblockCrcMismatch, Severity::Error,
                        message.str(), base + 4, super_.stored_checksum);
        }
    }

    InodeInfo audit_inode(u64 nid, const std::string& path) {
        auto cached = inode_cache_.find(nid);
        if (cached != inode_cache_.end()) {
            return cached->second;
        }

        InodeInfo inode;
        inode.nid = nid;

        u64 slot_offset = 0;
        bool offset_overflow = multiply_overflow(nid, 32ULL, slot_offset);
        u64 inode_offset = 0;
        if (!offset_overflow) {
            offset_overflow = add_overflow_u64(super_.meta_offset, slot_offset, inode_offset);
        }
        inode.offset = inode_offset;

        if (offset_overflow || !reader_.in_range(inode_offset, 32)) {
            add_finding(report_, FindingCode::InodeSlotOutOfRange, Severity::Critical,
                        "inode NID slot formula meta_offset + nid*32 is outside image",
                        inode_offset, nid);
            inode_cache_.emplace(nid, inode);
            return inode;
        }

        inode.parsed = true;
        ++report_.stats.inodes_audited;

        inode.format = reader_.le16(inode_offset + 0);
        inode.xattr_icount = reader_.le16(inode_offset + 2);
        inode.mode = reader_.le16(inode_offset + 4);
        inode.nlink = reader_.le16(inode_offset + 6);
        inode.compact_size = reader_.le32(inode_offset + 8);
        inode.i_u0 = reader_.le32(inode_offset + 16);
        inode.i_u1 = reader_.le32(inode_offset + 20);

        if ((inode.format & ~0x000fU) != 0) {
            add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Error,
                        "reserved bits set in i_format",
                        inode_offset, inode.format);
        }

        inode.version = static_cast<u8>(inode.format & 0x01U);
        const u8 layout_value = static_cast<u8>((inode.format >> 1) & 0x07U);
        switch (layout_value) {
            case 0: inode.layout = InodeLayout::FlatPlain; break;
            case 1: inode.layout = InodeLayout::CompressedFull; break;
            case 2: inode.layout = InodeLayout::FlatInline; break;
            case 3: inode.layout = InodeLayout::CompressedCompact; break;
            case 4: inode.layout = InodeLayout::ChunkBased; break;
            default:
                inode.layout = InodeLayout::Invalid;
                add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Critical,
                            "i_format data layout 5..7 is reserved/unsupported",
                            inode_offset + 0, layout_value);
                break;
        }

        inode.record_size = (inode.version == 1) ? 64 : 32;
        if (inode.version == 1 && !reader_.in_range(inode_offset, 64)) {
            add_finding(report_, FindingCode::InodeSlotOutOfRange, Severity::Critical,
                        "extended inode requires 64 bytes in its NID slot",
                        inode_offset, nid);
            inode_cache_.emplace(nid, inode);
            return inode;
        }

        inode.size = (inode.version == 1)
                         ? reader_.le64(inode_offset + 8)
                         : static_cast<u64>(inode.compact_size);
        inode.xattr_bytes = static_cast<u64>(inode.xattr_icount) * 4ULL;
        const u64 xattr_offset = inode_offset + inode.record_size;
        if (inode.xattr_bytes != 0 &&
            !fs_range(xattr_offset, inode.xattr_bytes)) {
            add_finding(report_, FindingCode::XattrRegionOutOfRange, Severity::Critical,
                        "inline xattr region extends beyond filesystem/image",
                        xattr_offset, inode.xattr_bytes);
        }

        audit_inode_data(inode, path);
        inode_cache_.emplace(nid, inode);
        return inode;
    }

    static bool add_overflow_u64(u64 left, u64 right, u64& result) {
        if (left > std::numeric_limits<u64>::max() - right) {
            return true;
        }
        result = left + right;
        return false;
    }

    void audit_block_span(u32 start_block, u64 block_count, FindingCode code,
                          const std::string& path, u64 metadata_offset) {
        if (block_count == 0) {
            return;
        }
        if (start_block >= super_.blocks) {
            add_finding(report_, code, Severity::Critical,
                        "data start block is outside filesystem block range: " + path,
                        metadata_offset, start_block);
            return;
        }
        u64 end_block = 0;
        if (add_overflow_u64(static_cast<u64>(start_block), block_count, end_block) ||
            end_block > super_.blocks) {
            add_finding(report_, code, Severity::Critical,
                        "data block span crosses end of filesystem: " + path,
                        metadata_offset, start_block);
            return;
        }
        const u64 byte_offset = block_byte_offset(start_block);
        u64 byte_length = 0;
        if (multiply_overflow(block_count, super_.block_size, byte_length) ||
            !fs_range(byte_offset, byte_length)) {
            add_finding(report_, code, Severity::Critical,
                        "data block span is outside captured image: " + path,
                        byte_offset, block_count);
        }
    }

    void audit_inode_data(const InodeInfo& inode, const std::string& path) {
        switch (inode.layout) {
            case InodeLayout::FlatPlain: {
                const u64 blocks_needed = ceil_div(inode.size, super_.block_size);
                audit_block_span(inode.i_u0, blocks_needed,
                                 FindingCode::DataBlockOutOfRange, path, inode.offset + 16);
                break;
            }
            case InodeLayout::FlatInline: {
                const u64 inline_offset = inode.offset + inode.record_size + inode.xattr_bytes;
                if (!reader_.in_range(inline_offset, inode.size)) {
                    add_finding(report_, FindingCode::DataBlockOutOfRange, Severity::Critical,
                                "tail-inline data region is outside image: " + path,
                                inline_offset, inode.size);
                }
                if (inode.size > 0) {
                    const u64 leading_bytes = (inode.size - 1) & ~(super_.block_size - 1);
                    const u64 leading_blocks = leading_bytes / super_.block_size;
                    audit_block_span(inode.i_u0, leading_blocks,
                                     FindingCode::DataBlockOutOfRange, path,
                                     inode.offset + 16);
                }
                break;
            }
            case InodeLayout::ChunkBased:
                audit_chunk_inode(inode, path);
                break;
            case InodeLayout::CompressedFull:
            case InodeLayout::CompressedCompact:
                audit_compressed_inode(inode, path);
                break;
            case InodeLayout::Invalid:
                break;
        }
    }

    void audit_chunk_inode(const InodeInfo& inode, const std::string& path) {
        const u16 chunk_format = reader_.le16(inode.offset + 16);
        if ((chunk_format & ~0x007fU) != 0) {
            add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Error,
                        "reserved chunk format bits are set: " + path,
                        inode.offset + 16, chunk_format);
        }
        const u8 chunk_bits_delta = static_cast<u8>(chunk_format & 0x001fU);
        const bool indexed = (chunk_format & 0x0020U) != 0;
        const u64 chunk_bits = static_cast<u64>(super_.block_bits) + chunk_bits_delta;
        const u64 chunk_size = 1ULL << chunk_bits;
        const u64 chunk_count = ceil_div(inode.size, chunk_size);
        const std::size_t entry_size = indexed ? 8U : 4U;
        const u64 array_offset = inode.offset + inode.record_size + inode.xattr_bytes;
        u64 array_bytes = 0;
        if (multiply_overflow(chunk_count, static_cast<u64>(entry_size), array_bytes) ||
            !fs_range(array_offset, array_bytes)) {
            add_finding(report_, FindingCode::ChunkIndexOutOfRange, Severity::Critical,
                        "chunk block array/index is outside image: " + path,
                        array_offset, array_bytes);
            return;
        }

        const u64 blocks_per_chunk = chunk_size / super_.block_size;
        for (u64 index = 0; index < chunk_count; ++index) {
            const u64 entry_offset = array_offset + index * entry_size;
            const u32 start_block = indexed
                                        ? reader_.le32(entry_offset + 4)
                                        : reader_.le32(entry_offset);
            audit_block_span(start_block, blocks_per_chunk,
                              FindingCode::DataBlockOutOfRange, path, entry_offset);
        }
    }

    void audit_compressed_inode(const InodeInfo& inode, const std::string& path) {
        ++report_.stats.compressed_inodes_audited;
        const u64 map_offset = inode.offset + inode.record_size + inode.xattr_bytes;
        if (!fs_range(map_offset, 8)) {
            add_finding(report_, FindingCode::CompressionHeaderOutOfRange, Severity::Critical,
                        "z_erofs_map_header is outside filesystem/image: " + path,
                        map_offset, 8);
            return;
        }

        const u8 algorithm_byte = reader_.at(map_offset + 6);
        const u8 cluster_bits_byte = reader_.at(map_offset + 7);
        const u8 algorithm_head1 = static_cast<u8>(algorithm_byte & 0x0fU);
        const u8 algorithm_head2 = static_cast<u8>((algorithm_byte >> 4) & 0x0fU);
        if (options_.reject_unknown_compression_algorithms &&
            (algorithm_head1 > 3 || algorithm_head2 > 3)) {
            add_finding(report_, FindingCode::InvalidCompressionAlgorithm, Severity::Error,
                        "unsupported z_erofs algorithm id; supported ids are 0..3",
                        map_offset + 6, algorithm_byte);
        }

        const u64 logical_cluster_bits =
            static_cast<u64>(super_.block_bits) + (cluster_bits_byte & 0x07U);
        const u64 logical_cluster_size = 1ULL << logical_cluster_bits;
        const u64 lcluster_count = ceil_div(inode.size, logical_cluster_size);
        u64 index_bytes = 0;
        if (multiply_overflow(lcluster_count, 8ULL, index_bytes)) {
            add_finding(report_, FindingCode::CompressionIndexTruncated, Severity::Critical,
                        "lcluster index count overflows: " + path, map_offset + 8, lcluster_count);
            return;
        }
        const u64 index_offset = map_offset + 8;
        if (!fs_range(index_offset, index_bytes)) {
            add_finding(report_, FindingCode::CompressionIndexTruncated, Severity::Critical,
                        "lcluster index array is truncated or outside image: " + path,
                        index_offset, index_bytes);
            return;
        }

        u64 allocated_physical_blocks = 0;
        bool saw_head_or_plain = false;
        for (u64 index = 0; index < lcluster_count; ++index) {
            const u64 index_entry = index_offset + index * 8;
            const u16 advise = reader_.le16(index_entry);
            const u32 physical_block = reader_.le32(index_entry + 4);
            const u8 cluster_type = static_cast<u8>(advise & 0x03U);

            if (cluster_type == 0 || cluster_type == 1) {
                saw_head_or_plain = true;
                if (!block_address_valid(physical_block)) {
                    add_finding(report_, FindingCode::CompressedBlockOutOfRange,
                                Severity::Critical,
                                "lcluster pblkaddr is outside valid data blocks: " + path,
                                index_entry + 4, physical_block);
                } else if (allocated_physical_blocks <=
                           std::numeric_limits<u64>::max() - 1) {
                    ++allocated_physical_blocks;
                }
            } else if (cluster_type == 3) {
                add_finding(report_, FindingCode::CompressionIndexInvalid, Severity::Error,
                            "reserved lcluster cluster type 3: " + path,
                            index_entry, advise);
            }
        }

        if (!saw_head_or_plain) {
            add_finding(report_, FindingCode::CompressionIndexInvalid, Severity::Error,
                        "compressed inode has no HEAD/PLAIN lcluster: " + path,
                        index_offset, lcluster_count);
            return;
        }

        u64 physical_bytes = 0;
        if (!multiply_overflow(allocated_physical_blocks, super_.block_size, physical_bytes) &&
            physical_bytes > 0) {
            const u64 ratio_ceiling = ceil_div(inode.size, physical_bytes);
            if (ratio_ceiling > options_.max_compression_ratio) {
                add_finding(report_, FindingCode::CompressionRatioTooHigh, Severity::Critical,
                            "logical/uncompressed to allocated physical ratio exceeds host limit " +
                                std::to_string(options_.max_compression_ratio) + ": " + path,
                            map_offset, ratio_ceiling);
            }
        }
    }

    DirectorySnapshot load_directory(u64 nid, const std::string& path) {
        DirectorySnapshot snapshot;
        snapshot.inode = audit_inode(nid, path);
        if (!snapshot.inode.parsed) {
            return snapshot;
        }
        if (snapshot.inode.layout != InodeLayout::FlatPlain) {
            add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Error,
                        "directory inode does not use flat_plain layout: " + path,
                        snapshot.inode.offset, static_cast<u64>(snapshot.inode.layout));
            return snapshot;
        }

        const u64 block_count = ceil_div(snapshot.inode.size, super_.block_size);
        const u32 start_block = snapshot.inode.i_u0;
        if (block_count == 0) {
            return snapshot;
        }
        if (start_block >= super_.blocks) {
            add_finding(report_, FindingCode::DirectoryBlockOutOfRange, Severity::Critical,
                        "directory start block is outside filesystem: " + path,
                        snapshot.inode.offset + 16, start_block);
            return snapshot;
        }
        u64 end_block = 0;
        if (add_overflow_u64(static_cast<u64>(start_block), block_count, end_block) ||
            end_block > super_.blocks) {
            add_finding(report_, FindingCode::DirectoryBlockOutOfRange, Severity::Critical,
                        "directory block span crosses filesystem end: " + path,
                        snapshot.inode.offset + 16, start_block);
            return snapshot;
        }

        for (u64 block_index = 0; block_index < block_count; ++block_index) {
            const u32 block_address = static_cast<u32>(start_block + block_index);
            const u64 block_offset = block_byte_offset(block_address);
            if (!reader_.in_range(block_offset, super_.block_size)) {
                add_finding(report_, FindingCode::DirectoryBlockOutOfRange, Severity::Critical,
                            "directory block is outside captured image: " + path,
                            block_offset, block_address);
                continue;
            }
            parse_directory_block(snapshot, block_offset, static_cast<u32>(block_index), path);
        }
        return snapshot;
    }

    void parse_directory_block(DirectorySnapshot& directory, u64 block_offset,
                               u32 block_index, const std::string& path) {
        (void)block_index;
        const u16 first_nameoff = reader_.le16(block_offset + 8);
        if (first_nameoff == 0) {
            return;
        }
        const u32 count = static_cast<u32>(first_nameoff / 12U);
        const u32 remainder = static_cast<u32>(first_nameoff % 12U);
        const u64 header_bytes = static_cast<u64>(count) * 12U;

        if (remainder != 0 || static_cast<u64>(first_nameoff) != header_bytes) {
            add_finding(report_, FindingCode::DirentCountAlignment, Severity::Critical,
                        "first dirent nameoff must equal dirent_count * 12",
                        block_offset + 8, first_nameoff);
        }
        if (header_bytes > super_.block_size ||
            !reader_.in_range(block_offset, header_bytes)) {
            add_finding(report_, FindingCode::DirentHeaderTruncated, Severity::Critical,
                        "dirent header array extends beyond directory block",
                        block_offset, header_bytes);
            return;
        }
        if (count == 0) {
            add_finding(report_, FindingCode::DirentHeaderTruncated, Severity::Critical,
                        "nonzero first nameoff does not encode a directory entry count",
                        block_offset + 8, first_nameoff);
            return;
        }

        std::vector<u16> name_offsets(count);
        bool offsets_valid = true;
        for (u32 i = 0; i < count; ++i) {
            const u64 dirent_offset = block_offset + static_cast<u64>(i) * 12U;
            name_offsets[i] = reader_.le16(dirent_offset + 8);
            if (name_offsets[i] > super_.block_size) {
                add_finding(report_, FindingCode::NameOffsetOutOfRange, Severity::Critical,
                            "dirent nameoff exceeds directory block size: " + path,
                            dirent_offset + 8, name_offsets[i]);
                offsets_valid = false;
            }
            if (name_offsets[i] < header_bytes) {
                add_finding(report_, FindingCode::NameOffsetOverlap, Severity::Critical,
                            "dirent name area overlaps the 12-byte dirent header array: " + path,
                            dirent_offset + 8, name_offsets[i]);
                offsets_valid = false;
            }
            if (i > 0 && name_offsets[i] <= name_offsets[i - 1]) {
                add_finding(report_, FindingCode::NameOffsetNotMonotonic, Severity::Critical,
                            "dirent nameoff values must be strictly increasing: " + path,
                            dirent_offset + 8,
                            static_cast<u64>(name_offsets[i - 1]) << 16 | name_offsets[i]);
                add_finding(report_, FindingCode::NameOffsetOverlap, Severity::Critical,
                            "non-increasing nameoff causes directory name regions to overlap: " +
                                path,
                            dirent_offset + 8, name_offsets[i]);
                offsets_valid = false;
            }
        }

        for (u32 i = 0; i < count; ++i) {
            const u64 dirent_offset = block_offset + static_cast<u64>(i) * 12U;
            DirEntryRecord entry;
            entry.nid = reader_.le64(dirent_offset + 0);
            entry.nameoff = name_offsets[i];
            entry.file_type = reader_.at(dirent_offset + 10);
            entry.block_offset = block_offset;
            entry.dirent_offset = dirent_offset;
            ++report_.stats.directory_entries_parsed;

            if (entry.file_type > kErofsFileTypeSymlink) {
                add_finding(report_, FindingCode::InvalidFileType, Severity::Warning,
                            "unknown EROFS dirent file type: " + path,
                            dirent_offset + 10, entry.file_type);
            }

            if (offsets_valid) {
                decode_entry_name(entry, name_offsets, i, count, block_offset, path);
            }
            directory.entries.push_back(std::move(entry));
        }
    }

    void decode_entry_name(DirEntryRecord& entry, const std::vector<u16>& offsets,
                           u32 index, u32 count, u64 block_offset, const std::string& path) {
        const u64 start = offsets[index];
        u64 span_end = super_.block_size;
        if (index + 1 < count) {
            span_end = offsets[index + 1];
        }

        u64 name_end = span_end;
        bool embedded_nul = false;
        if (index + 1 == count) {
            while (name_end > start && reader_.at(block_offset + name_end - 1) == 0) {
                --name_end;
            }
            u64 nul_position = start;
            while (nul_position < name_end && reader_.at(block_offset + nul_position) != 0) {
                ++nul_position;
            }
            if (nul_position < name_end) {
                embedded_nul = true;
                name_end = nul_position;
            }
            for (u64 tail = name_end; tail < span_end; ++tail) {
                if (reader_.at(block_offset + tail) != 0 && tail != nul_position) {
                    embedded_nul = true;
                }
            }
        }

        if (name_end <= start) {
            add_finding(report_, FindingCode::EmptyFileName, Severity::Critical,
                        "directory entry has an empty file name: " + path,
                        entry.dirent_offset + 8, start);
            return;
        }
        const u64 name_length = name_end - start;
        if (name_length > options_.max_file_name_bytes) {
            add_finding(report_, FindingCode::FileNameTooLong, Severity::Error,
                        "file name exceeds configured host limit: " + path,
                        block_offset + start, name_length);
        }

        std::string name;
        name.reserve(static_cast<std::size_t>(name_length));
        for (u64 i = start; i < name_end; ++i) {
            name.push_back(static_cast<char>(reader_.at(block_offset + i)));
        }
        entry.name = name;
        entry.name_safe = true;

        if (embedded_nul || name.find('\0') != std::string::npos) {
            add_finding(report_, FindingCode::IllegalFileNameByte, Severity::Critical,
                        "file name contains a NUL byte: " + path,
                        block_offset + start, name_length);
            entry.name_safe = false;
        }
        if (name.find('/') != std::string::npos) {
            add_finding(report_, FindingCode::PathTraversalName, Severity::Critical,
                        "file name contains a path separator: " + path + " name=" +
                            escape_json(name),
                        block_offset + start, name_length);
            entry.name_safe = false;
        }
        if (name == "." || name == "..") {
            add_finding(report_, FindingCode::PathTraversalName, Severity::Critical,
                        "directory entry uses a reserved traversal component: " + name,
                        block_offset + start, name_length);
            entry.name_safe = false;
        }
    }

    void scan_directory_tree() {
        const u64 root_nid = super_.root_nid;
        DirectorySnapshot root = load_directory(root_nid, "/");
        if (!root.inode.parsed) {
            return;
        }
        if ((root.inode.mode & 0xf000U) != 0x4000U) {
            add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Critical,
                        "superblock root_nid does not reference a directory inode",
                        root.inode.offset, root.inode.mode);
        }

        visited_directories_.insert(root_nid);
        active_directory_stack_.push_back(root_nid);
        std::vector<VisitFrame> frames;
        frames.push_back(VisitFrame{std::move(root), 0, "/", 0});
        report_.stats.directories_visited = 1;

        while (!frames.empty()) {
            VisitFrame& frame = frames.back();
            if (frame.cursor >= frame.directory.entries.size()) {
                active_directory_stack_.pop_back();
                frames.pop_back();
                continue;
            }

            DirEntryRecord entry = frame.directory.entries[frame.cursor++];
            const std::string parent_path = frame.path;
            std::string child_path;
            if (!entry.name.empty()) {
                child_path = (parent_path == "/" ? "/" : parent_path + "/") + entry.name;
            } else {
                child_path = parent_path + "/<nid-" + std::to_string(entry.nid) + ">";
            }

            const InodeInfo target = audit_inode(entry.nid, child_path);
            const bool looks_like_directory =
                entry.file_type == kErofsFileTypeDirectory ||
                (target.parsed && (target.mode & 0xf000U) == 0x4000U);

            if (entry.file_type <= kErofsFileTypeSymlink && target.parsed) {
                const u8 expected_type = file_type_from_mode(target.mode);
                if (expected_type != kErofsFileTypeUnknown &&
                    entry.file_type != kErofsFileTypeUnknown &&
                    entry.file_type != expected_type) {
                    add_finding(report_, FindingCode::InvalidFileType, Severity::Warning,
                                "dirent file type does not match inode mode: " + child_path,
                                entry.dirent_offset + 10, entry.file_type);
                }
            }

            if (!looks_like_directory) {
                continue;
            }

            const u64 child_depth = frame.depth + 1;
            if (std::find(active_directory_stack_.begin(), active_directory_stack_.end(),
                          entry.nid) != active_directory_stack_.end()) {
                add_finding(report_, FindingCode::DirectoryCycle, Severity::Critical,
                            "directory NID " + std::to_string(entry.nid) +
                                " is already on the active ancestry stack; cycle detected at " +
                                child_path,
                            entry.dirent_offset, entry.nid);
                continue;
            }
            if (visited_directories_.count(entry.nid) != 0) {
                add_finding(report_, FindingCode::DirectoryHardLink, Severity::Critical,
                            "directory NID " + std::to_string(entry.nid) +
                                " is reachable through multiple directory entries; "
                                "directory hard link/DAG escape at " + child_path,
                            entry.dirent_offset, entry.nid);
                continue;
            }
            if (child_depth > options_.max_directory_depth) {
                add_finding(report_, FindingCode::DirectoryDepthExceeded, Severity::Critical,
                            "directory nesting depth exceeds host limit " +
                                std::to_string(options_.max_directory_depth) + " at " + child_path,
                            entry.dirent_offset, child_depth);
                continue;
            }

            DirectorySnapshot child_directory = load_directory(entry.nid, child_path);
            if (child_directory.inode.parsed &&
                (child_directory.inode.mode & 0xf000U) != 0x4000U) {
                add_finding(report_, FindingCode::InvalidInodeFormat, Severity::Error,
                            "directory-typed entry references a non-directory inode: " + child_path,
                            child_directory.inode.offset, child_directory.inode.mode);
            }

            visited_directories_.insert(entry.nid);
            active_directory_stack_.push_back(entry.nid);
            ++report_.stats.directories_visited;
            frames.push_back(VisitFrame{std::move(child_directory), child_depth,
                                        std::move(child_path), 0});
        }
    }

    static u8 file_type_from_mode(u16 mode) {
        switch (mode & 0xf000U) {
            case 0x4000U: return kErofsFileTypeDirectory;
            case 0x8000U: return kErofsFileTypeRegular;
            case 0x2000U: return kErofsFileTypeCharDevice;
            case 0x6000U: return kErofsFileTypeBlockDevice;
            case 0x1000U: return kErofsFileTypeFifo;
            case 0xc000U: return kErofsFileTypeSocket;
            case 0xa000U: return kErofsFileTypeSymlink;
            default: return kErofsFileTypeUnknown;
        }
    }
};

}  // namespace

u32 crc32c_castagnoli_update(u32 crc, const Byte* data, std::size_t length) {
    static const std::array<u32, 256> table = []() {
        std::array<u32, 256> values{};
        for (u32 i = 0; i < 256; ++i) {
            u32 current = i;
            for (int bit = 0; bit < 8; ++bit) {
                current = (current & 1U) ? (0x82f63b78U ^ (current >> 1)) : (current >> 1);
            }
            values[i] = current;
        }
        return values;
    }();

    for (std::size_t i = 0; i < length; ++i) {
        crc = table[(crc ^ data[i]) & 0xffU] ^ (crc >> 8);
    }
    return crc;
}

u32 crc32c_castagnoli(const Byte* data, std::size_t length) {
    return crc32c_castagnoli_update(0xffffffffU, data, length) ^ 0xffffffffU;
}

const char* finding_code_name(FindingCode code) {
    switch (code) {
        case FindingCode::InputReadError: return "INPUT_READ_ERROR";
        case FindingCode::ImageTooShort: return "IMAGE_TOO_SHORT";
        case FindingCode::SuperblockTruncated: return "SUPERBLOCK_TRUNCATED";
        case FindingCode::BadMagic: return "BAD_MAGIC";
        case FindingCode::InvalidBlockBits: return "INVALID_BLOCK_BITS";
        case FindingCode::BlockCountOverflow: return "BLOCK_COUNT_OVERFLOW";
        case FindingCode::FilesystemSizeExceedsImage: return "FILESYSTEM_SIZE_EXCEEDS_IMAGE";
        case FindingCode::MetaBlockOutOfRange: return "META_BLOCK_OUT_OF_RANGE";
        case FindingCode::XattrBlockOutOfRange: return "XATTR_BLOCK_OUT_OF_RANGE";
        case FindingCode::SuperblockCrcMismatch: return "SUPERBLOCK_CRC_MISMATCH";
        case FindingCode::UnsupportedFeatureCompat: return "UNSUPPORTED_FEATURE_COMPAT";
        case FindingCode::InodeSlotOutOfRange: return "INODE_SLOT_OUT_OF_RANGE";
        case FindingCode::InvalidInodeFormat: return "INVALID_INODE_FORMAT";
        case FindingCode::InodeSizeOutOfRange: return "INODE_SIZE_OUT_OF_RANGE";
        case FindingCode::XattrRegionOutOfRange: return "XATTR_REGION_OUT_OF_RANGE";
        case FindingCode::DataBlockOutOfRange: return "DATA_BLOCK_OUT_OF_RANGE";
        case FindingCode::ChunkIndexOutOfRange: return "CHUNK_INDEX_OUT_OF_RANGE";
        case FindingCode::DirectoryBlockOutOfRange: return "DIRECTORY_BLOCK_OUT_OF_RANGE";
        case FindingCode::DirentHeaderTruncated: return "DIRENT_HEADER_TRUNCATED";
        case FindingCode::DirentCountAlignment: return "DIRENT_COUNT_ALIGNMENT";
        case FindingCode::NameOffsetOverlap: return "NAME_OFFSET_OVERLAP";
        case FindingCode::NameOffsetNotMonotonic: return "NAME_OFFSET_NOT_MONOTONIC";
        case FindingCode::NameOffsetOutOfRange: return "NAME_OFFSET_OUT_OF_RANGE";
        case FindingCode::EmptyFileName: return "EMPTY_FILE_NAME";
        case FindingCode::FileNameTooLong: return "FILE_NAME_TOO_LONG";
        case FindingCode::IllegalFileNameByte: return "ILLEGAL_FILE_NAME_BYTE";
        case FindingCode::PathTraversalName: return "PATH_TRAVERSAL_NAME";
        case FindingCode::InvalidFileType: return "INVALID_FILE_TYPE";
        case FindingCode::DirectoryCycle: return "DIRECTORY_CYCLE";
        case FindingCode::DirectoryHardLink: return "DIRECTORY_HARD_LINK";
        case FindingCode::DirectoryDepthExceeded: return "DIRECTORY_DEPTH_EXCEEDED";
        case FindingCode::CompressionHeaderOutOfRange: return "COMPRESSION_HEADER_OUT_OF_RANGE";
        case FindingCode::CompressionIndexTruncated: return "COMPRESSION_INDEX_TRUNCATED";
        case FindingCode::InvalidCompressionAlgorithm: return "INVALID_COMPRESSION_ALGORITHM";
        case FindingCode::CompressedBlockOutOfRange: return "COMPRESSED_BLOCK_OUT_OF_RANGE";
        case FindingCode::CompressionIndexInvalid: return "COMPRESSION_INDEX_INVALID";
        case FindingCode::CompressionRatioTooHigh: return "COMPRESSION_RATIO_TOO_HIGH";
    }
    return "UNKNOWN_FINDING";
}

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

const char* inode_layout_name(InodeLayout layout) {
    switch (layout) {
        case InodeLayout::FlatPlain: return "flat_plain";
        case InodeLayout::CompressedFull: return "compressed_full";
        case InodeLayout::FlatInline: return "flat_inline";
        case InodeLayout::CompressedCompact: return "compressed_compact";
        case InodeLayout::ChunkBased: return "chunk_based";
        case InodeLayout::Invalid: return "invalid";
    }
    return "unknown";
}

bool ScanReport::safe() const {
    return readable &&
           std::none_of(findings.begin(), findings.end(),
                        [](const Finding& finding) {
                            return finding.severity >= Severity::Error;
                        });
}

bool ScanReport::has(FindingCode code) const {
    return first(code) != nullptr;
}

std::size_t ScanReport::count(FindingCode code) const {
    return static_cast<std::size_t>(
        std::count_if(findings.begin(), findings.end(),
                      [code](const Finding& finding) { return finding.code == code; }));
}

const Finding* ScanReport::first(FindingCode code) const {
    auto it = std::find_if(findings.begin(), findings.end(),
                           [code](const Finding& finding) { return finding.code == code; });
    return it == findings.end() ? nullptr : &*it;
}

std::string ScanReport::format_text() const {
    std::ostringstream output;
    for (const Finding& finding : findings) {
        output << '[' << severity_name(finding.severity) << "] " << finding.code_name;
        if (finding.offset != 0) {
            output << " offset=0x" << std::hex << finding.offset << std::dec;
        }
        if (finding.detail != 0) {
            output << " detail=" << finding.detail;
        }
        output << ": " << finding.message << '\n';
    }
    output << "scanned image bytes=" << stats.image_bytes
           << " block_size=" << stats.block_size
           << " blocks=" << stats.block_count
           << " root_nid=" << stats.root_nid
           << " inodes=" << stats.inodes_audited
           << " directories=" << stats.directories_visited
           << " dirents=" << stats.directory_entries_parsed
           << " compressed=" << stats.compressed_inodes_audited
           << " result=" << (safe() ? "PASS" : "FAIL") << '\n';
    return output.str();
}

std::string ScanReport::format_json() const {
    std::ostringstream output;
    output << '{';
    output << "\"safe\":" << (safe() ? "true" : "false") << ',';
    output << "\"readable\":" << (readable ? "true" : "false") << ',';
    output << "\"stats\":{";
    output << "\"image_bytes\":" << stats.image_bytes << ',';
    output << "\"block_size_bits\":" << static_cast<unsigned>(stats.block_size_bits) << ',';
    output << "\"block_size\":" << stats.block_size << ',';
    output << "\"block_count\":" << stats.block_count << ',';
    output << "\"root_nid\":" << stats.root_nid << ',';
    output << "\"filesystem_bytes\":" << stats.filesystem_bytes << ',';
    output << "\"inodes_audited\":" << stats.inodes_audited << ',';
    output << "\"directories_visited\":" << stats.directories_visited << ',';
    output << "\"directory_entries_parsed\":" << stats.directory_entries_parsed << ',';
    output << "\"compressed_inodes_audited\":" << stats.compressed_inodes_audited;
    output << "},";
    output << "\"findings\":[";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const Finding& finding = findings[i];
        if (i != 0) {
            output << ',';
        }
        output << '{';
        output << "\"code\":\"" << escape_json(finding.code_name) << "\",";
        output << "\"severity\":\"" << severity_name(finding.severity) << "\",";
        output << "\"message\":\"" << escape_json(finding.message) << "\",";
        output << "\"offset\":" << finding.offset << ',';
        output << "\"detail\":" << finding.detail;
        output << '}';
    }
    output << "]}";
    return output.str();
}

ScanReport scan_bytes(const std::vector<Byte>& image, const ScanOptions& options) {
    ScanReport report;
    try {
        Scanner scanner(image, options, report);
        return scanner.run();
    } catch (const std::exception& error) {
        report.readable = false;
        add_finding(report, FindingCode::InputReadError, Severity::Critical,
                    std::string("scanner failed: ") + error.what());
        return report;
    }
}

ScanReport scan_file(const std::string& path, const ScanOptions& options) {
    ScanReport report;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        report.readable = false;
        add_finding(report, FindingCode::InputReadError, Severity::Critical,
                    "cannot open image: " + path);
        return report;
    }

    const std::streamoff size = input.tellg();
    if (size < 0) {
        report.readable = false;
        add_finding(report, FindingCode::InputReadError, Severity::Critical,
                    "cannot determine image size: " + path);
        return report;
    }

    std::vector<Byte> image(static_cast<std::size_t>(size));
    input.seekg(0, std::ios::beg);
    if (static_cast<std::size_t>(size) != 0 &&
        !input.read(reinterpret_cast<char*>(image.data()), size)) {
        report.readable = false;
        add_finding(report, FindingCode::InputReadError, Severity::Critical,
                    "cannot read complete image: " + path);
        return report;
    }
    return scan_bytes(image, options);
}

}  // namespace erofs_guard
