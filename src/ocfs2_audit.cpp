#include "ocfs2/ocfs2_audit.h"

#include "ocfs2/ocfs2_layout.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace ocfs2_audit {

bool Report::ok() const noexcept {
    return errorCount() == 0;
}

std::size_t Report::errorCount() const noexcept {
    return static_cast<std::size_t>(std::count_if(
        issues.begin(), issues.end(), [](const Issue &issue) {
            return issue.severity == Severity::Error;
        }));
}

namespace {

using layout::kExtentBlockSignature;
using layout::kGroupDescSignature;
using layout::kInodeSignature;
using layout::kSuperBlockSignature;

constexpr std::uint64_t kCheckedCrcSeed = 0xFFFFFFFFu;

[[nodiscard]] std::uint32_t crc32State(
    const std::uint8_t *data, std::size_t length,
    const std::array<std::uint32_t, 256> &table,
    std::uint32_t initial) noexcept {
    std::uint32_t crc = initial;
    for (std::size_t index = 0; index < length; ++index) {
        crc = table[(crc ^ data[index]) & 0xFFu] ^ (crc >> 8u);
    }
    return crc;
}

[[nodiscard]] const std::array<std::uint32_t, 256> &castagnoliTable() noexcept {
    static const std::array<std::uint32_t, 256> table = []() {
        std::array<std::uint32_t, 256> result{};
        for (std::uint32_t index = 0; index < 256u; ++index) {
            std::uint32_t value = index;
            for (std::uint32_t bit = 0; bit < 8u; ++bit) {
                value = (value >> 1u) ^
                        ((value & 1u) ? 0x82F63B78u : 0u);
            }
            result[index] = value;
        }
        return result;
    }();
    return table;
}

[[nodiscard]] const std::array<std::uint32_t, 256> &ieeeTable() noexcept {
    static const std::array<std::uint32_t, 256> table = []() {
        std::array<std::uint32_t, 256> result{};
        for (std::uint32_t index = 0; index < 256u; ++index) {
            std::uint32_t value = index;
            for (std::uint32_t bit = 0; bit < 8u; ++bit) {
                value = (value >> 1u) ^
                        ((value & 1u) ? 0xEDB88320u : 0u);
            }
            result[index] = value;
        }
        return result;
    }();
    return table;
}

[[nodiscard]] std::uint16_t readLe16(const std::uint8_t *p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8u);
}

[[nodiscard]] std::uint32_t readLe32(const std::uint8_t *p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) |
           (static_cast<std::uint32_t>(p[3]) << 24u);
}

[[nodiscard]] std::uint64_t readLe64(const std::uint8_t *p) noexcept {
    return static_cast<std::uint64_t>(readLe32(p)) |
           (static_cast<std::uint64_t>(readLe32(p + 4)) << 32u);
}

[[nodiscard]] bool signatureMatches(const std::uint8_t *p, const char *signature) noexcept {
    const std::size_t length = std::strlen(signature);
    return std::memcmp(p, signature, length) == 0 && p[length] == 0;
}

[[nodiscard]] bool checkedMultiply(std::uint64_t a,
                                  std::uint64_t b,
                                  std::uint64_t &result) noexcept {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    result = a * b;
    return true;
}

[[nodiscard]] std::string hexValue(std::uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

struct SuperInfo {
    std::uint32_t blockSize = 0;
    std::uint32_t clusterSize = 0;
    std::uint32_t blocksPerCluster = 0;
    std::uint32_t blocksizeBits = 0;
    std::uint32_t clustersizeBits = 0;
    std::uint64_t totalBlocks = 0;
    std::uint64_t rootBlkno = 0;
    std::uint64_t systemDirBlkno = 0;
    std::uint64_t firstClusterGroup = 0;
    std::uint32_t featureIncompat = 0;
    std::uint32_t featureRoCompat = 0;
};

struct ExtentListInfo {
    std::size_t offset = 0;
    std::uint16_t treeDepth = 0;
    std::uint16_t count = 0;
    std::uint16_t nextFree = 0;
    std::size_t capacity = 0;
};

struct PhysicalRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t inode = 0;
    bool refcount = false;
};

class Scanner {
public:
    Scanner(std::uint64_t imageSize, ByteReader reader, const ScanOptions &options)
        : imageSize_(imageSize), reader_(std::move(reader)), options_(options) {}

    [[nodiscard]] Report run();

private:
    void addIssue(IssueCode code, std::uint64_t block, std::uint64_t inode,
                  std::string message);
    [[nodiscard]] bool readAt(std::uint64_t offset, void *destination,
                              std::size_t length) const;
    [[nodiscard]] bool readPrefix(std::uint64_t blockNo, std::uint8_t *destination,
                                  std::size_t length);
    [[nodiscard]] const std::uint8_t *readBlock(std::uint64_t blockNo);
    [[nodiscard]] bool discoverSuperblock();
    [[nodiscard]] bool verifyBlockCheck(std::uint64_t blockNo,
                                        std::size_t checkOffset);
    void collectMetadataSignatures();
    void processInode(std::uint64_t blockNo, bool explicitCandidate);
    void validateInlineInode(std::uint64_t blockNo, const std::uint8_t *block,
                             std::uint32_t flags, std::uint16_t dynFeatures,
                             std::uint64_t iSize, std::uint32_t iClusters);
    void validateExtentTree(std::uint64_t blockNo, const std::uint8_t *inode,
                            std::uint16_t dynFeatures,
                            std::uint32_t iClusters);
    [[nodiscard]] bool readExtentList(std::uint64_t blockNo, std::size_t listOffset,
                                      ExtentListInfo &list);
    void walkExtentList(std::uint64_t metadataBlock, const std::uint8_t *blockData,
                        std::size_t listOffset, std::uint16_t expectedDepth,
                        bool root, std::uint64_t inodeBlock,
                        bool refcount,
                        std::set<std::uint64_t> &visited,
                        std::uint64_t &leafClusters);
    void validatePhysicalExtent(std::uint64_t recordBlockNo,
                                std::uint64_t inodeBlock,
                                std::uint32_t cpos,
                                std::uint32_t clusters,
                                std::uint64_t physicalBlock,
                                bool refcount);
    void validateChainAllocator(std::uint64_t blockNo,
                                const std::uint8_t *inode);
    void checkGroupOverlaps();
    void checkCrossFileOverlaps();
    [[nodiscard]] bool blockInBounds(std::uint64_t blockNo) const;
    [[nodiscard]] bool metadataBlockInRange(std::uint64_t start,
                                            std::uint64_t end) const;
    [[nodiscard]] bool reserveStep(std::uint64_t inodeBlock);

    std::uint64_t imageSize_;
    ByteReader reader_;
    ScanOptions options_;
    Report report_;
    SuperInfo super_;
    std::map<std::uint64_t, std::vector<std::uint8_t>> blockCache_;
    std::set<std::uint64_t> metadataBlocks_;
    std::set<std::uint64_t> processedInodes_;
    std::vector<PhysicalRange> physicalRanges_;
    std::vector<PhysicalRange> groupRanges_;
    std::uint64_t traversalSteps_ = 0;
};

bool Scanner::readAt(std::uint64_t offset, void *destination,
                     std::size_t length) const {
    if (offset > imageSize_ || length > imageSize_ - offset) {
        return false;
    }
    return reader_(offset, destination, length);
}

bool Scanner::readPrefix(std::uint64_t blockNo, std::uint8_t *destination,
                         std::size_t length) {
    if (!blockInBounds(blockNo) || length > super_.blockSize) {
        return false;
    }
    std::uint64_t offset = 0;
    if (!checkedMultiply(blockNo, super_.blockSize, offset)) {
        return false;
    }
    return readAt(offset, destination, length);
}

bool Scanner::blockInBounds(std::uint64_t blockNo) const {
    return super_.totalBlocks != 0 && blockNo < super_.totalBlocks;
}

bool Scanner::metadataBlockInRange(std::uint64_t start,
                                   std::uint64_t end) const {
    auto iterator = metadataBlocks_.lower_bound(start);
    return iterator != metadataBlocks_.end() && *iterator < end;
}

const std::uint8_t *Scanner::readBlock(std::uint64_t blockNo) {
    if (!blockInBounds(blockNo)) {
        addIssue(IssueCode::InvalidBlockNumber, blockNo, 0,
                 "block number is outside the image");
        return nullptr;
    }

    auto cached = blockCache_.find(blockNo);
    if (cached != blockCache_.end()) {
        return cached->second.data();
    }

    std::vector<std::uint8_t> bytes(super_.blockSize);
    std::uint64_t offset = 0;
    if (!checkedMultiply(blockNo, super_.blockSize, offset) ||
        !readAt(offset, bytes.data(), bytes.size())) {
        addIssue(IssueCode::InvalidBlockNumber, blockNo, 0,
                 "failed to read the complete block");
        return nullptr;
    }

    auto inserted = blockCache_.emplace(blockNo, std::move(bytes));
    return inserted.first->second.data();
}

void Scanner::addIssue(IssueCode code, std::uint64_t block, std::uint64_t inode,
                       std::string message) {
    report_.issues.push_back(Issue{Severity::Error, code, block, inode,
                                   std::move(message)});
}

bool Scanner::discoverSuperblock() {
    static constexpr std::array<std::uint32_t, 4> kCandidateSizes = {
        512u, 1024u, 2048u, 4096u};

    const std::uint8_t *chosen = nullptr;
    std::vector<std::uint8_t> chosenBytes;

    for (std::uint32_t candidate : kCandidateSizes) {
        std::uint64_t offset = 0;
        if (!checkedMultiply(layout::kSuperBlockBlock, candidate, offset) ||
            offset > imageSize_ ||
            static_cast<std::uint64_t>(candidate) > imageSize_ - offset) {
            continue;
        }

        std::vector<std::uint8_t> bytes(candidate);
        if (!readAt(offset, bytes.data(), bytes.size())) {
            continue;
        }
        if (!signatureMatches(bytes.data() + layout::kDinodeSignature,
                              kSuperBlockSignature)) {
            continue;
        }

        const std::uint32_t blockBits =
            readLe32(bytes.data() + layout::kDinodeId2 +
                     layout::kSuperBlocksizeBits);
        const std::uint32_t clusterBits =
            readLe32(bytes.data() + layout::kDinodeId2 +
                     layout::kSuperClustersizeBits);

        if (blockBits < 9u || blockBits > 12u ||
            (std::uint64_t{1} << blockBits) != candidate) {
            continue;
        }
        if (clusterBits < 12u || clusterBits > 20u ||
            clusterBits < blockBits) {
            continue;
        }

        const std::uint64_t clusterSize = std::uint64_t{1} << clusterBits;
        if (clusterSize < layout::kMinClusterSize ||
            clusterSize > layout::kMaxClusterSize ||
            clusterSize % candidate != 0) {
            continue;
        }

        const std::uint64_t superBlockNo =
            readLe64(bytes.data() + layout::kDinodeBlkno);
        if (superBlockNo != layout::kSuperBlockBlock) {
            continue;
        }

        chosen = bytes.data();
        chosenBytes = std::move(bytes);
        super_.blockSize = candidate;
        super_.clusterSize = static_cast<std::uint32_t>(clusterSize);
        super_.blocksizeBits = blockBits;
        super_.clustersizeBits = clusterBits;
        super_.blocksPerCluster = static_cast<std::uint32_t>(
            clusterSize / candidate);
        break;
    }

    if (chosen == nullptr) {
        addIssue(IssueCode::SuperblockNotFound, layout::kSuperBlockBlock, 0,
                 "no valid OCFS2 superblock was found at a supported block size");
        return false;
    }

    super_.totalBlocks = imageSize_ / super_.blockSize;
    if (super_.totalBlocks < layout::kFirstDataBlock) {
        addIssue(IssueCode::InvalidImageSize, 0, 0,
                 "image has fewer than the mandatory metadata blocks");
        return false;
    }

    super_.featureIncompat =
        readLe32(chosenBytes.data() + layout::kDinodeId2 +
                 layout::kSuperFeatureIncompat);
    super_.featureRoCompat =
        readLe32(chosenBytes.data() + layout::kDinodeId2 +
                 layout::kSuperFeatureRoCompat);
    super_.rootBlkno =
        readLe64(chosenBytes.data() + layout::kDinodeId2 +
                 layout::kSuperRootBlkno);
    super_.systemDirBlkno =
        readLe64(chosenBytes.data() + layout::kDinodeId2 +
                 layout::kSuperSystemDirBlkno);
    super_.firstClusterGroup =
        readLe64(chosenBytes.data() + layout::kDinodeId2 +
                 layout::kSuperFirstClusterGroup);

    metadataBlocks_.insert(0);
    metadataBlocks_.insert(1);
    metadataBlocks_.insert(layout::kSuperBlockBlock);

    if (!blockInBounds(super_.rootBlkno)) {
        addIssue(IssueCode::InvalidBlockNumber, super_.rootBlkno, 0,
                 "superblock root inode is outside the image");
    }
    if (!blockInBounds(super_.systemDirBlkno)) {
        addIssue(IssueCode::InvalidBlockNumber, super_.systemDirBlkno, 0,
                 "superblock system directory inode is outside the image");
    }
    if (super_.firstClusterGroup != 0 &&
        !blockInBounds(super_.firstClusterGroup)) {
        addIssue(IssueCode::InvalidBlockNumber, super_.firstClusterGroup, 0,
                 "superblock first cluster group is outside the image");
    }

    blockCache_.emplace(layout::kSuperBlockBlock, std::move(chosenBytes));
    static_cast<void>(
        verifyBlockCheck(layout::kSuperBlockBlock, layout::kDinodeCheck));

    return true;
}

bool Scanner::verifyBlockCheck(std::uint64_t blockNo, std::size_t checkOffset) {
    if (!options_.verifyChecksums ||
        (super_.featureIncompat & layout::kFeatureIncompatMetaEcc) == 0) {
        return true;
    }
    if (checkOffset > super_.blockSize ||
        super_.blockSize - checkOffset < 8u) {
        addIssue(IssueCode::InvalidMetadataIdentity, blockNo, 0,
                 "metadata checksum field is outside the block");
        return false;
    }

    const std::uint8_t *block = readBlock(blockNo);
    if (block == nullptr) {
        return false;
    }

    std::vector<std::uint8_t> bytes(block, block + super_.blockSize);
    const std::uint32_t expected = readLe32(bytes.data() + checkOffset);
    std::memset(bytes.data() + checkOffset, 0, 8u);
    const std::uint32_t castagnoliState =
        crc32State(bytes.data(), bytes.size(), castagnoliTable(),
                   static_cast<std::uint32_t>(kCheckedCrcSeed));
    const std::uint32_t castagnoliFinal = ~castagnoliState;
    const std::uint32_t ieeeState =
        crc32State(bytes.data(), bytes.size(), ieeeTable(),
                   static_cast<std::uint32_t>(kCheckedCrcSeed));
    const bool accepted = expected == castagnoliFinal ||
                          expected == castagnoliState ||
                          expected == ieeeState;
    if (!accepted) {
        addIssue(IssueCode::ChecksumMismatch, blockNo, 0,
                 "metadata CRC32C mismatch: stored " + hexValue(expected) +
                     ", calculated " + hexValue(castagnoliFinal));
        return false;
    }
    return true;
}

void Scanner::collectMetadataSignatures() {
    std::array<std::uint8_t, 8> prefix{};
    for (std::uint64_t blockNo = 0; blockNo < super_.totalBlocks; ++blockNo) {
        if (!readPrefix(blockNo, prefix.data(), prefix.size())) {
            addIssue(IssueCode::InvalidBlockNumber, blockNo, 0,
                     "failed to read metadata signature");
            continue;
        }
        if (signatureMatches(prefix.data(), kInodeSignature) ||
            signatureMatches(prefix.data(), kExtentBlockSignature) ||
            signatureMatches(prefix.data(), kGroupDescSignature) ||
            signatureMatches(prefix.data(), kSuperBlockSignature)) {
            metadataBlocks_.insert(blockNo);
        }
    }

    metadataBlocks_.insert(super_.rootBlkno);
    metadataBlocks_.insert(super_.systemDirBlkno);
    metadataBlocks_.insert(super_.firstClusterGroup);
}

bool Scanner::reserveStep(std::uint64_t inodeBlock) {
    if (traversalSteps_ >= options_.maxTraversalSteps) {
        addIssue(IssueCode::TraversalLimitExceeded, inodeBlock, inodeBlock,
                 "metadata traversal step limit was exceeded");
        return false;
    }
    ++traversalSteps_;
    return true;
}

void Scanner::processInode(std::uint64_t blockNo, bool explicitCandidate) {
    if (!blockInBounds(blockNo)) {
        addIssue(IssueCode::InvalidBlockNumber, blockNo, blockNo,
                 "inode block is outside the image");
        return;
    }
    if (!processedInodes_.insert(blockNo).second) {
        return;
    }

    const std::uint8_t *block = readBlock(blockNo);
    if (block == nullptr) {
        return;
    }
    if (!signatureMatches(block + layout::kDinodeSignature, kInodeSignature)) {
        if (explicitCandidate) {
            addIssue(IssueCode::InvalidSignature, blockNo, blockNo,
                     "candidate inode does not have the INODE01 signature");
        }
        return;
    }

    const std::uint64_t identity = readLe64(block + layout::kDinodeBlkno);
    if (identity != blockNo) {
        addIssue(IssueCode::InvalidMetadataIdentity, blockNo, blockNo,
                 "dinode i_blkno " + hexValue(identity) +
                     " does not match its physical block " + hexValue(blockNo));
    }

    static_cast<void>(verifyBlockCheck(blockNo, layout::kDinodeCheck));

    const std::uint32_t flags = readLe32(block + layout::kDinodeFlags);
    const std::uint16_t dyn =
        readLe16(block + layout::kDinodeDynFeatures);
    const std::uint64_t size = readLe64(block + layout::kDinodeSize);
    const std::uint32_t clusters = readLe32(block + layout::kDinodeClusters);
    if ((dyn & layout::kDynInlineData) != 0) {
        validateInlineInode(blockNo, block, flags, dyn, size, clusters);
        return;
    }

    if ((flags & (layout::kInodeFlagBitmap | layout::kInodeFlagChain)) != 0) {
        validateChainAllocator(blockNo, block);
        return;
    }

    if ((flags & (layout::kInodeFlagLocalAlloc |
                  layout::kInodeFlagDealloc |
                  layout::kInodeFlagJournal |
                  layout::kInodeFlagHeartbeat |
                  layout::kInodeFlagSuperBlock)) != 0) {
        return;
    }

    validateExtentTree(blockNo, block, dyn, clusters);
}

void Scanner::validateInlineInode(std::uint64_t blockNo, const std::uint8_t *block,
                                  std::uint32_t flags,
                                  std::uint16_t dynFeatures,
                                  std::uint64_t iSize,
                                  std::uint32_t iClusters) {
    if (layout::kInlineDataAbs > super_.blockSize ||
        super_.blockSize - layout::kInlineDataAbs < 2u) {
        addIssue(IssueCode::InlineInvalidCount, blockNo, blockNo,
                 "inline data header does not fit in the inode block");
        return;
    }

    const std::uint16_t count =
        readLe16(block + layout::kInlineDataAbs);
    const std::uint64_t capacity =
        super_.blockSize - layout::kInlineDataAbs;

    if (count > capacity) {
        addIssue(IssueCode::InlineInvalidCount, blockNo, blockNo,
                 "id_count " + hexValue(count) +
                     " exceeds inline capacity " + hexValue(capacity));
    }
    if (iSize > count) {
        addIssue(IssueCode::InlineSizeExceedsCount, blockNo, blockNo,
                 "i_size " + hexValue(iSize) +
                     " exceeds id_count " + hexValue(count));
    }
    if (iClusters != 0) {
        addIssue(IssueCode::InlineClustersNonzero, blockNo, blockNo,
                 "inline inode has non-zero i_clusters");
    }

    const std::uint32_t incompatibleFlags =
        layout::kInodeFlagLocalAlloc |
        layout::kInodeFlagBitmap |
        layout::kInodeFlagChain |
        layout::kInodeFlagDealloc |
        layout::kInodeFlagJournal |
        layout::kInodeFlagHeartbeat |
        layout::kInodeFlagQuota;
    const std::uint16_t incompatibleDyn =
        layout::kDynIndexedDir |
        layout::kDynHasRefcount;
    const std::uint32_t inlineReserved2 =
        readLe32(block + layout::kDinodeId2 + 4);

    if ((flags & incompatibleFlags) != 0 ||
        (dynFeatures & incompatibleDyn) != 0 ||
        inlineReserved2 != 0) {
        addIssue(IssueCode::InlineFlagConflict, blockNo, blockNo,
                 "OCFS2_INLINE_DATA_FL conflicts with allocation or index flags");
    }
}

bool Scanner::readExtentList(std::uint64_t blockNo, std::size_t listOffset,
                             ExtentListInfo &list) {
    const std::uint8_t *block = readBlock(blockNo);
    if (block == nullptr) {
        return false;
    }
    if (listOffset > super_.blockSize ||
        super_.blockSize - listOffset < layout::kExtentListHeaderSize) {
        addIssue(IssueCode::InvalidExtentList, blockNo, blockNo,
                 "extent list header is outside the block");
        return false;
    }

    const std::size_t payload =
        super_.blockSize - listOffset - layout::kExtentListHeaderSize;
    list.offset = listOffset;
    list.capacity = payload / layout::kExtentRecordSize;
    list.treeDepth = readLe16(block + listOffset + layout::kExtentListTreeDepth);
    list.count = readLe16(block + listOffset + layout::kExtentListCount);
    list.nextFree =
        readLe16(block + listOffset + layout::kExtentListNextFree);

    if (list.count > list.capacity) {
        addIssue(IssueCode::InvalidExtentList, blockNo, blockNo,
                 "extent l_count " + hexValue(list.count) +
                     " exceeds capacity " + hexValue(list.capacity));
        return false;
    }
    if (list.nextFree > list.count) {
        addIssue(IssueCode::InvalidExtentList, blockNo, blockNo,
                 "extent l_next_free_rec " + hexValue(list.nextFree) +
                     " exceeds l_count " + hexValue(list.count));
        return false;
    }
    if (list.treeDepth > options_.maxTreeDepth) {
        addIssue(IssueCode::TraversalLimitExceeded, blockNo, blockNo,
                 "extent tree depth exceeds the configured maximum");
        return false;
    }
    return true;
}

void Scanner::validatePhysicalExtent(std::uint64_t recordBlockNo,
                                     std::uint64_t inodeBlock,
                                     std::uint32_t cpos,
                                     std::uint32_t clusters,
                                     std::uint64_t physicalBlock,
                                     bool refcount) {
    std::uint64_t physicalBlocks = 0;
    if (!checkedMultiply(clusters, super_.blocksPerCluster, physicalBlocks)) {
        addIssue(IssueCode::ExtentPhysicalOverflow, recordBlockNo, inodeBlock,
                 "physical extent length overflows 64 bits");
        return;
    }

    if (physicalBlock > std::numeric_limits<std::uint64_t>::max() -
                            physicalBlocks) {
        addIssue(IssueCode::ExtentPhysicalOverflow, recordBlockNo, inodeBlock,
                 "physical extent end overflows 64 bits");
        return;
    }
    const std::uint64_t end = physicalBlock + physicalBlocks;

    if (end > super_.totalBlocks) {
        addIssue(IssueCode::ExtentOutOfBounds, recordBlockNo, inodeBlock,
                 "physical extent for logical cluster " + hexValue(cpos) +
                     " ends outside the image");
        return;
    }
    if (physicalBlocks != 0 && metadataBlockInRange(physicalBlock, end)) {
        addIssue(IssueCode::ExtentReservedBlock, recordBlockNo, inodeBlock,
                 "physical extent overlaps filesystem metadata");
    }

    if (metadataBlocks_.find(physicalBlock) != metadataBlocks_.end()) {
        addIssue(IssueCode::ExtentTreeCycle, recordBlockNo, inodeBlock,
                 "extent record points at metadata block " +
                     hexValue(physicalBlock) + " (self-reference or cycle)");
    }

    physicalRanges_.push_back(
        PhysicalRange{physicalBlock, end, inodeBlock, refcount});
}

void Scanner::walkExtentList(std::uint64_t metadataBlock,
                             const std::uint8_t *blockData,
                             std::size_t listOffset,
                             std::uint16_t expectedDepth,
                             bool root,
                             std::uint64_t inodeBlock,
                             bool refcount,
                             std::set<std::uint64_t> &visited,
                             std::uint64_t &leafClusters) {
    if (!reserveStep(inodeBlock)) {
        return;
    }

    ExtentListInfo list;
    if (!readExtentList(metadataBlock, listOffset, list)) {
        return;
    }

    if (!root && list.treeDepth != expectedDepth) {
        addIssue(IssueCode::ExtentDepthMismatch, metadataBlock, inodeBlock,
                 "child l_tree_depth " + hexValue(list.treeDepth) +
                     " does not equal parent depth - 1 (" +
                     hexValue(expectedDepth) + ")");
    }

    const bool leaf = list.treeDepth == 0;
    std::uint32_t previousCpos = 0;
    std::uint64_t previousEnd = 0;
    bool havePrevious = false;

    for (std::uint16_t index = 0; index < list.nextFree; ++index) {
        const std::size_t recordOffset =
            list.offset + layout::kExtentListHeaderSize +
            static_cast<std::size_t>(index) * layout::kExtentRecordSize;
        const std::uint32_t cpos =
            readLe32(blockData + recordOffset + layout::kExtentRecCpos);
        const std::uint32_t clusters =
            readLe32(blockData + recordOffset + layout::kExtentRecClusters);
        const std::uint64_t physicalBlock =
            readLe64(blockData + recordOffset + layout::kExtentRecBlkno);
        const std::uint64_t logicalEnd =
            static_cast<std::uint64_t>(cpos) + clusters;

        if (clusters == 0) {
            addIssue(IssueCode::InvalidExtentList, metadataBlock, inodeBlock,
                     "extent record has zero clusters");
            continue;
        }
        if (logicalEnd > std::numeric_limits<std::uint32_t>::max() + 1ull) {
            addIssue(IssueCode::ExtentLogicalOverflow, metadataBlock, inodeBlock,
                     "logical extent end overflows 32 bits");
            continue;
        }
        if (havePrevious && cpos <= previousCpos) {
            addIssue(IssueCode::ExtentLogicalOrder, metadataBlock, inodeBlock,
                     "extent e_cpos values are not strictly increasing");
        }
        if (havePrevious && static_cast<std::uint64_t>(cpos) < previousEnd) {
            addIssue(IssueCode::ExtentLogicalOverlap, metadataBlock, inodeBlock,
                     "logical extent intervals overlap");
        }

        previousCpos = cpos;
        previousEnd = logicalEnd;
        havePrevious = true;

        if (leaf) {
            leafClusters += clusters;
            validatePhysicalExtent(metadataBlock, inodeBlock, cpos, clusters,
                                   physicalBlock, refcount);
            continue;
        }

        if (physicalBlock == 0) {
            addIssue(IssueCode::InvalidExtentList, metadataBlock, inodeBlock,
                     "internal extent has a zero child block number");
            continue;
        }
        if (!blockInBounds(physicalBlock)) {
            addIssue(IssueCode::InvalidBlockNumber, physicalBlock, inodeBlock,
                     "extent child block is outside the image");
            continue;
        }
        if (!visited.insert(physicalBlock).second) {
            addIssue(IssueCode::ExtentTreeCycle, physicalBlock, inodeBlock,
                     "extent child block was already visited (cycle or shared node)");
            continue;
        }

        const std::uint8_t *child = readBlock(physicalBlock);
        if (child == nullptr) {
            continue;
        }
        if (!signatureMatches(child + layout::kExtentBlockSignatureOffset,
                              kExtentBlockSignature)) {
            addIssue(IssueCode::InvalidSignature, physicalBlock, inodeBlock,
                     "extent child does not have the EXBLK01 signature");
            continue;
        }
        static_cast<void>(
            verifyBlockCheck(physicalBlock, layout::kExtentBlockCheck));

        const std::uint64_t childIdentity =
            readLe64(child + layout::kExtentBlockBlkno);
        if (childIdentity != physicalBlock) {
            addIssue(IssueCode::InvalidMetadataIdentity, physicalBlock, inodeBlock,
                     "extent block h_blkno " + hexValue(childIdentity) +
                         " does not match its physical block " +
                         hexValue(physicalBlock));
        }

        const std::uint64_t nextLeaf =
            readLe64(child + layout::kExtentBlockNextLeaf);
        if (nextLeaf != 0 && !blockInBounds(nextLeaf)) {
            addIssue(IssueCode::InvalidBlockNumber, physicalBlock, inodeBlock,
                     "h_next_leaf_blk is outside the image");
        }

        walkExtentList(physicalBlock, child, layout::kExtentBlockList,
                       static_cast<std::uint16_t>(list.treeDepth - 1), false,
                       inodeBlock, refcount, visited, leafClusters);
    }
}

void Scanner::validateExtentTree(std::uint64_t blockNo,
                                 const std::uint8_t *inode,
                                 std::uint16_t dynFeatures,
                                 std::uint32_t iClusters) {
    std::set<std::uint64_t> visited;
    visited.insert(blockNo);
    std::uint64_t leafClusters = 0;
    const bool refcount =
        (dynFeatures & layout::kDynHasRefcount) != 0;

    ExtentListInfo rootList;
    if (!readExtentList(blockNo, layout::kDinodeId2, rootList)) {
        return;
    }

    walkExtentList(blockNo, inode, layout::kDinodeId2, rootList.treeDepth,
                   true, blockNo, refcount, visited, leafClusters);

    if (leafClusters != iClusters) {
        addIssue(IssueCode::ExtentClusterMismatch, blockNo, blockNo,
                 "leaf clusters " + hexValue(leafClusters) +
                     " do not match i_clusters " + hexValue(iClusters));
    }
}

void Scanner::validateChainAllocator(std::uint64_t blockNo,
                                     const std::uint8_t *inode) {
    const std::size_t listOffset = layout::kDinodeId2;
    if (listOffset > super_.blockSize ||
        super_.blockSize - listOffset < layout::kChainListHeaderSize) {
        addIssue(IssueCode::ChainListInvalid, blockNo, blockNo,
                 "chain list header does not fit in the inode block");
        return;
    }

    const std::size_t capacity =
        (super_.blockSize - listOffset - layout::kChainListHeaderSize) /
        layout::kChainRecordSize;
    const std::uint16_t cpg =
        readLe16(inode + listOffset + layout::kChainListCpg);
    const std::uint16_t bpc =
        readLe16(inode + listOffset + layout::kChainListBpc);
    const std::uint16_t count =
        readLe16(inode + listOffset + layout::kChainListCount);
    const std::uint16_t nextFree =
        readLe16(inode + listOffset + layout::kChainListNextFree);

    if (count > capacity) {
        addIssue(IssueCode::ChainListInvalid, blockNo, blockNo,
                 "chain cl_count exceeds the inode capacity");
        return;
    }
    if (nextFree > count) {
        addIssue(IssueCode::ChainListInvalid, blockNo, blockNo,
                 "chain cl_next_free_rec exceeds cl_count");
        return;
    }
    if (nextFree != 0 && (cpg == 0 || bpc == 0)) {
        addIssue(IssueCode::ChainListInvalid, blockNo, blockNo,
                 "non-empty chain list has zero cl_cpg or cl_bpc");
        return;
    }

    std::map<std::uint64_t, std::uint16_t> groupOwners;
    for (std::uint16_t chainIndex = 0; chainIndex < nextFree; ++chainIndex) {
        std::set<std::uint64_t> chainVisited;
        const std::size_t recordOffset =
            listOffset + layout::kChainListHeaderSize +
            static_cast<std::size_t>(chainIndex) * layout::kChainRecordSize;
        const std::uint64_t firstGroup =
            readLe64(inode + recordOffset + layout::kChainRecBlkno);
        const std::uint32_t chainFree =
            readLe32(inode + recordOffset + layout::kChainRecFree);
        const std::uint32_t chainTotal =
            readLe32(inode + recordOffset + layout::kChainRecTotal);

        if (firstGroup == 0) {
            if (chainFree != 0 || chainTotal != 0) {
                addIssue(IssueCode::ChainListInvalid, blockNo, blockNo,
                         "empty chain has non-zero free/total counters");
            }
            continue;
        }

        std::uint64_t groupBlock = firstGroup;
        std::size_t chainLength = 0;
        while (groupBlock != 0) {
            if (!reserveStep(blockNo)) {
                return;
            }
            if (++chainLength > options_.maxTraversalSteps) {
                addIssue(IssueCode::TraversalLimitExceeded, blockNo, blockNo,
                         "chain allocator traversal limit was exceeded");
                return;
            }
            if (!blockInBounds(groupBlock)) {
                addIssue(IssueCode::InvalidBlockNumber, groupBlock, blockNo,
                         "group descriptor is outside the image");
                break;
            }
            if (!chainVisited.insert(groupBlock).second) {
                addIssue(IssueCode::ChainCycle, groupBlock, blockNo,
                         "group descriptor chain revisits a block (cycle)");
                break;
            }
            auto owner = groupOwners.find(groupBlock);
            if (owner != groupOwners.end()) {
                addIssue(IssueCode::GroupOverlap, groupBlock, blockNo,
                         "group descriptor block is shared by chain " +
                             hexValue(owner->second) + " and chain " +
                             hexValue(chainIndex));
                break;
            }
            groupOwners.emplace(groupBlock, chainIndex);

            const std::uint8_t *group = readBlock(groupBlock);
            if (group == nullptr) {
                break;
            }
            if (!signatureMatches(group + layout::kGroupSignatureOffset,
                                  kGroupDescSignature)) {
                addIssue(IssueCode::InvalidSignature, groupBlock, blockNo,
                         "group descriptor does not have the GROUP01 signature");
                break;
            }
            static_cast<void>(
                verifyBlockCheck(groupBlock, layout::kGroupCheck));

            const std::uint64_t identity =
                readLe64(group + layout::kGroupBlkno);
            if (identity != groupBlock) {
                addIssue(IssueCode::InvalidMetadataIdentity, groupBlock, blockNo,
                         "group bg_blkno " + hexValue(identity) +
                             " does not match its physical block " +
                             hexValue(groupBlock));
            }

            const std::uint16_t bgSize =
                readLe16(group + layout::kGroupSize);
            const std::uint16_t bgBits =
                readLe16(group + layout::kGroupBits);
            const std::uint16_t bgFree =
                readLe16(group + layout::kGroupFreeBitsCount);
            const std::uint16_t bgChain =
                readLe16(group + layout::kGroupChain);
            const std::uint64_t next =
                readLe64(group + layout::kGroupNext);

            if (bgChain != chainIndex) {
                addIssue(IssueCode::GroupChainMismatch, groupBlock, blockNo,
                         "bg_chain " + hexValue(bgChain) +
                             " does not match chain index " +
                             hexValue(chainIndex));
            }
            if (bgSize > super_.blockSize - layout::kGroupBitmap) {
                addIssue(IssueCode::GroupBitmapSizeInvalid, groupBlock, blockNo,
                         "bg_size exceeds the bitmap space in the block");
            }
            if (static_cast<std::uint64_t>(bgBits) >
                static_cast<std::uint64_t>(bgSize) * 8u) {
                addIssue(IssueCode::GroupBitmapSizeInvalid, groupBlock, blockNo,
                         "bg_bits exceeds bg_size * 8");
            }

            std::uint16_t actualFree = 0;
            const std::uint64_t bitmapCapacityBits =
                static_cast<std::uint64_t>(
                    super_.blockSize - layout::kGroupBitmap) *
                8u;
            const std::uint16_t readableBits =
                static_cast<std::uint16_t>(
                    std::min<std::uint64_t>(bgBits, bitmapCapacityBits));
            for (std::uint16_t bit = 0; bit < readableBits; ++bit) {
                const std::uint8_t byte =
                    group[layout::kGroupBitmap + bit / 8u];
                if (((byte >> (bit % 8u)) & 1u) == 0) {
                    ++actualFree;
                }
            }
            if (actualFree != bgFree) {
                addIssue(IssueCode::GroupFreeCountMismatch, groupBlock, blockNo,
                         "bg_free_bits_count " + hexValue(bgFree) +
                             " does not match bitmap zero bits " +
                             hexValue(actualFree));
            }

            std::uint64_t bitsPerCluster = bpc;
            if (bitsPerCluster != 0) {
                std::uint64_t spanNumerator = 0;
                if (!checkedMultiply(bgBits, super_.blocksPerCluster,
                                     spanNumerator)) {
                    addIssue(IssueCode::GroupOutOfBounds, groupBlock, blockNo,
                             "group physical span overflows 64 bits");
                } else if (spanNumerator % bitsPerCluster != 0) {
                    addIssue(IssueCode::GroupBitmapSizeInvalid, groupBlock, blockNo,
                             "group bitmap does not cover an integral number of clusters");
                } else {
                    const std::uint64_t spanBlocks =
                        spanNumerator / bitsPerCluster;
                    if (spanBlocks == 0) {
                        addIssue(IssueCode::GroupBitmapSizeInvalid, groupBlock,
                                 blockNo, "group bitmap covers zero blocks");
                    } else if (groupBlock >
                               std::numeric_limits<std::uint64_t>::max() -
                                   spanBlocks) {
                        addIssue(IssueCode::GroupOutOfBounds, groupBlock, blockNo,
                                 "group physical range overflows 64 bits");
                    } else if (groupBlock + spanBlocks > super_.totalBlocks) {
                        addIssue(IssueCode::GroupOutOfBounds, groupBlock, blockNo,
                                 "group physical range extends beyond the image");
                    } else {
                        groupRanges_.push_back(
                            PhysicalRange{groupBlock, groupBlock + spanBlocks,
                                          blockNo, false});
                    }
                }
            }

            if (next == groupBlock) {
                addIssue(IssueCode::ChainCycle, groupBlock, blockNo,
                         "group descriptor points to itself");
                break;
            }
            groupBlock = next;
        }
    }
}

void Scanner::checkGroupOverlaps() {
    if (groupRanges_.empty()) {
        return;
    }

    std::sort(groupRanges_.begin(), groupRanges_.end(),
              [](const PhysicalRange &a, const PhysicalRange &b) {
                  if (a.start != b.start) {
                      return a.start < b.start;
                  }
                  return a.end < b.end;
              });

    std::uint64_t maximumEnd = groupRanges_.front().end;
    for (std::size_t index = 1; index < groupRanges_.size(); ++index) {
        const PhysicalRange &range = groupRanges_[index];
        const PhysicalRange &previous = groupRanges_[index - 1];
        if (range.start < previous.end || range.start < maximumEnd) {
            addIssue(IssueCode::GroupOverlap, range.start, range.inode,
                     "group descriptor physical ranges overlap at block " +
                         hexValue(range.start));
        }
        if (range.end > maximumEnd) {
            maximumEnd = range.end;
        }
    }
}

void Scanner::checkCrossFileOverlaps() {
    if (!options_.checkCrossFileOverlaps || physicalRanges_.empty()) {
        return;
    }

    std::sort(physicalRanges_.begin(), physicalRanges_.end(),
              [](const PhysicalRange &a, const PhysicalRange &b) {
                  if (a.start != b.start) {
                      return a.start < b.start;
                  }
                  return a.end < b.end;
              });

    std::vector<PhysicalRange> active;
    std::set<std::pair<std::uint64_t, std::uint64_t>> reportedPairs;

    for (const PhysicalRange &range : physicalRanges_) {
        active.erase(
            std::remove_if(active.begin(), active.end(),
                           [&range](const PhysicalRange &candidate) {
                               return candidate.end <= range.start;
                           }),
            active.end());

        if (!range.refcount) {
            for (const PhysicalRange &candidate : active) {
                if (candidate.refcount || candidate.inode == range.inode) {
                    continue;
                }
                std::pair<std::uint64_t, std::uint64_t> pair =
                    std::minmax(candidate.inode, range.inode);
                if (!reportedPairs.insert(pair).second) {
                    continue;
                }
                addIssue(IssueCode::ExtentCrossFileOverlap, range.start,
                         range.inode,
                         "physical range overlaps inode " +
                             hexValue(candidate.inode) + " and inode " +
                             hexValue(range.inode));
            }
        }
        active.push_back(range);
    }
}

Report Scanner::run() {
    if (imageSize_ < layout::kFirstDataBlock * 512u) {
        addIssue(IssueCode::InvalidImageSize, 0, 0,
                 "image is too small to contain an OCFS2 superblock");
        return report_;
    }
    if (!reader_) {
        addIssue(IssueCode::InvalidImageSize, 0, 0, "image reader is empty");
        return report_;
    }
    if (!discoverSuperblock()) {
        return report_;
    }

    collectMetadataSignatures();

    processInode(super_.rootBlkno, true);
    processInode(super_.systemDirBlkno, true);

    for (std::uint64_t blockNo : options_.additionalInodeBlocks) {
        processInode(blockNo, true);
    }

    if (options_.scanAllInodes) {
        std::array<std::uint8_t, 8> prefix{};
        for (std::uint64_t blockNo = 0; blockNo < super_.totalBlocks; ++blockNo) {
            if (!readPrefix(blockNo, prefix.data(), prefix.size())) {
                continue;
            }
            if (signatureMatches(prefix.data(), kInodeSignature)) {
                processInode(blockNo, false);
            }
        }
    }

    checkGroupOverlaps();
    checkCrossFileOverlaps();
    return report_;
}

}  // namespace

Report scanImage(const std::uint8_t *data, std::size_t size,
                 const ScanOptions &options) {
    if (data == nullptr && size != 0) {
        Report report;
        report.issues.push_back(
            Issue{Severity::Error, IssueCode::InvalidImageSize, 0, 0,
                  "image pointer is null"});
        return report;
    }
    ByteReader reader = [data, size](std::uint64_t offset, void *destination,
                                     std::size_t length) {
        if (offset > size || length > size - offset) {
            return false;
        }
        std::memcpy(destination, data + offset, length);
        return true;
    };
    Scanner scanner(size, std::move(reader), options);
    return scanner.run();
}

Report scanImage(const std::vector<std::uint8_t> &image,
                 const ScanOptions &options) {
    return scanImage(image.data(), image.size(), options);
}

Report scanReader(std::uint64_t imageSize, ByteReader reader,
                  const ScanOptions &options) {
    Scanner scanner(imageSize, std::move(reader), options);
    return scanner.run();
}

std::uint32_t crc32c(const std::uint8_t *data, std::size_t length) noexcept {
    return ~crc32State(data, length, castagnoliTable(),
                       static_cast<std::uint32_t>(kCheckedCrcSeed));
}

const char *toString(IssueCode code) noexcept {
    switch (code) {
    case IssueCode::InvalidImageSize:
        return "InvalidImageSize";
    case IssueCode::SuperblockNotFound:
        return "SuperblockNotFound";
    case IssueCode::InvalidSignature:
        return "InvalidSignature";
    case IssueCode::InvalidBlockSize:
        return "InvalidBlockSize";
    case IssueCode::InvalidClusterSize:
        return "InvalidClusterSize";
    case IssueCode::InvalidBlockNumber:
        return "InvalidBlockNumber";
    case IssueCode::InvalidMetadataIdentity:
        return "InvalidMetadataIdentity";
    case IssueCode::ChecksumMismatch:
        return "ChecksumMismatch";
    case IssueCode::InvalidExtentList:
        return "InvalidExtentList";
    case IssueCode::ExtentTreeCycle:
        return "ExtentTreeCycle";
    case IssueCode::ExtentDepthMismatch:
        return "ExtentDepthMismatch";
    case IssueCode::ExtentLogicalOrder:
        return "ExtentLogicalOrder";
    case IssueCode::ExtentLogicalOverlap:
        return "ExtentLogicalOverlap";
    case IssueCode::ExtentLogicalOverflow:
        return "ExtentLogicalOverflow";
    case IssueCode::ExtentClusterMismatch:
        return "ExtentClusterMismatch";
    case IssueCode::ExtentPhysicalOverflow:
        return "ExtentPhysicalOverflow";
    case IssueCode::ExtentOutOfBounds:
        return "ExtentOutOfBounds";
    case IssueCode::ExtentReservedBlock:
        return "ExtentReservedBlock";
    case IssueCode::ExtentCrossFileOverlap:
        return "ExtentCrossFileOverlap";
    case IssueCode::InlineInvalidCount:
        return "InlineInvalidCount";
    case IssueCode::InlineSizeExceedsCount:
        return "InlineSizeExceedsCount";
    case IssueCode::InlineClustersNonzero:
        return "InlineClustersNonzero";
    case IssueCode::InlineFlagConflict:
        return "InlineFlagConflict";
    case IssueCode::ChainListInvalid:
        return "ChainListInvalid";
    case IssueCode::ChainCycle:
        return "ChainCycle";
    case IssueCode::GroupChainMismatch:
        return "GroupChainMismatch";
    case IssueCode::GroupOverlap:
        return "GroupOverlap";
    case IssueCode::GroupFreeCountMismatch:
        return "GroupFreeCountMismatch";
    case IssueCode::GroupBitmapSizeInvalid:
        return "GroupBitmapSizeInvalid";
    case IssueCode::GroupOutOfBounds:
        return "GroupOutOfBounds";
    case IssueCode::TraversalLimitExceeded:
        return "TraversalLimitExceeded";
    }
    return "Unknown";
}

const char *toString(Severity severity) noexcept {
    switch (severity) {
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    }
    return "unknown";
}

}  // namespace ocfs2_audit
