#include "cramfs_guard/cramfs_guard.hpp"

#include "crc32.hpp"
#include "le_reader.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace cramfs_guard {

namespace {

using detail::ByteReader;
using detail::InodeBits;
using detail::crc32Ieee;
using detail::decodeInode;
using detail::readPaddedName;

/// Interval index used to detect overlapping structural ranges in log time.
/// Intervals are half-open [lo, hi).
class IntervalIndex {
public:
    /// Returns true if `[lo, hi)` overlaps any previously inserted interval.
    bool overlaps(std::uint64_t lo, std::uint64_t hi) const {
        if (lo >= hi) return false;
        auto it = ranges_.upper_bound({lo, std::numeric_limits<std::uint64_t>::max()});
        if (it != ranges_.begin()) {
            const auto predecessor = std::prev(it);
            if (predecessor->second > lo) return true;
        }
        it = ranges_.lower_bound({lo, 0});
        for (; it != ranges_.end() && it->first < hi; ++it) {
            if (it->second > lo) return true;
        }
        return false;
    }

    void insert(std::uint64_t lo, std::uint64_t hi) {
        if (lo < hi) ranges_.insert({lo, hi});
    }

private:
    std::set<std::pair<std::uint64_t, std::uint64_t>> ranges_;
};

std::string joinPath(const std::string& parent, const std::string& name) {
    if (parent.empty() || parent == "/") return "/" + name;
    return parent + "/" + name;
}

std::string parentPath(const std::string& path) {
    if (path.empty() || path == "/") return "/";
    const std::size_t slash = path.rfind('/');
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

std::vector<std::string> splitComponents(const std::string& text) {
    std::vector<std::string> components;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t slash = text.find('/', start);
        const std::string part = (slash == std::string::npos)
                                     ? text.substr(start)
                                     : text.substr(start, slash - start);
        if (!part.empty()) components.push_back(part);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return components;
}

struct LinkResolution {
    bool escapesRoot = false;
    std::string normalized;
};

/// Lexically resolve a symlink target against the logical image tree.
/// Unlike a kernel VFS, parent-directory `..` components are not clamped at
/// the image root: an overflowing `..` chain means the extracted link would
/// escape the ingestion root.
LinkResolution resolveLinkTarget(const std::string& parentPath_,
                                 const std::string& target) {
    std::vector<std::string> stack = splitComponents(parentPath_);
    const bool absolute = !target.empty() && target.front() == '/';
    if (absolute) stack.clear();

    std::uint64_t overflow = 0;
    for (const std::string& component : splitComponents(target)) {
        if (component == ".") continue;
        if (component == "..") {
            if (!stack.empty()) {
                stack.pop_back();
            } else {
                ++overflow;
            }
        } else {
            stack.push_back(component);
        }
    }

    std::string normalized;
    if (overflow > 0) {
        for (std::uint64_t i = 0; i < overflow; ++i) normalized += "../";
        for (const std::string& component : stack) normalized += component + "/";
        if (!stack.empty()) normalized.pop_back();
    } else {
        normalized = "/";
        for (const std::string& component : stack) {
            normalized += component;
            normalized += '/';
        }
        if (normalized.size() > 1) normalized.pop_back();
    }
    return {overflow > 0, normalized};
}

class ValidatorEngine {
public:
    ValidatorEngine(const std::uint8_t* data, std::size_t size, Config config)
        : reader_(data, size), config_(std::move(config)) {}

    Report run() {
        report_.stats.imageBytes = reader_.size();
        checkSuperblock();
        if (abortTraversal_) return std::move(report_);

        InodeBits root;
        if (!decodeInode(reader_, kRootInodeOffset, root)) {
            addIssue(IssueCode::ImageTooShort, Severity::Error, "/",
                     kRootInodeOffset,
                     "embedded root inode record at offset 40 is truncated");
            return std::move(report_);
        }
        ++report_.stats.inodeRecordsVisited;
        if ((root.mode & kModeTypeMask) != kTypeDirectory) {
            addIssue(IssueCode::RootInodeInvalid, Severity::Error, "/",
                     kRootInodeOffset,
                     "embedded root inode is not a directory (mode=0x" +
                         toHex(root.mode) + ")");
            return std::move(report_);
        }
        ++report_.stats.directories;

        seenInodeOffsets_.insert(kRootInodeOffset);
        nodeIntervals_.insert(kRootInodeOffset,
                              kRootInodeOffset + kInodeRecordSize);
        scanDirectory(kRootInodeOffset, "/", root, /*depth=*/0);
        report_.completed = true;
        return std::move(report_);
    }

private:
    ByteReader reader_;
    Config config_;
    Report report_;
    bool abortTraversal_ = false;

    std::unordered_set<std::uint64_t> seenInodeOffsets_;
    IntervalIndex nodeIntervals_;
    IntervalIndex blockIntervals_;

    static std::string toHex(std::uint64_t value) {
        std::ostringstream out;
        out << std::hex << value;
        return out.str();
    }

    void addIssue(IssueCode code, Severity severity, const std::string& path,
                  std::uint64_t offset, std::string message) {
        report_.issues.push_back(
            Issue{code, severity, path, offset, std::move(message)});
    }

    void checkSuperblock() {
        if (reader_.size() < kSuperHeaderSize) {
            addIssue(IssueCode::ImageTooShort, Severity::Error, "/", 0,
                     "image is " + std::to_string(reader_.size()) +
                         " byte(s); superblock header requires " +
                         std::to_string(kSuperHeaderSize) + " bytes");
            abortTraversal_ = true;
            return;
        }

        const std::uint32_t magic = reader_.u32(0);
        if (magic != kCramFsMagic) {
            addIssue(IssueCode::BadMagic, Severity::Error, "/", 0,
                     "bad magic 0x" + toHex(magic) + " (expected 0x" +
                         toHex(kCramFsMagic) +
                         "); not a little-endian CramFS image at offset 0");
            abortTraversal_ = true;
            return;
        }

        const std::string signature(
            reinterpret_cast<const char*>(reader_.ptr(16)),
            kCramFsSignatureLength);
        if (signature != std::string(kCramFsSignature, kCramFsSignatureLength)) {
            addIssue(IssueCode::BadSignature, Severity::Error, "/", 16,
                     "signature field is not \"Compressed ROMFS\"");
        }

        const std::uint32_t declaredSize = reader_.u32(4);
        report_.stats.declaredSize = declaredSize;
        if (config_.checkDeclaredSize) {
            if (declaredSize > reader_.size()) {
                addIssue(IssueCode::DeclaredSizeMismatch, Severity::Error, "/",
                         4,
                         "superblock size " + std::to_string(declaredSize) +
                             " exceeds actual image length " +
                             std::to_string(reader_.size()) +
                             " (truncated image)");
            } else if (declaredSize < reader_.size()) {
                addIssue(IssueCode::DeclaredSizeMismatch, Severity::Warning, "/",
                         4,
                         "superblock size " + std::to_string(declaredSize) +
                             " is smaller than actual image length " +
                             std::to_string(reader_.size()) +
                             " (trailing bytes after declared filesystem)");
            }
        }

        if (config_.verifyCrc) {
            if (verifySuperblockCrc()) {
                report_.crcOk = true;
            } else {
                addIssue(IssueCode::CrcMismatch, Severity::Error, "/",
                         kFsidCrcOffset,
                         "superblock fsidcrc does not match the CRC-32 of the "
                         "superblock record (corruption or tampering)");
            }
        }

        if (reader_.size() < kSuperRecordSize) {
            addIssue(IssueCode::ImageTooShort, Severity::Error, "/",
                     kRootInodeOffset,
                     "image ends before the embedded root inode record (" +
                         std::to_string(kSuperRecordSize) + " bytes required)");
            abortTraversal_ = true;
        }
    }

    /// Verify fsidcrc against the classic 52-byte superblock record and, as a
    /// compatibility fallback, the 40-byte header-only coverage. The fsidcrc
    /// field itself is zeroed while computing.
    bool verifySuperblockCrc() const {
        const std::uint32_t storedCrc = reader_.u32(kFsidCrcOffset);

        if (reader_.size() >= kSuperRecordSize) {
            std::vector<std::uint8_t> record(
                reader_.ptr(0), reader_.ptr(0) + kSuperRecordSize);
            record[kFsidCrcOffset] = 0;
            record[kFsidCrcOffset + 1] = 0;
            record[kFsidCrcOffset + 2] = 0;
            record[kFsidCrcOffset + 3] = 0;
            if (crc32Ieee(record.data(), record.size()) == storedCrc) {
                return true;
            }
        }

        std::vector<std::uint8_t> header(reader_.ptr(0),
                                         reader_.ptr(0) + kSuperHeaderSize);
        header[kFsidCrcOffset] = 0;
        header[kFsidCrcOffset + 1] = 0;
        header[kFsidCrcOffset + 2] = 0;
        header[kFsidCrcOffset + 3] = 0;
        return crc32Ieee(header.data(), header.size()) == storedCrc;
    }

    void visitChild(std::uint64_t inodeOffset, const std::string& path,
                   const InodeBits& inode, std::uint64_t depth) {
        report_.stats.maxDepthReached =
            std::max(report_.stats.maxDepthReached, depth);

        if (seenInodeOffsets_.find(inodeOffset) != seenInodeOffsets_.end()) {
            addIssue(IssueCode::DirectoryCycle, Severity::Error, path,
                     inodeOffset,
                     "inode record at offset 0x" + toHex(inodeOffset) +
                         " was already visited; parent/child/sibling offset "
                         "ring or aliased directory (recursive loop)");
            return;
        }
        seenInodeOffsets_.insert(inodeOffset);

        if (depth > config_.maxRecursionDepth) {
            addIssue(IssueCode::RecursionDepthExceeded, Severity::Error, path,
                     inodeOffset,
                     "directory nesting depth " + std::to_string(depth) +
                         " exceeds configured limit " +
                         std::to_string(config_.maxRecursionDepth));
            return;
        }

        switch (inode.mode & kModeTypeMask) {
            case kTypeDirectory:
                ++report_.stats.directories;
                scanDirectory(inodeOffset, path, inode, depth);
                break;
            case kTypeRegular:
                ++report_.stats.regularFiles;
                checkRegularFile(path, inodeOffset, inode);
                break;
            case kTypeSymlink:
                ++report_.stats.symlinks;
                checkSymlink(path, inodeOffset, inode);
                break;
            case kTypeBlockDevice:
            case kTypeCharDevice:
            case kTypeFifo:
            case kTypeSocket:
                ++report_.stats.specialFiles;
                if (inode.offsetUnits != 0) {
                    addIssue(IssueCode::ZeroSizeOffsetMismatch, Severity::Warning,
                             path, inodeOffset + 8,
                             "special inode carries a non-zero data offset "
                             "(expected 0 for devices/fifos/sockets)");
                }
                break;
            default:
                addIssue(IssueCode::UnsupportedInodeType, Severity::Warning,
                         path, inodeOffset,
                         "unknown inode type bits 0x" +
                             toHex(inode.mode & kModeTypeMask) +
                             " (mode=0x" + toHex(inode.mode) + ")");
                break;
        }
    }

    void scanDirectory(std::uint64_t inodeOffset, const std::string& path,
                       const InodeBits& directory, std::uint64_t depth) {
        const std::uint64_t streamStart = directory.dataOffset;
        const std::uint64_t streamLength = directory.size;
        const std::uint64_t streamEnd = streamStart + streamLength;

        if (streamStart < kSuperRecordSize) {
            addIssue(IssueCode::OffsetOutOfBounds, Severity::Error, path,
                     inodeOffset + 8,
                     "directory offset expands to 0x" + toHex(streamStart) +
                         ", inside the superblock/root-inode record "
                         "(minimum 0x" + toHex(kSuperRecordSize) + ")");
            return;
        }
        if (streamEnd > reader_.size() ||
            !reader_.inBounds(streamStart, streamLength)) {
            addIssue(IssueCode::OffsetOutOfBounds, Severity::Error, path,
                     inodeOffset + 8,
                     "directory child stream [0x" + toHex(streamStart) + ", 0x" +
                         toHex(streamEnd) + ") extends beyond image length " +
                         std::to_string(reader_.size()));
            return;
        }

        std::uint64_t position = 0;
        while (position + kInodeRecordSize <= streamLength) {
            const std::uint64_t entryOffset = streamStart + position;
            InodeBits child;
            if (!decodeInode(reader_, entryOffset, child)) {
                addIssue(IssueCode::InodeTruncated, Severity::Error, path,
                         entryOffset,
                         "child inode record at 0x" + toHex(entryOffset) +
                             " is truncated");
                break;
            }

            const std::uint64_t nameRecord = child.nameRecordBytes;
            const std::uint64_t nameOffset = entryOffset + kInodeRecordSize;
            const std::uint64_t nameEnd = nameOffset + nameRecord;

            if (child.namelenWords == 0) {
                addIssue(IssueCode::EmptyName, Severity::Error, path,
                         entryOffset + 8,
                         "directory entry at 0x" + toHex(entryOffset) +
                             " has a zero namelen field");
                break;
            }
            const std::string name = readPaddedName(reader_, nameOffset,
                                                    nameRecord);
            const std::string childPath = joinPath(path, name);

            if (nodeIntervals_.overlaps(entryOffset, nameEnd)) {
                addIssue(IssueCode::ChildIntervalOverlap, Severity::Error,
                         childPath, entryOffset,
                         "node interval [0x" + toHex(entryOffset) + ", 0x" +
                             toHex(nameEnd) +
                             ") (inode+name) overlaps another visited node "
                             "interval; malformed directory offset/stride");
            }
            nodeIntervals_.insert(entryOffset, nameEnd);
            ++report_.stats.inodeRecordsVisited;

            if (nameEnd > streamEnd ||
                !reader_.inBounds(nameOffset, nameRecord)) {
                addIssue(IssueCode::NameTruncated, Severity::Error, path,
                         nameOffset,
                         "name record [0x" + toHex(nameOffset) + ", 0x" +
                             toHex(nameEnd) + ") (namelen words=" +
                             std::to_string(child.namelenWords) +
                             ") escapes the directory stream/image");
                break;
            }

            visitChild(entryOffset, childPath, child, depth + 1);

            position += kInodeRecordSize + nameRecord;
        }

        if (position < streamLength) {
            addIssue(IssueCode::InodeTruncated, Severity::Error, path,
                     streamStart + position,
                     "directory stream has " +
                         std::to_string(streamLength - position) +
                         " trailing byte(s) shorter than a full inode record");
        }
    }

    void checkRegularFile(const std::string& path, std::uint64_t inodeOffset,
                          const InodeBits& inode) {
        const std::uint64_t fileSize = inode.size;
        if (fileSize == 0) {
            if (inode.offsetUnits != 0) {
                addIssue(IssueCode::ZeroSizeOffsetMismatch, Severity::Warning,
                         path, inodeOffset + 8,
                         "zero-size regular file has non-zero block-table "
                         "offset units " + std::to_string(inode.offsetUnits));
            }
            return;
        }
        if (inode.offsetUnits == 0) {
            addIssue(IssueCode::BlockTableOutOfBounds, Severity::Error, path,
                     inodeOffset + 8,
                     "non-empty regular file (size=" + std::to_string(fileSize) +
                         ") has a zero block-pointer-table offset");
            return;
        }

        const std::uint64_t tableOffset = inode.dataOffset;
        const std::uint64_t blockCount =
            (fileSize + kDefaultBlockSize - 1) / kDefaultBlockSize;
        const std::uint64_t tableBytes = blockCount * sizeof(std::uint32_t);

        if (tableOffset < kSuperRecordSize ||
            !reader_.inBounds(tableOffset, tableBytes)) {
            addIssue(IssueCode::BlockTableOutOfBounds, Severity::Error, path,
                     tableOffset,
                     "block pointer table [0x" + toHex(tableOffset) + ", 0x" +
                         toHex(tableOffset + tableBytes) +
                         ") for " + std::to_string(blockCount) +
                         " block(s) escapes the image (length=" +
                         std::to_string(reader_.size()) + ")");
            return;
        }

        report_.stats.blockPointers += blockCount;
        const std::uint64_t tableEnd = tableOffset + tableBytes;
        std::uint64_t previousEnd = tableEnd;  // Block 0 starts after its table.
        std::uint32_t previousPointer = 0;

        for (std::uint64_t index = 0; index < blockCount; ++index) {
            const std::size_t entryOffset =
                static_cast<std::size_t>(tableOffset + index * 4);
            const std::uint32_t rawPointer = reader_.u32(entryOffset);
            const std::uint32_t endPointer = rawPointer & kBlockPointerMask;
            ++report_.stats.dataBlocks;

            if (static_cast<std::uint64_t>(endPointer) > reader_.size()) {
                addIssue(IssueCode::BlockPointerOutOfRange, Severity::Error,
                         path, entryOffset,
                         "block pointer # " + std::to_string(index) +
                         " raw=0x" + toHex(rawPointer) + " masked=0x" +
                             toHex(endPointer) +
                             " points beyond image length " +
                             std::to_string(reader_.size()));
                return;
            }

            const std::uint64_t blockStart = previousEnd;
            const std::uint64_t blockEnd = endPointer;

            if (index > 0 && endPointer <= previousPointer) {
                addIssue(IssueCode::BlockPointerNotMonotonic, Severity::Error,
                         path, entryOffset,
                         "block pointer table is not strictly increasing at # " +
                             std::to_string(index) + ": 0x" +
                             toHex(previousPointer) + " -> 0x" +
                             toHex(endPointer));
                return;
            }
            if (blockEnd <= blockStart) {
                addIssue(IssueCode::BlockSpanInvalid, Severity::Error, path,
                         entryOffset,
                         "block # " + std::to_string(index) +
                             " has non-positive stored span [0x" +
                             toHex(blockStart) + ", 0x" + toHex(blockEnd) +
                             ")");
                return;
            }

            if (blockIntervals_.overlaps(blockStart, blockEnd)) {
                addIssue(IssueCode::DataBlockOverlap, Severity::Error, path,
                         entryOffset,
                         "data block # " + std::to_string(index) +
                             " interval [0x" + toHex(blockStart) + ", 0x" +
                             toHex(blockEnd) +
                             ") overlaps another file's data block");
            }
            blockIntervals_.insert(blockStart, blockEnd);

            const std::uint64_t uncompressedBytes =
                std::min<std::uint64_t>(kDefaultBlockSize,
                                        fileSize - index * kDefaultBlockSize);
            const double ratio =
                static_cast<double>(uncompressedBytes) /
                static_cast<double>(blockEnd - blockStart);
            report_.stats.maxCompressionRatio =
                std::max(report_.stats.maxCompressionRatio, ratio);
            if (ratio >= config_.highCompressionRatioThreshold) {
                ++report_.stats.highRatioBlocks;
                addIssue(IssueCode::HighCompressionRatio, Severity::Warning,
                         path, entryOffset,
                         "block # " + std::to_string(index) + " expansion ratio " +
                             std::to_string(ratio) + "x (uncompressed " +
                             std::to_string(uncompressedBytes) +
                             " bytes vs stored span " +
                             std::to_string(blockEnd - blockStart) +
                             " bytes) >= threshold " +
                             std::to_string(config_.highCompressionRatioThreshold) +
                             "x; decompression-bomb risk");
            }

            previousEnd = blockEnd;
            previousPointer = endPointer;
        }
    }

    void checkSymlink(const std::string& path, std::uint64_t inodeOffset,
                      const InodeBits& inode) {
        const std::uint64_t targetLength = inode.size;
        const std::uint64_t targetOffset = inode.dataOffset;

        if (targetLength == 0) {
            addIssue(IssueCode::SymlinkTargetInvalid, Severity::Warning, path,
                     inodeOffset + 4, "symlink has an empty target");
            return;
        }
        if (targetOffset < kSuperRecordSize ||
            !reader_.inBounds(targetOffset, targetLength)) {
            addIssue(IssueCode::SymlinkTargetTruncated, Severity::Error, path,
                     targetOffset,
                     "symlink target [0x" + toHex(targetOffset) + ", 0x" +
                         toHex(targetOffset + targetLength) +
                         ") escapes the image (length=" +
                         std::to_string(reader_.size()) + ")");
            return;
        }

        std::string target(
            reinterpret_cast<const char*>(reader_.ptr(
                static_cast<std::size_t>(targetOffset))),
            static_cast<std::size_t>(targetLength));
        const std::size_t embeddedNul = target.find('\0');
        if (embeddedNul != std::string::npos) {
            addIssue(IssueCode::SymlinkTargetInvalid, Severity::Warning, path,
                     targetOffset + embeddedNul,
                     "symlink target contains an embedded NUL byte");
            target.resize(embeddedNul);
        }

        const LinkResolution resolution =
            resolveLinkTarget(parentPath(path), target);
        if (resolution.escapesRoot) {
            addIssue(IssueCode::SymlinkEscape, Severity::Error, path,
                     targetOffset,
                     "symlink target \"" + target + "\" resolves to \"" +
                         resolution.normalized +
                         "\" which escapes the image root directory");
        }
    }
};

}  // namespace

Report validateImage(const std::uint8_t* data, std::size_t size,
                     const Config& config) {
    ValidatorEngine engine(data, size, config);
    return engine.run();
}

Report validateImage(const std::vector<std::uint8_t>& image,
                     const Config& config) {
    return validateImage(image.data(), image.size(), config);
}

Report validateFile(const std::string& path, const Config& config) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        Report report;
        report.issues.push_back(Issue{
            IssueCode::IoError, Severity::Error, "/", 0,
            "cannot open image file for reading: " + path});
        return report;
    }

    const std::streamoff length = file.tellg();
    if (length < 0) {
        Report report;
        report.issues.push_back(Issue{
            IssueCode::IoError, Severity::Error, "/", 0,
            "cannot determine image file size: " + path});
        return report;
    }
    file.seekg(0, std::ios::beg);

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 &&
        !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        Report report;
        report.issues.push_back(Issue{
            IssueCode::IoError, Severity::Error, "/", 0,
            "failed to read image file contents: " + path});
        return report;
    }
    return validateImage(buffer, config);
}

}  // namespace cramfs_guard
