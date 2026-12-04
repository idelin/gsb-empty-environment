#include "pst/ndb_validator.h"

#include "ndb_format.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pst::ndb {

using namespace detail;

namespace {

constexpr std::uint32_t kMaxOverlapFindings = 64;
constexpr std::size_t kMaxRecordedIssues = 8192;
constexpr std::uint32_t kNoParentLevel = 0xFFFFFFFFu;

enum class TreeKind { Bbt, Nbt };

struct BbtLeaf {
    std::uint64_t key = 0;
    std::uint64_t refBid = 0;
    std::uint64_t ib = 0;
    std::uint64_t pageOff = 0;
    std::size_t refOffset = 0;
};

struct NbtLeaf {
    std::uint32_t nid = 0;
    std::uint64_t refBid = 0;
    std::uint64_t ib = 0;
    std::uint64_t pageOff = 0;
    std::size_t refOffset = 0;
};

struct ResolvedBlock {
    std::uint64_t off = 0;
    std::uint64_t extent = 0;
    std::uint16_t cb = 0;
    std::uint64_t trailerBid = 0;
    bool bidMatched = false;
    bool indirectMarker = false;  // first block byte == 0x01
    unsigned indirectLevel = 0;   // raw cLevel byte
};

struct IndirectResult {
    std::uint64_t total = 0;
    bool overflow = false;
};

struct PageWork {
    std::uint64_t off = 0;
    std::uint32_t parentLevel = kNoParentLevel;
    std::uint64_t minKey = 0;
    std::uint64_t expectedBid = 0;
    unsigned depth = 0;
};

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

std::string decimal(std::uint64_t value) {
    return std::to_string(value);
}

class Engine {
public:
    Engine(const std::uint8_t* data, std::size_t size, Options options)
        : image_{data, size}, options_(std::move(options)) {}

    Report run() {
        report_.inputBytes = image_.size;
        if (image_.data == nullptr || image_.size == 0) {
            add(IssueCode::InputEmpty, "INPUT", 0, 0, "empty PST image");
            return std::move(report_);
        }
        if (image_.size > options_.maxInputBytes) {
            add(IssueCode::InputExceedsLimit, "INPUT", 0, image_.size,
                "image larger than Options.maxInputBytes; refusing inspection");
            return std::move(report_);
        }

        try {
            if (validateHeader()) {
                traverseTree(rootBbt_, TreeKind::Bbt, bbtRootUsable_);
                traverseTree(rootNbt_, TreeKind::Nbt, nbtRootUsable_);
                buildCatalogAndResolveBlocks();
                crossCheckNbt();
                validateIndirectRoots();
                analyzeOverlaps();
            }
        } catch (const std::exception& ex) {
            add(IssueCode::InternalError, "ENGINE", 0, 0,
                std::string("validator internal failure: ") + ex.what());
        } catch (...) {
            add(IssueCode::InternalError, "ENGINE", 0, 0,
                "validator internal failure (unknown exception)");
        }

        if (suppressedIssues_ > 0) {
            report_.issues.push_back(
                Issue{IssueCode::FindingLimitReached, "ENGINE", 0,
                      suppressedIssues_,
                      "finding cap reached; additional violations suppressed"});
        }
        return std::move(report_);
    }

private:
    ImageView image_;
    Options options_;
    Report report_;
    Profile profile_;

    Bref rootBbt_{};
    Bref rootNbt_{};
    bool bbtRootUsable_ = false;
    bool nbtRootUsable_ = false;

    std::vector<ExtentRecord> ledger_;
    std::vector<BbtLeaf> bbtLeaves_;
    std::vector<NbtLeaf> nbtLeaves_;
    std::unordered_map<std::uint64_t, std::size_t> catalogByBid_;
    std::unordered_map<std::uint64_t, ResolvedBlock> resolvedByOff_;

    std::unordered_set<std::uint64_t> indirectOnPath_;
    std::unordered_map<std::uint64_t, IndirectResult> indirectDone_;
    std::size_t suppressedIssues_ = 0;

    void add(IssueCode code, const std::string& tree, std::uint64_t offset,
             std::uint64_t value, std::string message) {
        if (report_.issues.size() >= kMaxRecordedIssues) {
            ++suppressedIssues_;
            return;
        }
        report_.issues.push_back(
            Issue{code, tree, offset, value, std::move(message)});
    }

    bool validateHeader() {
        if (image_.size < 4) {
            add(IssueCode::InputTooSmall, "HEADER", 0, image_.size,
                "image shorter than the 4-byte !BDN magic");
            return false;
        }
        const std::uint32_t magic = readU32(image_.data + kMagicOffset);
        if (magic != kMagicBdn) {
            add(IssueCode::BadMagicBdn, "HEADER", kMagicOffset, magic,
                "expected !BDN magic 0x4E444221 (bytes 21 42 44 4E)");
            return false;
        }
        if (image_.size < 12) {
            add(IssueCode::HeaderTruncated, "HEADER", image_.size, 0,
                "header truncated before wVer field");
            return false;
        }
        const std::uint16_t clientMagic = readU16(image_.data + kClientMagicOffset);
        if (clientMagic != kMagicClientSm) {
            add(IssueCode::BadClientMagicSm, "HEADER", kClientMagicOffset,
                clientMagic, "expected client magic SM (0x4D53)");
        }

        const std::uint16_t version = readU16(image_.data + kVersionOffset);
        if (version != kVersionAnsi && version != kVersionUnicode) {
            add(IssueCode::UnsupportedVersion, "HEADER", kVersionOffset, version,
                "wVer must be 0x0017 (ANSI) or 0x0018 (Unicode)");
            return false;
        }

        profile_ = Profile::forVersion(version);
        report_.version = (version == kVersionUnicode) ? PstVersion::Unicode
                                                       : PstVersion::Ansi;
        report_.unicode = profile_.unicode;
        report_.recognized = true;

        ledger_.push_back(ExtentRecord{
            Range{0, std::min<std::uint64_t>(kHeaderSize, image_.size)},
            "HEADER", 0, 0});

        if (!image_.within(kRootNbtBrefOffset, profile_.brefBytes) ||
            !image_.within(kRootBbtBrefOffset, profile_.brefBytes)) {
            add(IssueCode::RootBrefTruncated, "HEADER", kRootNbtBrefOffset,
                kRootBbtBrefOffset + profile_.brefBytes,
                "root BREF slots are not fully contained in the image");
            return false;
        }

        rootNbt_ = readBref(image_, kRootNbtBrefOffset, profile_);
        rootBbt_ = readBref(image_, kRootBbtBrefOffset, profile_);
        nbtRootUsable_ = validateRootBref(rootNbt_, "NBT", kRootNbtBrefOffset);
        bbtRootUsable_ = validateRootBref(rootBbt_, "BBT", kRootBbtBrefOffset);
        return true;
    }

    bool validateRootBref(const Bref& root, const char* tree,
                          std::size_t slotOffset) {
        bool usable = true;
        const std::size_t ibField = slotOffset + profile_.idBytes;
        if (root.bid == 0) {
            add(IssueCode::RootBrefBadBid, tree, slotOffset, root.bid,
                "root BREF BID is zero");
            usable = false;
        }
        if (root.ib == 0) {
            add(IssueCode::RootBrefOffsetOutOfBounds, tree, ibField, root.ib,
                "root BREF IB is zero and points at the header");
            usable = false;
        }
        if (root.ib % kPageSize != 0) {
            add(IssueCode::RootBrefAlignment, tree, ibField, root.ib,
                "root page IB must be 512-byte aligned");
            usable = false;
        }
        if (root.ib > image_.size ||
            image_.size - static_cast<std::size_t>(root.ib) < kPageSize) {
            add(IssueCode::RootBrefOffsetOutOfBounds, tree, ibField, root.ib,
                "root BTPAGE extent [ib, ib+512) lies outside the image");
            usable = false;
        }
        return usable;
    }

    void traverseTree(const Bref& root, TreeKind kind, bool rootUsable) {
        const char* tree = (kind == TreeKind::Bbt) ? "BBT" : "NBT";
        if (!rootUsable) {
            return;
        }

        std::unordered_set<std::uint64_t> seen;
        std::vector<PageWork> stack;
        seen.insert(root.ib);
        stack.push_back(PageWork{root.ib, kNoParentLevel, 0, root.bid, 0});

        std::uint64_t visited = 0;
        while (!stack.empty()) {
            PageWork work = stack.back();
            stack.pop_back();

            if (work.depth > options_.maxTreeDepth) {
                add(IssueCode::TreeDepthLimit, tree, work.off, work.depth,
                    "B-Tree path depth exceeds Options.maxTreeDepth");
                continue;
            }
            if (visited >= options_.maxTreePages) {
                add(IssueCode::TreePageBudget, tree, work.off, visited,
                    "visited page budget exhausted; traversal stopped");
                return;
            }
            ++visited;
            parsePage(work, kind, seen, stack);
        }

        if (kind == TreeKind::Bbt) {
            report_.bbtPagesVisited = visited;
        } else {
            report_.nbtPagesVisited = visited;
        }
    }

    void parsePage(const PageWork& work, TreeKind kind,
                   std::unordered_set<std::uint64_t>& seen,
                   std::vector<PageWork>& stack) {
        const char* tree = (kind == TreeKind::Bbt) ? "BBT" : "NBT";
        const std::uint64_t off = work.off;

        if (!image_.within(static_cast<std::size_t>(off), kPageSize)) {
            add(IssueCode::PageOffsetOutOfBounds, tree, off, kPageSize,
                "BTPAGE extent [off, off+512) is outside the image");
            return;
        }

        ledger_.push_back(ExtentRecord{
            Range{off, kPageSize},
            (kind == TreeKind::Bbt) ? "BBT-PAGE" : "NBT-PAGE",
            work.expectedBid, off});

        const std::size_t meta = profile_.tailMetaOffset();
        const unsigned cEnt = image_.byte(off + meta);
        const unsigned cEntMax = image_.byte(off + meta + 1);
        const unsigned cbEnt = image_.byte(off + meta + 2);
        const unsigned cLevel = image_.byte(off + meta + 3);

        if (work.parentLevel != kNoParentLevel && cLevel >= work.parentLevel) {
            add(IssueCode::LevelNotStrictlyDecreasing, tree, off + meta + 3,
                cLevel,
                "child page cLevel=" + decimal(cLevel) +
                    " is not strictly below parent cLevel=" +
                    decimal(work.parentLevel));
        }

        const std::size_t minStride =
            (kind == TreeKind::Bbt)
                ? profile_.bbtStride()
                : (profile_.nbtRefOffset() + profile_.brefBytes);
        if (cbEnt < minStride) {
            add(IssueCode::PageEntryStrideInvalid, tree, off + meta + 2, cbEnt,
                "cbEnt=" + decimal(cbEnt) + " is smaller than the logical "
                                              "entry size " +
                    decimal(minStride));
        }
        if (cEnt > cEntMax) {
            add(IssueCode::PageTailInconsistent, tree, off + meta,
                static_cast<std::uint64_t>(cEnt) << 8 | cEntMax,
                "cEnt=" + decimal(cEnt) + " exceeds cEntMax=" +
                    decimal(cEntMax));
        }

        std::size_t arrayBytes = 0;
        if (!checkedMulSize(cEnt, cbEnt, arrayBytes) ||
            arrayBytes > profile_.entryCapacity) {
            add(IssueCode::PageTailInconsistent, tree, off + meta,
                static_cast<std::uint64_t>(cEnt) * cbEnt,
                "cEnt*cbEnt exceeds the rgEntries capacity " +
                    decimal(profile_.entryCapacity));
            return;
        }

        // Verify the page trailer BID when the referencing BREF carries one.
        if (options_.checkTrailerBid && work.expectedBid != 0) {
            const std::size_t bidAt =
                off + profile_.trailerOffset() + 8;
            if (image_.within(bidAt, profile_.idBytes)) {
                const std::uint64_t trailerBid = image_.id(bidAt, profile_);
                if (trailerBid != work.expectedBid) {
                    add(IssueCode::BlockBidMismatch, tree, bidAt, trailerBid,
                        "page trailer BID " + hex64(trailerBid) +
                            " does not match referencing BID " +
                            hex64(work.expectedBid));
                }
            }
        }

        std::uint64_t previousKey = 0;
        bool havePreviousKey = false;

        for (unsigned index = 0; index < cEnt; ++index) {
            const std::size_t base = static_cast<std::size_t>(index) * cbEnt;
            const std::size_t keyOffset = base;
            const unsigned keyWidth =
                (kind == TreeKind::Bbt) ? profile_.idBytes : 4u;

            if (!image_.within(off + keyOffset, keyWidth)) {
                add(IssueCode::PageTailTruncated, tree, off + keyOffset, index,
                    "entry key read crosses the page boundary");
                break;
            }

            const std::uint64_t key =
                (kind == TreeKind::Bbt)
                    ? image_.id(off + keyOffset, profile_)
                    : static_cast<std::uint64_t>(
                          readU32(image_.data + off + keyOffset));

            if (havePreviousKey && key <= previousKey) {
                add(IssueCode::KeyNotStrictlyIncreasing, tree,
                    off + keyOffset, key,
                    "key " + hex64(key) + " at entry " + decimal(index) +
                        " is not strictly greater than previous key " +
                        hex64(previousKey));
            }
            if (key < work.minKey) {
                add(IssueCode::KeyRangeViolation, tree, off + keyOffset, key,
                    "key " + hex64(key) + " falls below the separator bound " +
                        hex64(work.minKey) + " inherited from the parent");
            }
            previousKey = key;
            havePreviousKey = true;

            const std::size_t refOffset =
                base + ((kind == TreeKind::Bbt) ? profile_.idBytes
                                                : profile_.nbtRefOffset());
            if (!image_.within(off + refOffset, profile_.brefBytes)) {
                add(IssueCode::PageTailTruncated, tree, off + refOffset, index,
                    "entry BREF read crosses the page boundary");
                break;
            }

            const Bref ref = readBref(image_, off + refOffset, profile_);
            const std::size_t ibFieldOffset =
                off + refOffset + profile_.idBytes;

            if (cLevel > 0) {
                if (ref.bid == 0) {
                    add(IssueCode::RefZeroBid, tree, off + refOffset, 0,
                        "internal entry references a child page with BID 0");
                }
                if (ref.ib % kPageSize != 0) {
                    add(IssueCode::RefAlignment, tree, ibFieldOffset, ref.ib,
                        "child page IB must be 512-byte aligned");
                }
                if (!image_.within(static_cast<std::size_t>(ref.ib),
                                   kPageSize)) {
                    add(IssueCode::RefOffsetOutOfBounds, tree, ibFieldOffset,
                        ref.ib,
                        "child page extent [ib, ib+512) is outside image");
                }

                if (work.depth + 1 > options_.maxTreeDepth) {
                    add(IssueCode::TreeDepthLimit, tree, ibFieldOffset,
                        work.depth + 1,
                        "child edge exceeds Options.maxTreeDepth");
                } else if (seen.find(ref.ib) != seen.end()) {
                    add(IssueCode::TreeCycleDetected, tree, ibFieldOffset,
                        ref.ib,
                        "child page " + hex64(ref.ib) +
                            " was already visited: B-Tree cycle");
                } else {
                    seen.insert(ref.ib);
                    stack.push_back(PageWork{ref.ib, cLevel, key, ref.bid,
                                             work.depth + 1});
                }
            } else if (kind == TreeKind::Bbt) {
                bbtLeaves_.push_back(
                    BbtLeaf{key, ref.bid, ref.ib, off, off + refOffset});
            } else {
                nbtLeaves_.push_back(NbtLeaf{
                    static_cast<std::uint32_t>(key), ref.bid, ref.ib, off,
                    off + refOffset});
            }
        }
    }

    void buildCatalogAndResolveBlocks() {
        for (std::size_t i = 0; i < bbtLeaves_.size(); ++i) {
            const BbtLeaf& leaf = bbtLeaves_[i];
            if (leaf.key != leaf.refBid) {
                add(IssueCode::BbtLeafBidMismatch, "BBT", leaf.refOffset,
                    leaf.key,
                    "BBT leaf key BID " + hex64(leaf.key) +
                        " != BREF.bid " + hex64(leaf.refBid));
            }
            const auto inserted = catalogByBid_.emplace(leaf.refBid, i);
            if (!inserted.second) {
                add(IssueCode::DuplicateBlockBid, "BBT", leaf.refOffset,
                    leaf.refBid, "duplicate BID " + hex64(leaf.refBid) +
                                    " in the BBT index");
            }
        }

        for (const BbtLeaf& leaf : bbtLeaves_) {
            resolveBlock(leaf.ib, leaf.refBid, "BBT");
        }

        report_.bbtLeafEntries = bbtLeaves_.size();
        report_.nbtLeafEntries = nbtLeaves_.size();
    }

    ResolvedBlock resolveBlock(std::uint64_t ib, std::uint64_t expectedBid,
                               const char* tree) {
        ResolvedBlock result;
        result.off = ib;

        if (ib % kBlockAlign != 0) {
            add(IssueCode::RefAlignment, tree, ib, ib,
                "block IB must be 64-byte aligned");
        }
        if (ib > image_.size) {
            add(IssueCode::RefOffsetOutOfBounds, tree, ib, ib,
                "block offset is beyond the image");
            return result;
        }

        const std::uint64_t maxExtent =
            alignUp64(0xFFFFull + profile_.trailerBytes, kBlockAlign);
        bool haveMismatchCandidate = false;
        ResolvedBlock mismatchCandidate;

        for (std::uint64_t extent = kBlockAlign; extent <= maxExtent;
             extent += kBlockAlign) {
            if (extent > image_.size - static_cast<std::size_t>(ib)) {
                break;
            }
            const std::size_t trailerAt =
                static_cast<std::size_t>(ib + extent - profile_.trailerBytes);
            const std::uint16_t cb = readU16(image_.data + trailerAt);
            const std::uint64_t canonicalExtent =
                alignUp64(static_cast<std::uint64_t>(cb) +
                              profile_.trailerBytes,
                          kBlockAlign);
            if (canonicalExtent != extent) {
                continue;
            }
            const std::uint64_t trailerBid =
                readId(image_.data + trailerAt + 8, profile_.idBytes);

            if (!options_.checkTrailerBid || trailerBid == expectedBid) {
                result.extent = extent;
                result.cb = cb;
                result.trailerBid = trailerBid;
                result.bidMatched =
                    !options_.checkTrailerBid || trailerBid == expectedBid;
                break;
            }
            if (!haveMismatchCandidate) {
                mismatchCandidate.extent = extent;
                mismatchCandidate.cb = cb;
                mismatchCandidate.trailerBid = trailerBid;
                mismatchCandidate.bidMatched = false;
                haveMismatchCandidate = true;
            }
        }

        if (result.extent == 0 && haveMismatchCandidate) {
            result = mismatchCandidate;
            add(IssueCode::BlockBidMismatch, tree,
                ib + result.extent - profile_.trailerBytes + 8,
                result.trailerBid,
                "block trailer BID " + hex64(result.trailerBid) +
                    " does not match referenced BID " + hex64(expectedBid));
        } else if (result.extent == 0) {
            add(IssueCode::BlockTrailerNotFound, tree, ib, expectedBid,
                "no self-consistent BLOCKTRAILER (cb/extent/BID) found");
            return result;
        }

        ledger_.push_back(ExtentRecord{Range{ib, result.extent}, "BLOCK",
                                       expectedBid, ib});
        ++report_.blocksResolved;

        if (image_.within(static_cast<std::size_t>(ib), 2)) {
            const std::uint8_t typeByte = image_.byte(ib);
            const std::uint8_t levelByte = image_.byte(ib + 1);
            if (typeByte == kBlockTypeIndirect) {
                result.indirectMarker = true;
                result.indirectLevel = levelByte;
            }
        }

        resolvedByOff_[ib] = result;
        return result;
    }

    ResolvedBlock resolveOrGet(std::uint64_t ib, std::uint64_t bid,
                               const char* tree) {
        const auto existing = resolvedByOff_.find(ib);
        if (existing != resolvedByOff_.end()) {
            return existing->second;
        }
        return resolveBlock(ib, bid, tree);
    }

    void crossCheckNbt() {
        for (const NbtLeaf& leaf : nbtLeaves_) {
            const auto catalogIt = catalogByBid_.find(leaf.refBid);
            if (catalogIt == catalogByBid_.end()) {
                add(IssueCode::NbtBidMissingInBbt, "NBT", leaf.refOffset,
                    leaf.refBid,
                    "NBT entry references BID " + hex64(leaf.refBid) +
                        " which is absent from the BBT");
                continue;
            }
            const BbtLeaf& bbtLeaf = bbtLeaves_[catalogIt->second];
            if (bbtLeaf.ib != leaf.ib) {
                add(IssueCode::CrossTreeLocationMismatch, "NBT",
                    leaf.refOffset, leaf.refBid,
                    "NBT BREF IB " + hex64(leaf.ib) +
                        " differs from BBT location " + hex64(bbtLeaf.ib));
            }
        }
    }

    void validateIndirectRoots() {
        for (const BbtLeaf& leaf : bbtLeaves_) {
            const auto resolvedIt = resolvedByOff_.find(leaf.ib);
            if (resolvedIt == resolvedByOff_.end()) {
                continue;
            }
            if (resolvedIt->second.indirectMarker) {
                visitIndirect(leaf.ib, leaf.refBid, 0);
            }
        }
    }

    IndirectResult visitIndirect(std::uint64_t off, std::uint64_t bid,
                                 unsigned depth) {
        const auto doneIt = indirectDone_.find(off);
        if (doneIt != indirectDone_.end()) {
            return doneIt->second;
        }
        if (indirectOnPath_.find(off) != indirectOnPath_.end()) {
            add(IssueCode::IndirectCycleDetected, "INDIRECT", off, bid,
                "XBLOCK/XXBLOCK reference cycle or aliasing at " +
                    hex64(off));
            ++report_.cycleFindings;
            return IndirectResult{};
        }
        if (depth > options_.maxTreeDepth) {
            add(IssueCode::IndirectDepthLimit, "INDIRECT", off, depth,
                "indirect reference chain depth exceeds budget");
            return IndirectResult{};
        }
        if (report_.indirectNodesVisited >= options_.maxIndirectNodes) {
            add(IssueCode::IndirectNodeBudget, "INDIRECT", off,
                report_.indirectNodesVisited,
                "indirect node visit budget exhausted");
            return IndirectResult{};
        }
        ++report_.indirectNodesVisited;
        indirectOnPath_.insert(off);

        IndirectResult result;
        if (!image_.within(static_cast<std::size_t>(off), 8)) {
            add(IssueCode::IndirectHeaderInvalid, "INDIRECT", off, 8,
                "indirect block header (btype/cLevel/cEnt/lcbTotal) truncated");
        } else {
            const std::uint8_t typeByte = image_.byte(off);
            const std::uint8_t levelByte = image_.byte(off + 1);
            const std::uint16_t count = readU16(image_.data + off + 2);
            const std::uint32_t lcbTotal = readU32(image_.data + off + 4);

            if (typeByte != kBlockTypeIndirect) {
                add(IssueCode::IndirectHeaderInvalid, "INDIRECT", off,
                    typeByte,
                    "indirect block btype must be 0x01");
            } else if (levelByte == kLevelXBlock) {
                result = visitXBlock(off, count, lcbTotal, depth);
            } else if (levelByte == kLevelXxBlock) {
                result = visitXxBlock(off, count, lcbTotal, depth);
            } else {
                add(IssueCode::IndirectHeaderInvalid,
                    (levelByte == 0 ? "XBLOCK" : "XXBLOCK"), off + 1,
                    levelByte,
                    "indirect block cLevel must be 0x01 (XBLOCK) or 0x02 "
                    "(XXBLOCK)");
            }
        }

        indirectOnPath_.erase(off);
        indirectDone_[off] = result;
        return result;
    }

    bool checkIndirectArrayBounds(std::uint64_t off, std::uint16_t count,
                                   std::size_t entryBytes,
                                   const char* tree) {
        const std::size_t arrayOffset =
            static_cast<std::size_t>(off) + 8;
        std::size_t arrayBytes = 0;
        if (!checkedMulSize(static_cast<std::size_t>(count), entryBytes,
                            arrayBytes) ||
            !image_.within(arrayOffset, arrayBytes)) {
            add(IssueCode::IndirectHeaderInvalid, tree, off + 2, count,
                "cEnt array of " + decimal(count) + " entries x " +
                    decimal(entryBytes) + " bytes lies outside the image");
            return false;
        }
        const auto selfIt = resolvedByOff_.find(off);
        if (selfIt != resolvedByOff_.end() &&
            8 + arrayBytes > selfIt->second.cb) {
            add(IssueCode::IndirectHeaderInvalid, tree, off + 2, count,
                "cEnt array (" + decimal(8 + arrayBytes) +
                    " bytes including header) exceeds block cb=" +
                    decimal(selfIt->second.cb));
        }
        return true;
    }

    IndirectResult visitXBlock(std::uint64_t off, std::uint16_t count,
                               std::uint32_t lcbTotal, unsigned depth) {
        const char* tree = "XBLOCK";
        if (!checkIndirectArrayBounds(off, count, profile_.brefBytes, tree)) {
            return IndirectResult{};
        }

        const std::size_t arrayOffset =
            static_cast<std::size_t>(off) + 8;
        IndirectResult aggregate;

        for (std::uint16_t i = 0; i < count; ++i) {
            const std::size_t entryOffset =
                arrayOffset + static_cast<std::size_t>(i) * profile_.brefBytes;
            const std::uint64_t childBid = image_.id(entryOffset, profile_);
            const std::uint64_t childIb =
                image_.id(entryOffset + profile_.idBytes, profile_);
            const std::size_t ibField = entryOffset + profile_.idBytes;

            if (childBid == 0) {
                add(IssueCode::IndirectMissingBid, tree, entryOffset, 0,
                    "XBLOCK entry " + decimal(i) + " has a missing (zero) BID");
            }
            if (childIb % kBlockAlign != 0) {
                add(IssueCode::RefAlignment, tree, ibField, childIb,
                    "XBLOCK child IB must be 64-byte aligned");
            }
            if (childIb > image_.size) {
                add(IssueCode::RefOffsetOutOfBounds, tree, ibField, childIb,
                    "XBLOCK child IB is outside the image");
            }

            const ResolvedBlock child = resolveOrGet(childIb, childBid, tree);
            if (child.indirectMarker) {
                visitIndirect(childIb, childBid, depth + 1);
            } else if (!aggregate.overflow) {
                std::uint64_t summed = 0;
                if (!checkedAddU64(aggregate.total, child.cb, summed)) {
                    aggregate.overflow = true;
                    add(IssueCode::LcbTotalOverflow, tree, off + 4,
                        aggregate.total,
                        "accumulating XBLOCK child lengths overflowed uint64");
                } else {
                    aggregate.total = summed;
                }
            }
        }

        finalizeLcbTotal(aggregate, lcbTotal, tree, off);
        return aggregate;
    }

    IndirectResult visitXxBlock(std::uint64_t off, std::uint16_t count,
                                std::uint32_t lcbTotal, unsigned depth) {
        const char* tree = "XXBLOCK";
        if (!checkIndirectArrayBounds(off, count, profile_.idBytes, tree)) {
            return IndirectResult{};
        }

        const std::size_t arrayOffset =
            static_cast<std::size_t>(off) + 8;
        IndirectResult aggregate;

        for (std::uint16_t i = 0; i < count; ++i) {
            const std::size_t bidOffset =
                arrayOffset + static_cast<std::size_t>(i) * profile_.idBytes;
            const std::uint64_t childBid = image_.id(bidOffset, profile_);

            if (childBid == 0) {
                add(IssueCode::IndirectMissingBid, tree, bidOffset, 0,
                    "XXBLOCK rgbid entry " + decimal(i) +
                        " has a missing (zero) BID");
                continue;
            }

            const auto catalogIt = catalogByBid_.find(childBid);
            if (catalogIt == catalogByBid_.end()) {
                add(IssueCode::IndirectMissingBid, tree, bidOffset, childBid,
                    "XXBLOCK references BID " + hex64(childBid) +
                        " which does not exist in the BBT index");
                continue;
            }

            const BbtLeaf& childLeaf = bbtLeaves_[catalogIt->second];
            resolveOrGet(childLeaf.ib, childBid, tree);
            const IndirectResult sub =
                visitIndirect(childLeaf.ib, childBid, depth + 1);

            if (sub.overflow) {
                aggregate.overflow = true;
            }
            if (!aggregate.overflow) {
                std::uint64_t summed = 0;
                if (!checkedAddU64(aggregate.total, sub.total, summed)) {
                    aggregate.overflow = true;
                    add(IssueCode::LcbTotalOverflow, tree, off + 4,
                        aggregate.total,
                        "accumulating XXBLOCK XBLOCK totals overflowed uint64");
                } else {
                    aggregate.total = summed;
                }
            }
        }

        finalizeLcbTotal(aggregate, lcbTotal, tree, off);
        return aggregate;
    }

    void finalizeLcbTotal(const IndirectResult& aggregate,
                          std::uint32_t declared, const char* tree,
                          std::uint64_t off) {
        if (aggregate.overflow) {
            add(IssueCode::LcbTotalOverflow, tree, off + 4, aggregate.total,
                "lcbTotal accumulation wrapped; rejecting indirect block");
            return;
        }
        IssueCode code = IssueCode::None;
        if (!checkLcbTotal(aggregate.total, declared, &code)) {
            if (code == IssueCode::LcbTotalOverflow) {
                add(IssueCode::LcbTotalOverflow, tree, off + 4,
                    aggregate.total,
                    "accumulated data size " + decimal(aggregate.total) +
                        " exceeds the 32-bit lcbTotal field; 32-bit "
                        "accumulation would wrap");
            } else {
                add(IssueCode::LcbTotalMismatch, tree, off + 4,
                    aggregate.total,
                    "lcbTotal declared as " + decimal(declared) +
                        " but child lengths sum to " + decimal(aggregate.total));
            }
        }
    }

    void analyzeOverlaps() {
        if (!options_.checkPhysicalOverlap || ledger_.size() < 2) {
            return;
        }
        std::sort(ledger_.begin(), ledger_.end(),
                  [](const ExtentRecord& a, const ExtentRecord& b) {
                      if (a.range.start != b.range.start) {
                          return a.range.start < b.range.start;
                      }
                      return a.range.length > b.range.length;
                  });

        std::uint32_t reported = 0;
        for (std::size_t i = 0; i < ledger_.size(); ++i) {
            const std::uint64_t endI =
                ledger_[i].range.start + ledger_[i].range.length;
            for (std::size_t j = i + 1; j < ledger_.size(); ++j) {
                if (ledger_[j].range.start >= endI) {
                    break;
                }
                if (reported < kMaxOverlapFindings) {
                    const ExtentRecord& a = ledger_[i];
                    const ExtentRecord& b = ledger_[j];
                    add(IssueCode::PhysicalOverlap, a.kind, b.range.start,
                        b.range.length,
                        "physical extent " + hex64(a.range.start) + "+" +
                            decimal(a.range.length) + " (" + a.kind +
                            ") overlaps " + hex64(b.range.start) + "+" +
                            decimal(b.range.length) + " (" + b.kind + ")");
                    ++reported;
                } else {
                    add(IssueCode::PhysicalOverlap, "LEDGER",
                        ledger_[j].range.start, 0,
                        "overlap finding cap reached; further overlaps "
                        "suppressed");
                    return;
                }
            }
        }
    }
};

}  // namespace

bool Report::has(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t Report::count(IssueCode code) const {
    std::size_t result = 0;
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            ++result;
        }
    }
    return result;
}

Report validate(const std::uint8_t* data, std::size_t size,
                const Options& options) {
    Engine engine(data, size, options);
    return engine.run();
}

Report validate(const std::vector<std::uint8_t>& image,
                const Options& options) {
    return validate(image.data(), image.size(), options);
}

Report validateFile(const std::string& path, const Options& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        Report report;
        report.issues.push_back(Issue{IssueCode::FileOpenFailed, "FILE", 0, 0,
                                      "cannot open PST file: " + path});
        return report;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        Report report;
        report.issues.push_back(Issue{IssueCode::FileOpenFailed, "FILE", 0, 0,
                                      "cannot determine PST file size: " + path});
        return report;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file) {
            Report report;
            report.issues.push_back(
                Issue{IssueCode::FileOpenFailed, "FILE", 0, 0,
                      "short read while loading PST file: " + path});
            return report;
        }
    }
    return validate(buffer, options);
}

const char* issueCodeName(IssueCode code) {
    switch (code) {
    case IssueCode::None: return "None";
    case IssueCode::InputEmpty: return "InputEmpty";
    case IssueCode::InputTooSmall: return "InputTooSmall";
    case IssueCode::InputExceedsLimit: return "InputExceedsLimit";
    case IssueCode::FileOpenFailed: return "FileOpenFailed";
    case IssueCode::BadMagicBdn: return "BadMagicBdn";
    case IssueCode::BadClientMagicSm: return "BadClientMagicSm";
    case IssueCode::UnsupportedVersion: return "UnsupportedVersion";
    case IssueCode::HeaderTruncated: return "HeaderTruncated";
    case IssueCode::RootBrefTruncated: return "RootBrefTruncated";
    case IssueCode::RootBrefOffsetOutOfBounds: return "RootBrefOffsetOutOfBounds";
    case IssueCode::RootBrefAlignment: return "RootBrefAlignment";
    case IssueCode::RootBrefBadBid: return "RootBrefBadBid";
    case IssueCode::PageOffsetOutOfBounds: return "PageOffsetOutOfBounds";
    case IssueCode::PageTailTruncated: return "PageTailTruncated";
    case IssueCode::PageTailInconsistent: return "PageTailInconsistent";
    case IssueCode::PageEntryStrideInvalid: return "PageEntryStrideInvalid";
    case IssueCode::LevelNotStrictlyDecreasing: return "LevelNotStrictlyDecreasing";
    case IssueCode::KeyNotStrictlyIncreasing: return "KeyNotStrictlyIncreasing";
    case IssueCode::KeyRangeViolation: return "KeyRangeViolation";
    case IssueCode::TreeCycleDetected: return "TreeCycleDetected";
    case IssueCode::TreeDepthLimit: return "TreeDepthLimit";
    case IssueCode::TreePageBudget: return "TreePageBudget";
    case IssueCode::RefOffsetOutOfBounds: return "RefOffsetOutOfBounds";
    case IssueCode::RefAlignment: return "RefAlignment";
    case IssueCode::RefZeroBid: return "RefZeroBid";
    case IssueCode::PhysicalOverlap: return "PhysicalOverlap";
    case IssueCode::DuplicateBlockBid: return "DuplicateBlockBid";
    case IssueCode::BlockTrailerNotFound: return "BlockTrailerNotFound";
    case IssueCode::BlockLengthInvalid: return "BlockLengthInvalid";
    case IssueCode::BlockBidMismatch: return "BlockBidMismatch";
    case IssueCode::BbtLeafBidMismatch: return "BbtLeafBidMismatch";
    case IssueCode::NbtBidMissingInBbt: return "NbtBidMissingInBbt";
    case IssueCode::CrossTreeLocationMismatch: return "CrossTreeLocationMismatch";
    case IssueCode::IndirectHeaderInvalid: return "IndirectHeaderInvalid";
    case IssueCode::IndirectMissingBid: return "IndirectMissingBid";
    case IssueCode::IndirectCycleDetected: return "IndirectCycleDetected";
    case IssueCode::IndirectDepthLimit: return "IndirectDepthLimit";
    case IssueCode::IndirectNodeBudget: return "IndirectNodeBudget";
    case IssueCode::LcbTotalMismatch: return "LcbTotalMismatch";
    case IssueCode::LcbTotalOverflow: return "LcbTotalOverflow";
    case IssueCode::FindingLimitReached: return "FindingLimitReached";
    case IssueCode::InternalError: return "InternalError";
    }
    return "UnknownIssueCode";
}

std::string formatReport(const Report& report) {
    std::ostringstream out;
    out << "PST NDB static scan report\n";
    out << "==========================\n";
    out << "Image bytes      : " << report.inputBytes << '\n';
    out << "!BDN signature  : " << (report.recognized ? "recognized" : "not recognized")
        << '\n';
    out << "Format version   : ";
    switch (report.version) {
    case PstVersion::Ansi: out << "ANSI (wVer=0x0017, 32-bit BID/IB)\n"; break;
    case PstVersion::Unicode:
        out << "Unicode (wVer=0x0018, 64-bit BID/IB)\n";
        break;
    default: out << "unknown/unsupported\n"; break;
    }
    out << "BBT pages/entries: " << report.bbtPagesVisited << " / "
        << report.bbtLeafEntries << '\n';
    out << "NBT pages/entries: " << report.nbtPagesVisited << " / "
        << report.nbtLeafEntries << '\n';
    out << "Blocks resolved  : " << report.blocksResolved << '\n';
    out << "Indirect nodes   : " << report.indirectNodesVisited
        << " (cycle findings: " << report.cycleFindings << ")\n";
    out << "Result           : "
        << (report.clean() ? "PASS - no NDB violations"
                          : "FAIL - " + std::to_string(report.issues.size()) +
                                " finding(s)")
        << '\n';
    if (!report.issues.empty()) {
        out << "\nFindings:\n";
        for (const Issue& issue : report.issues) {
            out << "  [" << issue.tree << "] " << issueCodeName(issue.code)
                << " @0x" << std::hex << issue.offset << std::dec;
            if (issue.value != 0) {
                out << " value=0x" << std::hex << issue.value << std::dec;
            }
            out << " : " << issue.message << '\n';
        }
    }
    return out.str();
}

LengthSum accumulateLengths(const std::uint64_t* lengths, std::size_t count) {
    LengthSum result;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint64_t summed = 0;
        if (!detail::checkedAddU64(result.total, lengths[i], summed)) {
            result.overflow = true;
            return result;
        }
        result.total = summed;
    }
    return result;
}

bool checkLcbTotal(std::uint64_t accumulated, std::uint32_t declaredLcbTotal,
                   IssueCode* code) {
    if (accumulated > 0xFFFFFFFFull) {
        if (code != nullptr) {
            *code = IssueCode::LcbTotalOverflow;
        }
        return false;
    }
    if (static_cast<std::uint32_t>(accumulated) != declaredLcbTotal) {
        if (code != nullptr) {
            *code = IssueCode::LcbTotalMismatch;
        }
        return false;
    }
    return true;
}

}  // namespace pst::ndb
