#include "squashfs_inspector.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace squashfs {
namespace {

constexpr std::uint64_t kInvalidTable = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint32_t kInvalidFragment = 0xffffffffu;
constexpr std::uint16_t kMetadataUncompressed = 0x8000u;
constexpr std::size_t kMetadataBlockSize = 8192;
constexpr std::size_t kSuperblockSize = 96;
constexpr std::uint32_t kDataBlockUncompressed = 0x01000000u;
constexpr std::uint32_t kDataBlockSizeMask = 0x00ffffffu;
constexpr std::uint32_t kDataBlockReservedMask = 0xfe000000u;
constexpr std::size_t kMaxReportedFindings = 20000;

bool rangeAvailable(std::size_t size, std::size_t offset, std::size_t length) {
    return offset <= size && length <= size - offset;
}

bool readU16(const std::uint8_t* data, std::size_t size, std::size_t offset, std::uint16_t& value) {
    if (!rangeAvailable(size, offset, 2)) {
        return false;
    }
    value = static_cast<std::uint16_t>(data[offset]) |
            static_cast<std::uint16_t>(data[offset + 1] << 8);
    return true;
}

bool readU32(const std::uint8_t* data, std::size_t size, std::size_t offset, std::uint32_t& value) {
    if (!rangeAvailable(size, offset, 4)) {
        return false;
    }
    value = static_cast<std::uint32_t>(data[offset]) |
            (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
            (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
            (static_cast<std::uint32_t>(data[offset + 3]) << 24);
    return true;
}

bool readU64(const std::uint8_t* data, std::size_t size, std::size_t offset, std::uint64_t& value) {
    if (!rangeAvailable(size, offset, 8)) {
        return false;
    }
    std::uint64_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        result |= static_cast<std::uint64_t>(data[offset + i]) << (8 * i);
    }
    value = result;
    return true;
}

bool checkedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) {
        return false;
    }
    result = a + b;
    return true;
}

void saturatingAdd(std::uint64_t& target, std::uint64_t value) {
    if (value > std::numeric_limits<std::uint64_t>::max() - target) {
        target = std::numeric_limits<std::uint64_t>::max();
    } else {
        target += value;
    }
}

bool isPowerOfTwo(std::uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

struct Superblock {
    std::uint32_t magic = 0;
    std::uint32_t inodes = 0;
    std::uint32_t mkfsTime = 0;
    std::uint32_t blockSize = 0;
    std::uint32_t fragments = 0;
    std::uint16_t compression = 0;
    std::uint16_t blockLog = 0;
    std::uint16_t flags = 0;
    std::uint16_t noIds = 0;
    std::uint16_t major = 0;
    std::uint16_t minor = 0;
    std::uint64_t rootInode = 0;
    std::uint64_t bytesUsed = 0;
    std::uint64_t idTableStart = kInvalidTable;
    std::uint64_t xattrIdTableStart = kInvalidTable;
    std::uint64_t inodeTableStart = kInvalidTable;
    std::uint64_t directoryTableStart = kInvalidTable;
    std::uint64_t fragmentTableStart = kInvalidTable;
    std::uint64_t exportTableStart = kInvalidTable;
};

struct TableName {
    const char* name;
    std::uint64_t offset;
};

class Context {
public:
    Context(const std::uint8_t* image,
            std::size_t imageSize,
            const InspectionPolicy& policy,
            const DecompressionCallback* decompressor)
        : image(image), imageSize(imageSize), policy(policy), decompressor(decompressor) {}

    const std::uint8_t* image;
    std::size_t imageSize;
    InspectionPolicy policy;
    const DecompressionCallback* decompressor;
    Superblock superblock;
    InspectionSummary summary;

    void add(FindingCode code,
             Severity severity,
             std::uint64_t offset,
             const std::string& path,
             const std::string& message) {
        if (code == FindingCode::None || summary.findings.size() >= kMaxReportedFindings) {
            return;
        }

        std::ostringstream key;
        key << static_cast<unsigned>(code) << '|' << static_cast<unsigned>(severity) << '|'
            << offset << '|' << path << '|' << message;
        if (!findingKeys.insert(key.str()).second) {
            return;
        }

        SquashFsFinding finding;
        finding.code = code;
        finding.severity = severity;
        finding.offset = offset;
        finding.path = path;
        finding.message = message;
        summary.findings.push_back(std::move(finding));
    }

    void markStructuralFailure() {
        structuralFailure = true;
    }

    bool structuralFailure = false;
    std::uint64_t compressedMetadataLogicalBytes = 0;
    std::uint64_t compressedMetadataPhysicalBytes = 0;

private:
    std::unordered_set<std::string> findingKeys;
};

struct MetadataBlock {
    bool valid = false;
    bool compressed = false;
    std::uint64_t nextRelativeOffset = 0;
    std::uint32_t storedSize = 0;
    std::vector<std::uint8_t> bytes;
};

class MetadataTable {
public:
    MetadataTable(Context& context,
                  const char* name,
                  std::uint64_t start,
                  std::uint64_t end)
        : context_(context), name_(name), start_(start), end_(end) {}

    const char* name() const noexcept {
        return name_;
    }

    std::uint64_t start() const noexcept {
        return start_;
    }

    std::uint64_t end() const noexcept {
        return end_;
    }

    bool load(std::uint64_t relativeOffset, MetadataBlock*& block) {
        auto cached = cache_.find(relativeOffset);
        if (cached != cache_.end()) {
            block = &cached->second;
            return cached->second.valid;
        }

        auto inserted = cache_.emplace(relativeOffset, MetadataBlock{});
        MetadataBlock& result = inserted.first->second;
        block = &result;

        if (context_.policy.max_metadata_blocks != 0 &&
            context_.summary.metadata_blocks >= context_.policy.max_metadata_blocks) {
            context_.add(FindingCode::MetadataBlockLimit,
                         Severity::Error,
                         start_,
                         std::string(),
                         std::string(name_) + " metadata block count exceeds policy limit");
            context_.markStructuralFailure();
            return false;
        }

        if (end_ < start_) {
            context_.add(FindingCode::InvalidTableOffset,
                         Severity::Critical,
                         start_,
                         std::string(),
                         std::string(name_) + " table has an invalid range");
            context_.markStructuralFailure();
            return false;
        }

        const std::uint64_t span = end_ - start_;
        if (relativeOffset > span || span - relativeOffset < 2) {
            context_.add(FindingCode::MetadataOutOfRange,
                         Severity::Error,
                         start_ + std::min(relativeOffset, span),
                         std::string(),
                         std::string(name_) + " metadata block header is outside the table");
            context_.markStructuralFailure();
            return false;
        }

        const std::uint64_t absolute = start_ + relativeOffset;
        if (absolute > context_.imageSize ||
            context_.imageSize - static_cast<std::size_t>(absolute) < 2) {
            context_.add(FindingCode::MetadataOutOfRange,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " metadata header exceeds the image");
            context_.markStructuralFailure();
            return false;
        }

        std::uint16_t header = 0;
        if (!readU16(context_.image, context_.imageSize, static_cast<std::size_t>(absolute), header)) {
            context_.add(FindingCode::MetadataOutOfRange,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " cannot read metadata header");
            context_.markStructuralFailure();
            return false;
        }

        const bool uncompressed = (header & kMetadataUncompressed) != 0;
        const std::uint16_t storedSize = static_cast<std::uint16_t>(header & 0x7fffu);
        result.compressed = !uncompressed;
        result.storedSize = storedSize;

        if (storedSize == 0) {
            context_.add(FindingCode::MetadataBlockEmpty,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " metadata block has zero length");
            context_.markStructuralFailure();
            return false;
        }

        if (storedSize > kMetadataBlockSize) {
            context_.add(FindingCode::MetadataTooLarge,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " metadata block is larger than 8192 bytes");
            context_.markStructuralFailure();
            return false;
        }

        const std::uint64_t nextRelative = relativeOffset + 2u + storedSize;
        result.nextRelativeOffset = nextRelative;
        if (nextRelative > span) {
            context_.add(FindingCode::MetadataOutOfRange,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " metadata block payload crosses the table boundary");
            context_.markStructuralFailure();
            return false;
        }

        const std::size_t payloadOffset = static_cast<std::size_t>(absolute + 2);
        if (!rangeAvailable(context_.imageSize, payloadOffset, storedSize)) {
            context_.add(FindingCode::MetadataOutOfRange,
                         Severity::Error,
                         absolute,
                         std::string(),
                         std::string(name_) + " metadata payload exceeds the image");
            context_.markStructuralFailure();
            return false;
        }

        ++context_.summary.metadata_blocks;
        saturatingAdd(context_.summary.metadata_physical_bytes, storedSize);

        if (uncompressed) {
            result.bytes.assign(context_.image + payloadOffset,
                                context_.image + payloadOffset + storedSize);
        } else {
            if (context_.decompressor == nullptr || !*context_.decompressor) {
                context_.add(FindingCode::UnsupportedCompression,
                             Severity::Error,
                             absolute,
                             std::string(),
                             std::string(name_) +
                                 " metadata block is compressed and no decompression callback is installed");
                context_.markStructuralFailure();
                return false;
            }

            std::vector<std::uint8_t> output;
            bool succeeded = false;
            try {
                succeeded = (*context_.decompressor)(
                    context_.superblock.compression,
                    context_.image + payloadOffset,
                    storedSize,
                    kMetadataBlockSize,
                    output);
            } catch (...) {
                succeeded = false;
            }

            if (!succeeded || output.empty()) {
                context_.add(FindingCode::DecompressionFailed,
                             Severity::Error,
                             absolute,
                             std::string(),
                             std::string(name_) + " metadata decompression callback failed");
                context_.markStructuralFailure();
                return false;
            }

            if (output.size() > kMetadataBlockSize) {
                context_.add(FindingCode::MetadataExpansionLimit,
                             Severity::Error,
                             absolute,
                             std::string(),
                             std::string(name_) + " decompressed metadata exceeds 8192 bytes");
                context_.markStructuralFailure();
                return false;
            }

            const double ratio = static_cast<double>(output.size()) /
                                 static_cast<double>(std::max<std::uint32_t>(1, storedSize));
            if (context_.policy.max_metadata_expansion_ratio > 0.0 &&
                ratio > context_.policy.max_metadata_expansion_ratio) {
                context_.add(FindingCode::MetadataExpansionLimit,
                             Severity::Error,
                             absolute,
                             std::string(),
                             std::string(name_) + " metadata expansion ratio exceeds policy");
            }

            result.bytes = std::move(output);
            saturatingAdd(context_.compressedMetadataPhysicalBytes, storedSize);
            saturatingAdd(context_.compressedMetadataLogicalBytes, result.bytes.size());
        }

        saturatingAdd(context_.summary.metadata_logical_bytes, result.bytes.size());
        result.valid = true;
        return true;
    }

private:
    Context& context_;
    const char* name_;
    std::uint64_t start_;
    std::uint64_t end_;
    std::unordered_map<std::uint64_t, MetadataBlock> cache_;
};

class MetadataCursor {
public:
    MetadataCursor(MetadataTable& table, Context& context)
        : table_(table), context_(context) {}

    bool seek(std::uint64_t relativeBlock, std::uint16_t blockOffset) {
        MetadataBlock* loaded = nullptr;
        if (!table_.load(relativeBlock, loaded) || loaded == nullptr || !loaded->valid) {
            return false;
        }
        if (blockOffset >= loaded->bytes.size()) {
            context_.add(FindingCode::InvalidMetadataBlock,
                         Severity::Error,
                         table_.start() + relativeBlock,
                         std::string(),
                         std::string(table_.name()) +
                             " metadata reference offset is outside the decompressed block");
            context_.markStructuralFailure();
            return false;
        }
        blockRelative_ = relativeBlock;
        blockOffset_ = blockOffset;
        block_ = loaded;
        return true;
    }

    bool read(void* destination, std::size_t length) {
        if (length == 0) {
            return true;
        }
        if (block_ == nullptr) {
            return false;
        }

        auto* output = static_cast<std::uint8_t*>(destination);
        std::size_t copied = 0;
        while (copied < length) {
            if (blockOffset_ >= block_->bytes.size()) {
                const std::uint64_t next = block_->nextRelativeOffset;
                MetadataBlock* loaded = nullptr;
                if (!table_.load(next, loaded) || loaded == nullptr || !loaded->valid) {
                    return false;
                }
                blockRelative_ = next;
                blockOffset_ = 0;
                block_ = loaded;
            }

            const std::size_t available = block_->bytes.size() - blockOffset_;
            const std::size_t amount = std::min(available, length - copied);
            std::copy_n(block_->bytes.data() + blockOffset_, amount, output + copied);
            blockOffset_ += amount;
            copied += amount;
        }
        return true;
    }

    bool readU16(std::uint16_t& value) {
        std::uint8_t bytes[2];
        if (!read(bytes, sizeof(bytes))) {
            return false;
        }
        value = static_cast<std::uint16_t>(bytes[0]) |
                static_cast<std::uint16_t>(bytes[1] << 8);
        return true;
    }

    bool readU32(std::uint32_t& value) {
        std::uint8_t bytes[4];
        if (!read(bytes, sizeof(bytes))) {
            return false;
        }
        value = static_cast<std::uint32_t>(bytes[0]) |
                (static_cast<std::uint32_t>(bytes[1]) << 8) |
                (static_cast<std::uint32_t>(bytes[2]) << 16) |
                (static_cast<std::uint32_t>(bytes[3]) << 24);
        return true;
    }

    bool readU64(std::uint64_t& value) {
        std::uint8_t bytes[8];
        if (!read(bytes, sizeof(bytes))) {
            return false;
        }
        std::uint64_t result = 0;
        for (unsigned i = 0; i < 8; ++i) {
            result |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
        }
        value = result;
        return true;
    }

    bool readString(std::size_t length, std::string& value) {
        std::vector<char> buffer(length);
        if (length != 0 && !read(buffer.data(), length)) {
            return false;
        }
        value.assign(buffer.begin(), buffer.end());
        return true;
    }

    std::uint64_t currentAbsoluteOffset() const noexcept {
        return table_.start() + blockRelative_;
    }

private:
    MetadataTable& table_;
    Context& context_;
    std::uint64_t blockRelative_ = 0;
    std::size_t blockOffset_ = 0;
    MetadataBlock* block_ = nullptr;
};

struct InodeRecord {
    std::uint64_t reference = 0;
    std::uint16_t type = 0;
    std::uint16_t mode = 0;
    std::uint32_t inodeNumber = 0;

    std::uint64_t directoryStart = 0;
    std::uint32_t directoryOffset = 0;
    std::uint64_t directorySize = 0;

    std::string symlinkTarget;
};

enum class InodeCategory {
    Directory,
    Regular,
    Symlink,
    Device,
    Ipc,
    Invalid
};

InodeCategory categoryForType(std::uint16_t type) {
    switch (type) {
    case 1:
    case 8:
        return InodeCategory::Directory;
    case 2:
    case 9:
        return InodeCategory::Regular;
    case 3:
    case 10:
        return InodeCategory::Symlink;
    case 4:
    case 5:
    case 11:
    case 12:
        return InodeCategory::Device;
    case 6:
    case 7:
    case 13:
    case 14:
        return InodeCategory::Ipc;
    default:
        return InodeCategory::Invalid;
    }
}

bool isBasicInode(std::uint16_t type) {
    return type >= 1 && type <= 7;
}

const char* typeName(std::uint16_t type) {
    switch (type) {
    case 1: return "basic directory";
    case 2: return "basic regular file";
    case 3: return "basic symlink";
    case 4: return "block device";
    case 5: return "character device";
    case 6: return "fifo";
    case 7: return "socket";
    case 8: return "extended directory";
    case 9: return "extended regular file";
    case 10: return "extended symlink";
    case 11: return "extended block device";
    case 12: return "extended character device";
    case 13: return "extended fifo";
    case 14: return "extended socket";
    default: return "unknown";
    }
}

struct DataRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t owner = 0;
    std::string path;
};

class InspectionEngine {
public:
    InspectionEngine(const std::uint8_t* image,
                     std::size_t imageSize,
                     const InspectionPolicy& policy,
                     const DecompressionCallback* decompressor)
        : context_(image, imageSize, policy, decompressor) {
        context_.summary.image_size = imageSize;
    }

    InspectionSummary run() {
        if (!parseSuperblock()) {
            finalize();
            return context_.summary;
        }

        for (const TableName& table : tables_) {
            if (table.offset != kInvalidTable) {
                tableOffsets_.push_back(table.offset);
            }
        }
        std::sort(tableOffsets_.begin(), tableOffsets_.end());

        inodeTable_ = std::make_unique<MetadataTable>(
            context_,
            "inode",
            context_.superblock.inodeTableStart,
            tableEnd(context_.superblock.inodeTableStart));
        directoryTable_ = std::make_unique<MetadataTable>(
            context_,
            "directory",
            context_.superblock.directoryTableStart,
            tableEnd(context_.superblock.directoryTableStart));

        if ((context_.superblock.rootInode & 0xffffu) >= kMetadataBlockSize) {
            context_.add(FindingCode::InvalidRootInode,
                         Severity::Critical,
                         0,
                         "/",
                         "root_inode reference has an in-block offset >= 8192");
            context_.markStructuralFailure();
            finalize();
            return context_.summary;
        }

        bool rootWalked = false;
        InodeRecord* root = parseInode(context_.superblock.rootInode, "/", false, 0);
        if (root == nullptr || categoryForType(root->type) != InodeCategory::Directory) {
            context_.add(FindingCode::InvalidRootInode,
                         Severity::Critical,
                         0,
                         "/",
                         "root inode is missing or is not a directory");
            context_.markStructuralFailure();
        } else {
            checkInodeSecurity(*root, "/");
            rootWalked = walkDirectory(*root, "/", 0);
        }

        context_.summary.tree_valid = rootWalked && !context_.structuralFailure;
        finalize();
        return context_.summary;
    }

private:
    Context context_;
    std::vector<TableName> tables_;
    std::vector<std::uint64_t> tableOffsets_;
    std::unique_ptr<MetadataTable> inodeTable_;
    std::unique_ptr<MetadataTable> directoryTable_;
    std::unordered_map<std::uint64_t, std::unique_ptr<InodeRecord>> inodeCache_;
    std::unordered_set<std::uint64_t> failedInodes_;
    std::unordered_set<std::uint64_t> visitedDirectories_;
    std::map<std::uint64_t, std::vector<DataRange>> dataRanges_;
    std::uint64_t sharedRangeCount_ = 0;

    bool parseSuperblock() {
        const std::uint8_t* data = context_.image;
        const std::size_t size = context_.imageSize;
        context_.summary.image_size = size;

        if (data == nullptr || size < kSuperblockSize) {
            context_.add(FindingCode::TruncatedImage,
                         Severity::Critical,
                         0,
                         "/",
                         "image is smaller than the 96-byte SquashFS superblock");
            context_.markStructuralFailure();
            return false;
        }

        Superblock& sb = context_.superblock;
        bool valid = true;
        if (!readU32(data, size, 0, sb.magic) ||
            !readU32(data, size, 4, sb.inodes) ||
            !readU32(data, size, 8, sb.mkfsTime) ||
            !readU32(data, size, 12, sb.blockSize) ||
            !readU32(data, size, 16, sb.fragments) ||
            !readU16(data, size, 20, sb.compression) ||
            !readU16(data, size, 22, sb.blockLog) ||
            !readU16(data, size, 24, sb.flags) ||
            !readU16(data, size, 26, sb.noIds) ||
            !readU16(data, size, 28, sb.major) ||
            !readU16(data, size, 30, sb.minor) ||
            !readU64(data, size, 32, sb.rootInode) ||
            !readU64(data, size, 40, sb.bytesUsed) ||
            !readU64(data, size, 48, sb.idTableStart) ||
            !readU64(data, size, 56, sb.xattrIdTableStart) ||
            !readU64(data, size, 64, sb.inodeTableStart) ||
            !readU64(data, size, 72, sb.directoryTableStart) ||
            !readU64(data, size, 80, sb.fragmentTableStart) ||
            !readU64(data, size, 88, sb.exportTableStart)) {
            context_.add(FindingCode::TruncatedImage,
                         Severity::Critical,
                         0,
                         "/",
                         "cannot decode the SquashFS superblock");
            context_.markStructuralFailure();
            return false;
        }

        if (sb.magic != 0x73717368u) {
            context_.add(FindingCode::InvalidMagic,
                         Severity::Critical,
                         0,
                         "/",
                         "superblock magic is not 0x73717368 (hsqs)");
            valid = false;
        }

        if (sb.major != 4 || sb.minor != 0) {
            context_.add(FindingCode::UnsupportedVersion,
                         Severity::Critical,
                         28,
                         "/",
                         "only SquashFS 4.0 images are supported");
            valid = false;
        }

        if (sb.blockSize < 4096 || sb.blockSize > 1048576 || !isPowerOfTwo(sb.blockSize)) {
            context_.add(FindingCode::InvalidBlockSize,
                         Severity::Critical,
                         12,
                         "/",
                         "block_size must be a power of two in [4096, 1048576]");
            valid = false;
        }

        if (sb.blockLog < 12 || sb.blockLog > 20 ||
            (sb.blockSize != 0 && sb.blockSize != (1u << sb.blockLog))) {
            context_.add(FindingCode::BlockLogMismatch,
                         Severity::Critical,
                         22,
                         "/",
                         "block_log must be in [12, 20] and match block_size");
            valid = false;
        }

        if (sb.bytesUsed < kSuperblockSize || sb.bytesUsed > size) {
            context_.add(FindingCode::BytesUsedOutOfRange,
                         Severity::Critical,
                         40,
                         "/",
                         "bytes_used must be in [96, image size]");
            valid = false;
        }

        context_.summary.bytes_used = sb.bytesUsed;

        tables_ = {
            {"id_table_start", sb.idTableStart},
            {"xattr_id_table_start", sb.xattrIdTableStart},
            {"inode_table_start", sb.inodeTableStart},
            {"directory_table_start", sb.directoryTableStart},
            {"fragment_table_start", sb.fragmentTableStart},
            {"export_table_start", sb.exportTableStart},
        };

        for (const TableName& table : tables_) {
            if (table.offset == kInvalidTable) {
                continue;
            }
            if (table.offset < kSuperblockSize || table.offset > sb.bytesUsed) {
                context_.add(FindingCode::InvalidTableOffset,
                             Severity::Critical,
                             table.offset,
                             "/",
                             std::string(table.name) + " is outside [96, bytes_used]");
                valid = false;
            }
        }

        if (sb.inodeTableStart == kInvalidTable || sb.directoryTableStart == kInvalidTable) {
            context_.add(FindingCode::InvalidTableOffset,
                         Severity::Critical,
                         0,
                         "/",
                         "inode and directory metadata tables are required");
            valid = false;
        } else if (sb.inodeTableStart >= sb.directoryTableStart) {
            context_.add(FindingCode::TablesNotOrdered,
                         Severity::Critical,
                         sb.inodeTableStart,
                         "/",
                         "inode_table_start must precede directory_table_start");
            valid = false;
        }

        const std::array<TableName, 6> canonicalOrder = {{
            {"inode_table_start", sb.inodeTableStart},
            {"directory_table_start", sb.directoryTableStart},
            {"fragment_table_start", sb.fragmentTableStart},
            {"export_table_start", sb.exportTableStart},
            {"id_table_start", sb.idTableStart},
            {"xattr_id_table_start", sb.xattrIdTableStart},
        }};
        std::vector<TableName> ordered;
        for (const TableName& table : canonicalOrder) {
            if (table.offset != kInvalidTable) {
                ordered.push_back(table);
            }
        }
        for (std::size_t i = 1; i < ordered.size(); ++i) {
            if (ordered[i - 1].offset == ordered[i].offset) {
                context_.add(FindingCode::TableOverlap,
                             Severity::Critical,
                             ordered[i].offset,
                             "/",
                             std::string(ordered[i - 1].name) + " and " + ordered[i].name +
                                 " start at the same offset");
                valid = false;
            } else if (ordered[i - 1].offset > ordered[i].offset) {
                context_.add(FindingCode::TablesNotOrdered,
                             Severity::Critical,
                             ordered[i].offset,
                             "/",
                             std::string(ordered[i].name) + " must follow " +
                                 ordered[i - 1].name);
                valid = false;
            }
        }

        if (sb.fragmentTableStart != kInvalidTable && sb.directoryTableStart != kInvalidTable &&
            sb.fragmentTableStart <= sb.directoryTableStart) {
            context_.add(FindingCode::TablesNotOrdered,
                         Severity::Critical,
                         sb.fragmentTableStart,
                         "/",
                         "fragment_table_start must follow directory_table_start");
            valid = false;
        }

        if (sb.fragments != 0 && sb.fragmentTableStart == kInvalidTable) {
            context_.add(FindingCode::InvalidTableOffset,
                         Severity::Critical,
                         80,
                         "/",
                         "fragment table is required when fragments are present");
            valid = false;
        }

        if ((sb.rootInode & 0xffffu) >= kMetadataBlockSize) {
            context_.add(FindingCode::InvalidRootInode,
                         Severity::Critical,
                         32,
                         "/",
                         "root_inode in-block offset is >= 8192");
            valid = false;
        }

        context_.summary.superblock_valid = valid;
        if (!valid) {
            context_.markStructuralFailure();
        }
        return valid;
    }

    std::uint64_t tableEnd(std::uint64_t start) const {
        std::uint64_t end = context_.superblock.bytesUsed;
        for (std::uint64_t offset : tableOffsets_) {
            if (offset > start && offset < end) {
                end = offset;
            }
        }
        return end;
    }

    InodeRecord* cachedInode(std::uint64_t reference) {
        auto it = inodeCache_.find(reference);
        return it == inodeCache_.end() ? nullptr : it->second.get();
    }

    void checkExpectedInodeNumber(const InodeRecord& inode,
                                  bool hasExpected,
                                  std::uint64_t expected,
                                  const std::string& path) {
        if (hasExpected && expected != inode.inodeNumber) {
            context_.add(FindingCode::InodeNumberMismatch,
                         Severity::Error,
                         inode.reference,
                         path,
                         "directory entry inode number does not match the referenced inode");
            context_.markStructuralFailure();
        }
    }

    InodeRecord* parseInode(std::uint64_t reference,
                            const std::string& path,
                            bool hasExpectedNumber,
                            std::uint64_t expectedNumber) {
        if (InodeRecord* existing = cachedInode(reference)) {
            checkExpectedInodeNumber(*existing, hasExpectedNumber, expectedNumber, path);
            return existing;
        }
        if (failedInodes_.count(reference) != 0) {
            return nullptr;
        }

        if (context_.policy.max_inodes != 0 &&
            context_.summary.inode_count >= context_.policy.max_inodes) {
            context_.add(FindingCode::InodeLimitExceeded,
                         Severity::Error,
                         reference,
                         path,
                         "inode count exceeds policy limit");
            context_.markStructuralFailure();
            return nullptr;
        }

        const std::uint64_t block = reference >> 16;
        const std::uint16_t inBlock = static_cast<std::uint16_t>(reference & 0xffffu);
        if (inBlock >= kMetadataBlockSize) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "inode metadata reference offset is >= 8192");
            failedInodes_.insert(reference);
            context_.markStructuralFailure();
            return nullptr;
        }

        MetadataCursor cursor(*inodeTable_, context_);
        if (!cursor.seek(block, inBlock)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "cannot seek to the referenced inode");
            failedInodes_.insert(reference);
            context_.markStructuralFailure();
            return nullptr;
        }

        std::uint16_t type = 0;
        std::uint16_t mode = 0;
        std::uint16_t uid = 0;
        std::uint16_t gid = 0;
        std::uint32_t mtime = 0;
        std::uint32_t inodeNumber = 0;
        if (!cursor.readU16(type) || !cursor.readU16(mode) || !cursor.readU16(uid) ||
            !cursor.readU16(gid) || !cursor.readU32(mtime) || !cursor.readU32(inodeNumber)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "inode header is truncated");
            failedInodes_.insert(reference);
            context_.markStructuralFailure();
            return nullptr;
        }
        (void)mtime;
        (void)uid;
        (void)gid;

        const InodeCategory category = categoryForType(type);
        if (category == InodeCategory::Invalid) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "unknown inode type " + std::to_string(type));
            failedInodes_.insert(reference);
            context_.markStructuralFailure();
            return nullptr;
        }

        auto record = std::make_unique<InodeRecord>();
        record->reference = reference;
        record->type = type;
        record->mode = mode;
        record->inodeNumber = inodeNumber;

        bool parsed = false;
        switch (category) {
        case InodeCategory::Directory:
            parsed = parseDirectoryInode(cursor, reference, path, *record);
            break;
        case InodeCategory::Regular:
            parsed = parseRegularInode(cursor, reference, path, *record);
            break;
        case InodeCategory::Symlink:
            parsed = parseSymlinkInode(cursor, reference, path, *record);
            break;
        case InodeCategory::Device:
            parsed = parseDeviceInode(cursor, reference, path, *record);
            break;
        case InodeCategory::Ipc:
            parsed = parseIpcInode(cursor, reference, path, *record);
            break;
        case InodeCategory::Invalid:
            break;
        }

        if (!parsed) {
            failedInodes_.insert(reference);
            context_.markStructuralFailure();
            return nullptr;
        }

        checkExpectedInodeNumber(*record, hasExpectedNumber, expectedNumber, path);
        ++context_.summary.inode_count;
        if (category == InodeCategory::Directory) {
            ++context_.summary.directories;
        } else if (category == InodeCategory::Regular) {
            ++context_.summary.regular_files;
        } else if (category == InodeCategory::Symlink) {
            ++context_.summary.symlinks;
        } else if (category == InodeCategory::Device) {
            ++context_.summary.device_nodes;
        }

        InodeRecord* result = record.get();
        inodeCache_.emplace(reference, std::move(record));
        return result;
    }

    bool parseDirectoryInode(MetadataCursor& cursor,
                             std::uint64_t reference,
                             const std::string& path,
                             InodeRecord& record) {
        if (isBasicInode(record.type)) {
            std::uint32_t startBlock = 0;
            std::uint32_t nlink = 0;
            std::uint16_t fileSize = 0;
            std::uint16_t offset = 0;
            std::uint32_t parent = 0;
            if (!cursor.readU32(startBlock) || !cursor.readU32(nlink) ||
                !cursor.readU16(fileSize) || !cursor.readU16(offset) ||
                !cursor.readU32(parent)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "basic directory inode body is truncated");
                return false;
            }
            (void)nlink;
            (void)parent;
            record.directoryStart = startBlock;
            record.directoryOffset = offset;
            record.directorySize = fileSize;
        } else {
            std::uint32_t nlink = 0;
            std::uint32_t fileSize = 0;
            std::uint32_t startBlock = 0;
            std::uint32_t parent = 0;
            std::uint16_t iCount = 0;
            std::uint16_t offset = 0;
            std::uint32_t xattr = 0;
            if (!cursor.readU32(nlink) || !cursor.readU32(fileSize) ||
                !cursor.readU32(startBlock) || !cursor.readU32(parent) ||
                !cursor.readU16(iCount) || !cursor.readU16(offset) ||
                !cursor.readU32(xattr)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "extended directory inode body is truncated");
                return false;
            }
            (void)nlink;
            (void)parent;
            (void)iCount;
            (void)xattr;
            record.directoryStart = startBlock;
            record.directoryOffset = offset;
            record.directorySize = fileSize;
        }

        if (record.directoryOffset >= kMetadataBlockSize) {
            context_.add(FindingCode::InvalidDirectoryEntry,
                         Severity::Error,
                         reference,
                         path,
                         "directory metadata offset is >= 8192");
            return false;
        }
        return true;
    }

    bool parseRegularInode(MetadataCursor& cursor,
                           std::uint64_t reference,
                           const std::string& path,
                           InodeRecord& record) {
        std::uint64_t startBlock = 0;
        std::uint64_t fileSize = 0;
        std::uint32_t fragment = kInvalidFragment;
        std::uint32_t fragmentOffset = 0;

        if (isBasicInode(record.type)) {
            std::uint32_t start32 = 0;
            std::uint32_t fileSize32 = 0;
            if (!cursor.readU32(start32) || !cursor.readU32(fragment) ||
                !cursor.readU32(fragmentOffset) || !cursor.readU32(fileSize32)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "basic regular inode body is truncated");
                return false;
            }
            startBlock = start32;
            fileSize = fileSize32;
        } else {
            std::uint64_t sparse = 0;
            std::uint32_t nlink = 0;
            std::uint32_t xattr = 0;
            if (!cursor.readU64(startBlock) || !cursor.readU64(fileSize) ||
                !cursor.readU64(sparse) || !cursor.readU32(nlink) ||
                !cursor.readU32(fragment) || !cursor.readU32(fragmentOffset) ||
                !cursor.readU32(xattr)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "extended regular inode body is truncated");
                return false;
            }
            (void)sparse;
            (void)nlink;
            (void)xattr;
        }

        const std::uint64_t blockSize = context_.superblock.blockSize;
        const std::uint64_t fullBlocks = blockSize == 0 ? 0 : fileSize / blockSize;
        const std::uint64_t tail = blockSize == 0 ? 0 : fileSize % blockSize;
        const bool hasFragment = fragment != kInvalidFragment;
        std::uint64_t blockCount = fullBlocks;
        if (!hasFragment && tail != 0) {
            ++blockCount;
        }

        if (context_.policy.max_blocks_per_file != 0 &&
            blockCount > context_.policy.max_blocks_per_file) {
            context_.add(FindingCode::ResourceLimitExceeded,
                         Severity::Error,
                         reference,
                         path,
                         "regular file block count exceeds policy limit");
            context_.markStructuralFailure();
            return false;
        }

        std::uint64_t dataCursor = startBlock;
        for (std::uint64_t index = 0; index < blockCount; ++index) {
            std::uint32_t encoded = 0;
            if (!cursor.readU32(encoded)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "regular file block list is truncated");
                return false;
            }

            if ((encoded & kDataBlockReservedMask) != 0) {
                context_.add(FindingCode::InvalidDataBlockSize,
                             Severity::Error,
                             dataCursor,
                             path,
                             "regular file block size uses reserved bits");
                return false;
            }

            const std::uint32_t physicalSize = encoded & kDataBlockSizeMask;
            const bool uncompressed = (encoded & kDataBlockUncompressed) != 0;
            std::uint64_t expectedLogical = blockSize;
            if (!hasFragment && tail != 0 && index + 1 == blockCount) {
                expectedLogical = tail;
            }

            if (physicalSize == 0) {
                continue;
            }

            if (physicalSize > blockSize) {
                context_.add(FindingCode::InvalidDataBlockSize,
                             Severity::Error,
                             dataCursor,
                             path,
                             "stored data block is larger than block_size");
                return false;
            }

            if (uncompressed && physicalSize != expectedLogical) {
                context_.add(FindingCode::InvalidDataBlockSize,
                             Severity::Error,
                             dataCursor,
                             path,
                             "uncompressed data block length does not match logical block length");
                context_.markStructuralFailure();
            }

            std::uint64_t end = 0;
            if (!checkedAdd(dataCursor, physicalSize, end)) {
                context_.add(FindingCode::FileBlockOutOfRange,
                             Severity::Error,
                             dataCursor,
                             path,
                             "data block range overflows");
                return false;
            }
            if (dataCursor < kSuperblockSize || end > context_.superblock.bytesUsed ||
                (context_.superblock.inodeTableStart != kInvalidTable &&
                 end > context_.superblock.inodeTableStart)) {
                context_.add(FindingCode::FileBlockOutOfRange,
                             Severity::Error,
                             dataCursor,
                             path,
                             "data block range is outside the data area before the inode table");
                context_.markStructuralFailure();
            } else {
                registerDataRange(dataCursor, end, reference, path);
            }

            if (!uncompressed && context_.policy.verify_compressed_data) {
                verifyDataBlock(dataCursor, physicalSize, expectedLogical, path);
            }

            dataCursor = end;
        }

        if (hasFragment) {
            if (fragment >= context_.superblock.fragments) {
                context_.add(FindingCode::FragmentOutOfRange,
                             Severity::Error,
                             reference,
                             path,
                             "fragment block index is outside the fragment table");
                context_.markStructuralFailure();
            }
            if (fragmentOffset >= blockSize) {
                context_.add(FindingCode::FragmentOffsetOutOfRange,
                             Severity::Error,
                             reference,
                             path,
                             "fragment offset is outside block_size");
                context_.markStructuralFailure();
            } else if (tail != 0 && tail > blockSize - fragmentOffset) {
                context_.add(FindingCode::FragmentOffsetOutOfRange,
                             Severity::Error,
                             reference,
                             path,
                             "fragment offset plus tail exceeds block_size");
                context_.markStructuralFailure();
            }
        }

        saturatingAdd(context_.summary.total_logical_bytes, fileSize);
        return true;
    }

    void registerDataRange(std::uint64_t start,
                           std::uint64_t end,
                           std::uint64_t owner,
                           const std::string& path) {
        const std::uint64_t length = end - start;
        saturatingAdd(context_.summary.total_physical_file_bytes, length);

        auto checkOverlap = [&](const DataRange& previous) {
            if (!(previous.start < end && start < previous.end)) {
                return;
            }
            if (previous.owner == owner) {
                context_.add(FindingCode::DataBlockOverlap,
                             Severity::Error,
                             start,
                             path,
                             "logical data blocks of the same inode overlap physically");
                context_.markStructuralFailure();
            } else {
                ++sharedRangeCount_;
                context_.add(FindingCode::SharedDataBlock,
                             Severity::Warning,
                             start,
                             path,
                             "physical data block is shared by multiple inodes");
            }
        };

        auto first = dataRanges_.lower_bound(start);
        if (first != dataRanges_.begin()) {
            auto previous = std::prev(first);
            for (const DataRange& range : previous->second) {
                checkOverlap(range);
            }
        }
        for (auto it = first; it != dataRanges_.end() && it->first < end; ++it) {
            for (const DataRange& range : it->second) {
                checkOverlap(range);
            }
        }

        dataRanges_[start].push_back(DataRange{start, end, owner, path});
    }

    void verifyDataBlock(std::uint64_t offset,
                         std::uint32_t storedSize,
                         std::uint64_t expectedLogical,
                         const std::string& path) {
        if (context_.decompressor == nullptr || !*context_.decompressor) {
            context_.add(FindingCode::UnsupportedCompression,
                         Severity::Error,
                         offset,
                         path,
                         "compressed data verification requested without a decompression callback");
            context_.markStructuralFailure();
            return;
        }

        if (offset > context_.imageSize ||
            context_.imageSize - static_cast<std::size_t>(offset) < storedSize) {
            return;
        }

        std::vector<std::uint8_t> output;
        bool succeeded = false;
        try {
            succeeded = (*context_.decompressor)(
                context_.superblock.compression,
                context_.image + static_cast<std::size_t>(offset),
                storedSize,
                static_cast<std::size_t>(context_.superblock.blockSize),
                output);
        } catch (...) {
            succeeded = false;
        }

        if (!succeeded) {
            context_.add(FindingCode::DecompressionFailed,
                         Severity::Error,
                         offset,
                         path,
                         "compressed data block decompression callback failed");
            context_.markStructuralFailure();
            return;
        }
        if (output.size() > context_.superblock.blockSize ||
            output.size() != expectedLogical) {
            context_.add(FindingCode::InvalidDataBlockSize,
                         Severity::Error,
                         offset,
                         path,
                         "decompressed data block does not match its logical size");
            context_.markStructuralFailure();
        }
        const double ratio = static_cast<double>(output.size()) /
                             static_cast<double>(std::max<std::uint32_t>(1, storedSize));
        if (context_.policy.max_expansion_ratio > 0.0 &&
            ratio > context_.policy.max_expansion_ratio) {
            context_.add(FindingCode::ExpansionRatioExceeded,
                         Severity::Error,
                         offset,
                         path,
                         "compressed data block expansion ratio exceeds policy");
        }
    }

    bool parseSymlinkInode(MetadataCursor& cursor,
                           std::uint64_t reference,
                           const std::string& path,
                           InodeRecord& record) {
        std::uint32_t nlink = 0;
        std::uint32_t targetSize = 0;
        if (!cursor.readU32(nlink) || !cursor.readU32(targetSize)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "symlink inode body is truncated");
            return false;
        }
        (void)nlink;

        if (context_.policy.max_symlink_target_size != 0 &&
            targetSize > context_.policy.max_symlink_target_size) {
            context_.add(FindingCode::ResourceLimitExceeded,
                         Severity::Error,
                         reference,
                         path,
                         "symlink target exceeds policy size limit");
            return false;
        }
        if (!cursor.readString(targetSize, record.symlinkTarget)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "symlink target is truncated");
            return false;
        }
        return true;
    }

    bool parseDeviceInode(MetadataCursor& cursor,
                          std::uint64_t reference,
                          const std::string& path,
                          InodeRecord& record) {
        std::uint32_t nlink = 0;
        std::uint32_t rdev = 0;
        if (!cursor.readU32(nlink) || !cursor.readU32(rdev)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "device inode body is truncated");
            return false;
        }
        (void)nlink;
        (void)rdev;
        if (record.type == 11 || record.type == 12) {
            std::uint32_t xattr = 0;
            if (!cursor.readU32(xattr)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "extended device inode body is truncated");
                return false;
            }
        }
        return true;
    }

    bool parseIpcInode(MetadataCursor& cursor,
                       std::uint64_t reference,
                       const std::string& path,
                       InodeRecord& record) {
        std::uint32_t nlink = 0;
        if (!cursor.readU32(nlink)) {
            context_.add(FindingCode::InvalidInode,
                         Severity::Error,
                         reference,
                         path,
                         "ipc inode body is truncated");
            return false;
        }
        (void)nlink;
        if (record.type >= 13) {
            std::uint32_t xattr = 0;
            if (!cursor.readU32(xattr)) {
                context_.add(FindingCode::InvalidInode,
                             Severity::Error,
                             reference,
                             path,
                             "extended ipc inode body is truncated");
                return false;
            }
        }
        return true;
    }

    void checkInodeSecurity(const InodeRecord& inode, const std::string& path) {
        const InodeCategory category = categoryForType(inode.type);
        if (category == InodeCategory::Device && context_.policy.warn_device_nodes) {
            context_.add(FindingCode::DeviceNode,
                         Severity::Warning,
                         inode.reference,
                         path,
                         std::string(typeName(inode.type)) + " node is present");
        }

        if (context_.policy.warn_suid_sgid && (inode.mode & 0x0c00u) != 0) {
            context_.add(FindingCode::PrivilegedMode,
                         Severity::Warning,
                         inode.reference,
                         path,
                         "inode carries SUID or SGID permission bits");
        }

        if (category == InodeCategory::Symlink) {
            checkSymlinkTarget(inode.symlinkTarget, path);
        }
    }

    void checkSymlinkTarget(const std::string& target, const std::string& linkPath) {
        if (target.find('\0') != std::string::npos) {
            context_.add(FindingCode::UnsafeSymlinkTarget,
                         Severity::Critical,
                         0,
                         linkPath,
                         "symlink target contains a NUL byte");
        }

        if (!target.empty() && target.front() == '/') {
            context_.add(FindingCode::SymlinkEscape,
                         Severity::Critical,
                         0,
                         linkPath,
                         "absolute symlink target escapes the image root");
            return;
        }

        std::vector<std::string> stack;
        std::size_t position = linkPath.empty() ? 0 : 1;
        while (position < linkPath.size()) {
            const std::size_t slash = linkPath.find('/', position);
            const std::size_t end = slash == std::string::npos ? linkPath.size() : slash;
            if (end > position) {
                stack.push_back(linkPath.substr(position, end - position));
            }
            if (slash == std::string::npos) {
                break;
            }
            position = slash + 1;
        }
        if (!stack.empty()) {
            stack.pop_back();
        }

        position = 0;
        while (position <= target.size()) {
            const std::size_t slash = target.find('/', position);
            const std::size_t end = slash == std::string::npos ? target.size() : slash;
            const std::string component = target.substr(position, end - position);

            if (component.empty() || component == ".") {
                // Nothing to do.
            } else if (component == "..") {
                if (stack.empty()) {
                    context_.add(FindingCode::SymlinkEscape,
                                 Severity::Critical,
                                 0,
                                 linkPath,
                                 "relative symlink target traverses above the image root");
                    return;
                }
                stack.pop_back();
            } else {
                stack.push_back(component);
            }

            if (slash == std::string::npos) {
                break;
            }
            position = slash + 1;
        }
    }

    std::string joinPath(const std::string& parent, const std::string& name) const {
        if (parent.empty() || parent == "/") {
            return "/" + name;
        }
        return parent + "/" + name;
    }

    bool validateName(const std::string& name,
                      std::uint64_t offset,
                      const std::string& directoryPath) {
        if (name.empty()) {
            context_.add(FindingCode::UnsafeName,
                         Severity::Error,
                         offset,
                         directoryPath,
                         "directory entry has an empty name");
            context_.markStructuralFailure();
            return false;
        }
        if (name.size() > 256) {
            context_.add(FindingCode::UnsafeName,
                         Severity::Error,
                         offset,
                         directoryPath,
                         "directory entry name exceeds the SquashFS 256-byte limit");
            context_.markStructuralFailure();
            return false;
        }
        if (name.find('/') != std::string::npos) {
            context_.add(FindingCode::PathTraversal,
                         Severity::Critical,
                         offset,
                         directoryPath,
                         "directory entry name contains '/'");
            context_.markStructuralFailure();
            return false;
        }
        if (name.find('\0') != std::string::npos) {
            context_.add(FindingCode::PathTraversal,
                         Severity::Critical,
                         offset,
                         directoryPath,
                         "directory entry name contains a NUL byte");
            context_.markStructuralFailure();
            return false;
        }
        if (name == "." || name == "..") {
            context_.add(FindingCode::PathTraversal,
                         Severity::Critical,
                         offset,
                         directoryPath,
                         "directory entry name is a dot or dot-dot component");
            context_.markStructuralFailure();
            return false;
        }
        return true;
    }

    bool walkDirectory(const InodeRecord& directory,
                       const std::string& path,
                       std::uint32_t depth) {
        if (context_.policy.max_directory_depth != 0 &&
            depth > context_.policy.max_directory_depth) {
            context_.add(FindingCode::DirectoryDepthExceeded,
                         Severity::Error,
                         directory.reference,
                         path,
                         "directory nesting exceeds policy depth");
            context_.markStructuralFailure();
            return false;
        }

        if (!visitedDirectories_.insert(directory.reference).second) {
            context_.add(FindingCode::DirectoryLoop,
                         Severity::Critical,
                         directory.reference,
                         path,
                         "directory inode was already visited (hard-link cycle)");
            context_.markStructuralFailure();
            return false;
        }

        if (directory.directorySize <= 3) {
            return true;
        }

        if (directory.directoryOffset >= kMetadataBlockSize) {
            context_.add(FindingCode::DirectoryMalformed,
                         Severity::Error,
                         directory.reference,
                         path,
                         "directory listing offset is >= 8192");
            context_.markStructuralFailure();
            return false;
        }

        MetadataCursor cursor(*directoryTable_, context_);
        if (!cursor.seek(directory.directoryStart, static_cast<std::uint16_t>(directory.directoryOffset))) {
            context_.add(FindingCode::DirectoryMalformed,
                         Severity::Error,
                         directory.reference,
                         path,
                         "cannot seek to the directory listing");
            context_.markStructuralFailure();
            return false;
        }

        std::uint64_t remaining = directory.directorySize;
        std::unordered_set<std::string> names;
        std::uint64_t totalEntries = 0;
        bool complete = true;

        while (remaining != 0) {
            // SquashFS directory file_size includes three logical bytes for the
            // virtual "." and ".." entries. Those bytes are not stored in the
            // directory metadata table.
            if (remaining <= 3) {
                break;
            }
            if (remaining < 12) {
                std::vector<std::uint8_t> tail(static_cast<std::size_t>(remaining), 0);
                if (!cursor.read(tail.data(), tail.size())) {
                    complete = false;
                    break;
                }
                context_.add(FindingCode::DirectoryMalformed,
                             Severity::Error,
                             cursor.currentAbsoluteOffset(),
                             path,
                             "directory listing has an incomplete trailing header");
                context_.markStructuralFailure();
                complete = false;
                break;
            }

            std::uint32_t count = 0;
            std::uint32_t startBlock = 0;
            std::uint32_t baseInode = 0;
            if (!cursor.readU32(count) || !cursor.readU32(startBlock) ||
                !cursor.readU32(baseInode)) {
                context_.add(FindingCode::DirectoryMalformed,
                             Severity::Error,
                             cursor.currentAbsoluteOffset(),
                             path,
                             "directory header is truncated");
                context_.markStructuralFailure();
                complete = false;
                break;
            }
            remaining -= 12;

            const std::uint64_t groupCount = static_cast<std::uint64_t>(count) + 1u;
            if (context_.policy.max_directory_entries != 0 &&
                groupCount > context_.policy.max_directory_entries) {
                context_.add(FindingCode::ResourceLimitExceeded,
                             Severity::Error,
                             cursor.currentAbsoluteOffset(),
                             path,
                             "directory entry group exceeds policy limit");
                context_.markStructuralFailure();
                complete = false;
                break;
            }
            if (groupCount > remaining / 9u) {
                context_.add(FindingCode::DirectoryMalformed,
                             Severity::Error,
                             cursor.currentAbsoluteOffset(),
                             path,
                             "directory header count does not fit in the listing");
                context_.markStructuralFailure();
                complete = false;
                break;
            }

            for (std::uint64_t entryIndex = 0; entryIndex < groupCount; ++entryIndex) {
                std::uint16_t inodeOffset = 0;
                std::int16_t inodeDeltaRaw = 0;
                std::uint16_t entryType = 0;
                std::uint16_t nameSizeMinusOne = 0;
                std::uint16_t deltaBits = 0;
                if (!cursor.readU16(inodeOffset) || !cursor.readU16(deltaBits) ||
                    !cursor.readU16(entryType) || !cursor.readU16(nameSizeMinusOne)) {
                    context_.add(FindingCode::DirectoryMalformed,
                                 Severity::Error,
                                 cursor.currentAbsoluteOffset(),
                                 path,
                                 "directory entry header is truncated");
                    context_.markStructuralFailure();
                    complete = false;
                    break;
                }
                remaining -= 8;
                inodeDeltaRaw = static_cast<std::int16_t>(deltaBits);

                const std::uint32_t nameLength = static_cast<std::uint32_t>(nameSizeMinusOne) + 1u;
                if (nameLength > remaining) {
                    context_.add(FindingCode::DirectoryMalformed,
                                 Severity::Error,
                                 cursor.currentAbsoluteOffset(),
                                 path,
                                 "directory entry name exceeds the listing");
                    context_.markStructuralFailure();
                    complete = false;
                    break;
                }

                std::string name;
                if (!cursor.readString(nameLength, name)) {
                    context_.add(FindingCode::DirectoryMalformed,
                                 Severity::Error,
                                 cursor.currentAbsoluteOffset(),
                                 path,
                                 "directory entry name is truncated");
                    context_.markStructuralFailure();
                    complete = false;
                    break;
                }
                remaining -= nameLength;

                const std::uint64_t entryOffset = cursor.currentAbsoluteOffset();
                const bool nameValid = validateName(name, entryOffset, path);
                if (!names.insert(name).second) {
                    context_.add(FindingCode::DuplicateDirectoryEntry,
                                 Severity::Error,
                                 entryOffset,
                                 path,
                                 "directory contains a duplicate entry name");
                    context_.markStructuralFailure();
                    complete = false;
                }

                ++totalEntries;
                if (context_.policy.max_directory_entries != 0 &&
                    totalEntries > context_.policy.max_directory_entries) {
                    context_.add(FindingCode::ResourceLimitExceeded,
                                 Severity::Error,
                                 entryOffset,
                                 path,
                                 "total directory entry count exceeds policy limit");
                    context_.markStructuralFailure();
                    complete = false;
                    break;
                }

                if (!nameValid) {
                    continue;
                }

                if (inodeOffset >= kMetadataBlockSize) {
                    context_.add(FindingCode::InvalidDirectoryEntry,
                                 Severity::Error,
                                 entryOffset,
                                 path,
                                 "directory entry inode offset is >= 8192");
                    context_.markStructuralFailure();
                    complete = false;
                    continue;
                }

                const std::int64_t signedInodeNumber =
                    static_cast<std::int64_t>(baseInode) + static_cast<std::int64_t>(inodeDeltaRaw);
                if (signedInodeNumber <= 0 ||
                    signedInodeNumber > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
                    context_.add(FindingCode::InvalidDirectoryEntry,
                                 Severity::Error,
                                 entryOffset,
                                 path,
                                 "directory entry inode number is invalid");
                    context_.markStructuralFailure();
                    complete = false;
                    continue;
                }

                const std::string childPath = joinPath(path, name);
                if (context_.policy.max_path_length != 0 &&
                    childPath.size() > context_.policy.max_path_length) {
                    context_.add(FindingCode::ResourceLimitExceeded,
                                 Severity::Error,
                                 entryOffset,
                                 path,
                                 "resolved path exceeds policy length");
                    context_.markStructuralFailure();
                    complete = false;
                    continue;
                }

                const std::uint64_t childReference =
                    (static_cast<std::uint64_t>(startBlock) << 16) | inodeOffset;
                InodeRecord* child = parseInode(
                    childReference,
                    childPath,
                    true,
                    static_cast<std::uint64_t>(signedInodeNumber));
                if (child == nullptr) {
                    complete = false;
                    continue;
                }

                if (categoryForType(entryType) == InodeCategory::Invalid ||
                    entryType != child->type) {
                    context_.add(FindingCode::InodeTypeMismatch,
                                 Severity::Error,
                                 entryOffset,
                                 childPath,
                                 "directory entry type does not match the referenced inode");
                    context_.markStructuralFailure();
                }

                checkInodeSecurity(*child, childPath);
                if (categoryForType(child->type) == InodeCategory::Directory) {
                    if (!walkDirectory(*child, childPath, depth + 1)) {
                        complete = false;
                    }
                }
            }

            if (!complete) {
                break;
            }
        }

        return complete;
    }

    void finalize() {
        InspectionSummary& summary = context_.summary;
        if (summary.image_size != 0) {
            summary.expansion_ratio =
                static_cast<double>(summary.total_logical_bytes) /
                static_cast<double>(summary.image_size);
        }

        const double limit = context_.policy.max_expansion_ratio;
        const bool ratioExceeded = limit > 0.0 && summary.expansion_ratio > limit;
        if (ratioExceeded) {
            context_.add(FindingCode::ExpansionRatioExceeded,
                         Severity::Critical,
                         0,
                         "/",
                         "total logical file bytes exceed the physical-image expansion budget");
        }
        if (ratioExceeded && sharedRangeCount_ != 0) {
            context_.add(FindingCode::BlockSharingBomb,
                         Severity::Critical,
                         0,
                         "/",
                         "shared physical blocks amplify logical data beyond the expansion budget");
        }

        if (context_.policy.max_metadata_expansion_ratio > 0.0 &&
            context_.compressedMetadataPhysicalBytes != 0) {
            const double metadataRatio =
                static_cast<double>(context_.compressedMetadataLogicalBytes) /
                static_cast<double>(context_.compressedMetadataPhysicalBytes);
            if (metadataRatio > context_.policy.max_metadata_expansion_ratio) {
                context_.add(FindingCode::MetadataExpansionLimit,
                             Severity::Error,
                             0,
                             "/",
                             "aggregate metadata expansion ratio exceeds policy");
            }
        }

        summary.ok = !summary.hasErrors();
        summary.admitted = summary.ok &&
            !(context_.policy.treat_warnings_as_errors &&
              summary.countSeverity(Severity::Warning) != 0);
        if (!summary.superblock_valid) {
            summary.ok = false;
            summary.admitted = false;
        }
    }
};

} // namespace

const char* toString(Severity severity) noexcept {
    switch (severity) {
    case Severity::Info:
        return "info";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    case Severity::Critical:
        return "critical";
    }
    return "unknown";
}

const char* toString(FindingCode code) noexcept {
    switch (code) {
    case FindingCode::None:
        return "none";
    case FindingCode::TruncatedImage:
        return "truncated_image";
    case FindingCode::InvalidMagic:
        return "invalid_magic";
    case FindingCode::UnsupportedVersion:
        return "unsupported_version";
    case FindingCode::InvalidBlockSize:
        return "invalid_block_size";
    case FindingCode::BlockLogMismatch:
        return "block_log_mismatch";
    case FindingCode::BytesUsedOutOfRange:
        return "bytes_used_out_of_range";
    case FindingCode::InvalidTableOffset:
        return "invalid_table_offset";
    case FindingCode::TablesNotOrdered:
        return "tables_not_ordered";
    case FindingCode::TableOverlap:
        return "table_overlap";
    case FindingCode::InvalidRootInode:
        return "invalid_root_inode";
    case FindingCode::InvalidMetadataBlock:
        return "invalid_metadata_block";
    case FindingCode::MetadataOutOfRange:
        return "metadata_out_of_range";
    case FindingCode::MetadataBlockEmpty:
        return "metadata_block_empty";
    case FindingCode::MetadataTooLarge:
        return "metadata_too_large";
    case FindingCode::UnsupportedCompression:
        return "unsupported_compression";
    case FindingCode::DecompressionFailed:
        return "decompression_failed";
    case FindingCode::MetadataExpansionLimit:
        return "metadata_expansion_limit";
    case FindingCode::MetadataBlockLimit:
        return "metadata_block_limit";
    case FindingCode::InvalidInode:
        return "invalid_inode";
    case FindingCode::InodeLimitExceeded:
        return "inode_limit_exceeded";
    case FindingCode::InodeNumberMismatch:
        return "inode_number_mismatch";
    case FindingCode::InodeTypeMismatch:
        return "inode_type_mismatch";
    case FindingCode::ResourceLimitExceeded:
        return "resource_limit_exceeded";
    case FindingCode::DirectoryMalformed:
        return "directory_malformed";
    case FindingCode::InvalidDirectoryEntry:
        return "invalid_directory_entry";
    case FindingCode::UnsafeName:
        return "unsafe_name";
    case FindingCode::DuplicateDirectoryEntry:
        return "duplicate_directory_entry";
    case FindingCode::PathTraversal:
        return "path_traversal";
    case FindingCode::DirectoryLoop:
        return "directory_loop";
    case FindingCode::DirectoryDepthExceeded:
        return "directory_depth_exceeded";
    case FindingCode::SymlinkEscape:
        return "symlink_escape";
    case FindingCode::UnsafeSymlinkTarget:
        return "unsafe_symlink_target";
    case FindingCode::DeviceNode:
        return "device_node";
    case FindingCode::PrivilegedMode:
        return "privileged_mode";
    case FindingCode::FileBlockOutOfRange:
        return "file_block_out_of_range";
    case FindingCode::InvalidDataBlockSize:
        return "invalid_data_block_size";
    case FindingCode::DataBlockOverlap:
        return "data_block_overlap";
    case FindingCode::SharedDataBlock:
        return "shared_data_block";
    case FindingCode::BlockSharingBomb:
        return "block_sharing_bomb";
    case FindingCode::FragmentOutOfRange:
        return "fragment_out_of_range";
    case FindingCode::FragmentOffsetOutOfRange:
        return "fragment_offset_out_of_range";
    case FindingCode::ExpansionRatioExceeded:
        return "expansion_ratio_exceeded";
    case FindingCode::IoError:
        return "io_error";
    }
    return "unknown";
}

bool InspectionSummary::hasFinding(FindingCode code) const noexcept {
    for (const SquashFsFinding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t InspectionSummary::countFindings(FindingCode code) const noexcept {
    std::size_t count = 0;
    for (const SquashFsFinding& finding : findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

std::size_t InspectionSummary::countSeverity(Severity severity) const noexcept {
    std::size_t count = 0;
    for (const SquashFsFinding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

bool InspectionSummary::hasErrors() const noexcept {
    for (const SquashFsFinding& finding : findings) {
        if (finding.severity == Severity::Error || finding.severity == Severity::Critical) {
            return true;
        }
    }
    return false;
}

SquashFsInspector::SquashFsInspector() = default;

SquashFsInspector::SquashFsInspector(InspectionPolicy policy)
    : policy_(std::move(policy)) {}

void SquashFsInspector::setPolicy(const InspectionPolicy& policy) {
    policy_ = policy;
}

const InspectionPolicy& SquashFsInspector::policy() const noexcept {
    return policy_;
}

void SquashFsInspector::setDecompressionCallback(DecompressionCallback callback) {
    decompressor_ = std::move(callback);
}

void SquashFsInspector::clearDecompressionCallback() {
    decompressor_ = DecompressionCallback();
}

InspectionSummary SquashFsInspector::inspect(const std::uint8_t* data, std::size_t size) const {
    try {
        InspectionEngine engine(data, size, policy_, &decompressor_);
        return engine.run();
    } catch (...) {
        InspectionSummary summary;
        summary.image_size = size;
        SquashFsFinding finding;
        finding.code = FindingCode::IoError;
        finding.severity = Severity::Critical;
        finding.path = "/";
        finding.message = "unexpected exception while inspecting image";
        summary.findings.push_back(std::move(finding));
        summary.ok = false;
        summary.admitted = false;
        return summary;
    }
}

InspectionSummary SquashFsInspector::inspect(const std::vector<std::uint8_t>& image) const {
    return inspect(image.data(), image.size());
}

InspectionSummary SquashFsInspector::inspectFile(const std::string& path) const {
    try {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input) {
            InspectionSummary summary;
            SquashFsFinding finding;
            finding.code = FindingCode::IoError;
            finding.severity = Severity::Critical;
            finding.path = "/";
            finding.message = "cannot open image file";
            summary.findings.push_back(std::move(finding));
            summary.ok = false;
            summary.admitted = false;
            return summary;
        }

        const std::streamoff end = input.tellg();
        if (end < 0 ||
            static_cast<std::uint64_t>(end) >
                static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            InspectionSummary summary;
            SquashFsFinding finding;
            finding.code = FindingCode::IoError;
            finding.severity = Severity::Critical;
            finding.path = "/";
            finding.message = "cannot determine image file size";
            summary.findings.push_back(std::move(finding));
            summary.ok = false;
            summary.admitted = false;
            return summary;
        }

        std::vector<std::uint8_t> image(static_cast<std::size_t>(end));
        input.seekg(0, std::ios::beg);
        if (!image.empty()) {
            input.read(reinterpret_cast<char*>(image.data()),
                       static_cast<std::streamsize>(image.size()));
            if (!input) {
                InspectionSummary summary;
                SquashFsFinding finding;
                finding.code = FindingCode::IoError;
                finding.severity = Severity::Critical;
                finding.path = "/";
                finding.message = "cannot read image file";
                summary.findings.push_back(std::move(finding));
                summary.ok = false;
                summary.admitted = false;
                return summary;
            }
        }
        return inspect(image);
    } catch (...) {
        InspectionSummary summary;
        SquashFsFinding finding;
        finding.code = FindingCode::IoError;
        finding.severity = Severity::Critical;
        finding.path = "/";
        finding.message = "I/O exception while reading image file";
        summary.findings.push_back(std::move(finding));
        summary.ok = false;
        summary.admitted = false;
        return summary;
    }
}

} // namespace squashfs
