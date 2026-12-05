// bfs_detect.cpp - Static BFS structure detector implementation.
//
// Design notes:
//  * All on-disk integers are decoded with bounded little-endian readers; the
//    parser never casts image bytes to packed structs.
//  * Every arithmetic result that can wrap is checked with wide integers.
//  * Block-run intervals are collected into a sweep for overlap detection.
//  * B+Tree pointer graphs use semantic cycle analysis: ordinary reciprocal
//    left/right sibling links are not cycles, while rings/self-loops and
//    cross-level back-edges are.
#include "bfsdetect/bfs_detect.hpp"
#include "bfs_format.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bfsdetect {

using namespace bfsdetect::fmt;

const char* codeName(Code code) noexcept {
    switch (code) {
        case Code::None: return "NONE";
        case Code::InputTooShort: return "INPUT_TOO_SHORT";
        case Code::SuperblockMagic: return "SUPERBLOCK_MAGIC";
        case Code::InvalidBlockSize: return "INVALID_BLOCK_SIZE";
        case Code::InvalidInodeSize: return "INVALID_INODE_SIZE";
        case Code::GeometryOverflow: return "GEOMETRY_OVERFLOW";
        case Code::GeometryInconsistent: return "GEOMETRY_INCONSISTENT";
        case Code::InodeMagic: return "INODE_MAGIC";
        case Code::InodeTruncated: return "INODE_TRUNCATED";
        case Code::RunLengthZero: return "RUN_LENGTH_ZERO";
        case Code::RunAgOutOfRange: return "RUN_AG_OUT_OF_RANGE";
        case Code::RunAgExtentOverflow: return "RUN_AG_EXTENT_OVERFLOW";
        case Code::RunGlobalOutOfRange: return "RUN_GLOBAL_OUT_OF_RANGE";
        case Code::RunInvadesMetadata: return "RUN_INVADES_METADATA";
        case Code::RunOverlap: return "RUN_OVERLAP";
        case Code::StreamSizeTooLarge: return "STREAM_SIZE_TOO_LARGE";
        case Code::BTreeMagic: return "BTREE_MAGIC";
        case Code::BTreeHeaderInvalid: return "BTREE_HEADER_INVALID";
        case Code::BTreeNodeUnaligned: return "BTREE_NODE_UNALIGNED";
        case Code::BTreeNodeOutOfImage: return "BTREE_NODE_OUT_OF_IMAGE";
        case Code::BTreeKeyArrayOverflow: return "BTREE_KEY_ARRAY_OVERFLOW";
        case Code::BTreeCycle: return "BTREE_CYCLE";
        case Code::BTreeDepthExceeded: return "BTREE_DEPTH_EXCEEDED";
        case Code::AttrCycle: return "ATTR_CYCLE";
        case Code::SmallDataOverflow: return "SMALL_DATA_OVERFLOW";
        case Code::TruncatedStructure: return "TRUNCATED_STRUCTURE";
    }
    return "UNKNOWN";
}

const char* runPathName(RunPath path) noexcept {
    switch (path) {
        case RunPath::Unknown: return "unknown";
        case RunPath::RootDir: return "root_dir";
        case RunPath::Indices: return "indices";
        case RunPath::Direct: return "direct";
        case RunPath::IndirectTable: return "indirect_table";
        case RunPath::IndirectData: return "indirect_data";
        case RunPath::DoubleTop: return "double_indirect_top";
        case RunPath::DoubleL1: return "double_indirect_l1";
        case RunPath::DoubleData: return "double_indirect_data";
        case RunPath::AttrDir: return "attributes_dir";
    }
    return "unknown";
}

bool Report::has(Code code) const {
    for (const Finding& f : findings) {
        if (f.code == code) return true;
    }
    return false;
}

std::size_t Report::count(Code code) const {
    std::size_t n = 0;
    for (const Finding& f : findings) {
        if (f.code == code) ++n;
    }
    return n;
}

std::string Report::text() const {
    std::string out;
    if (findings.empty()) {
        out = "BFS scan: CLEAN (no structural defects detected)\n";
        return out;
    }
    char line[512];
    for (const Finding& f : findings) {
        std::snprintf(line, sizeof(line), "[%s] %s (offset=%llu block=%llu inode=%u path=%s depth=%d)\n",
                      f.codeName.c_str(), f.message.c_str(),
                      static_cast<unsigned long long>(f.offset),
                      static_cast<unsigned long long>(f.block),
                      f.inode, runPathName(f.path), f.depth);
        out += line;
    }
    std::snprintf(line, sizeof(line), "BFS scan: REJECTED (%zu finding(s))\n", findings.size());
    out += line;
    return out;
}

namespace {

// Bounds-checked little-endian reader over the whole image.
class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    bool readU16(std::size_t off, std::uint16_t& value) const {
        const std::uint8_t* p = nullptr;
        if (!bytes(off, 2, p)) return false;
        value = loadLE16(p);
        return true;
    }
    bool readU32(std::size_t off, std::uint32_t& value) const {
        const std::uint8_t* p = nullptr;
        if (!bytes(off, 4, p)) return false;
        value = loadLE32(p);
        return true;
    }
    bool readU64(std::size_t off, std::uint64_t& value) const {
        const std::uint8_t* p = nullptr;
        if (!bytes(off, 8, p)) return false;
        value = loadLE64(p);
        return true;
    }
    std::size_t size() const noexcept { return size_; }

private:
    bool bytes(std::size_t off, std::size_t len, const std::uint8_t*& out) const {
        if (len > size_ || off > size_ - len) return false;
        out = data_ + off;
        return true;
    }
    const std::uint8_t* data_;
    std::size_t size_;
};

struct Run {
    std::uint32_t ag = 0;
    std::uint16_t start = 0;
    std::uint16_t len = 0;

    bool absent() const { return ag == 0 && start == 0 && len == 0; }
};

bool readRun(const Reader& rd, std::size_t off, Run& run) {
    std::uint32_t ag = 0;
    std::uint16_t start = 0;
    std::uint16_t len = 0;
    if (!rd.readU32(off + BR_AG, ag) ||
        !rd.readU16(off + BR_START, start) ||
        !rd.readU16(off + BR_LEN, len)) {
        return false;
    }
    run = Run{ag, start, len};
    return true;
}

struct Geometry {
    std::uint32_t blockSize = 0;
    std::uint32_t blockShift = 0;
    std::uint64_t numBlocks = 0;
    std::uint64_t usedBlocks = 0;
    std::uint32_t inodeSize = 0;
    std::uint32_t blocksPerAg = 0;
    std::uint32_t agShift = 0;
    std::uint32_t numAgs = 0;
    std::uint64_t imageSize = 0;
    bool agGeometryCoherent = false;
};

struct ResolvedRun {
    Run run;
    std::uint64_t startBlock = 0; // global physical block (inclusive)
    std::uint64_t endBlock = 0;   // global physical block (exclusive)
};

struct TrackedRun {
    ResolvedRun rr;
    std::uint32_t inode = 0;
    RunPath path = RunPath::Unknown;
    std::size_t descOff = 0;
    std::uint64_t seq = 0;
};

struct ReservedInterval {
    std::uint64_t startBlock = 0;
    std::uint64_t endBlock = 0;
    const char* region = "";
};

struct InodeInfo {
    std::uint64_t base = 0;
    std::uint64_t block = 0;
    std::uint32_t num = 0;
    std::uint64_t streamSize = 0;
    Run direct[DS_DIRECT_COUNT];
    Run indirect;
    Run doubleIndirect;
    Run attributes;
};

class ScanContext {
public:
    ScanContext(Report& report, const Reader& reader, Geometry& geo)
        : rep(report), rd(reader), g(geo) {}

    Finding& add(Code code, std::string message, std::uint64_t offset = 0,
             std::uint64_t block = 0, std::uint32_t inode = 0,
             RunPath path = RunPath::Unknown, int depth = 0) {
        Finding f;
        f.code = code;
        f.codeName = codeName(code);
        f.message = std::move(message);
        f.offset = offset;
        f.block = block;
        f.inode = inode;
        f.path = path;
        f.depth = depth;
        rep.findings.push_back(std::move(f));
        return rep.findings.back();
    }

    // Validate a block_run against geometry and resolve its global interval.
    // Returns 1 when usable (out set), 0 when the run is all-zero (absent),
    // and -1 when malformed (a classification finding is emitted).
    int checkRun(const Run& run, std::size_t descOff, std::uint32_t inode,
                 RunPath path, ResolvedRun& out) {
        if (run.absent()) return 0;

        if (run.len == 0) {
            add(Code::RunLengthZero,
                "active block_run has len == 0", descOff, 0, inode, path);
            return -1;
        }
        if (run.ag >= g.numAgs) {
            add(Code::RunAgOutOfRange,
                "block_run allocation_group " + std::to_string(run.ag) +
                    " >= num_ags " + std::to_string(g.numAgs),
                descOff, 0, inode, path);
            return -1;
        }
        const std::uint32_t agExtent = static_cast<std::uint32_t>(run.start) + run.len;
        if (agExtent > g.blocksPerAg) {
            add(Code::RunAgExtentOverflow,
                "block_run start+len (" + std::to_string(agExtent) +
                    ") exceeds blocks_per_ag (" + std::to_string(g.blocksPerAg) + ")",
                descOff, 0, inode, path);
            return -1;
        }
        if (g.agShift >= 64) {
            add(Code::GeometryOverflow, "ag_shift out of range", descOff, 0, inode, path);
            return -1;
        }
        const std::uint64_t agBase = std::uint64_t(run.ag) << g.agShift;
        std::uint64_t gstart = 0;
        if (!checkedAdd(agBase, run.start, gstart)) {
            add(Code::RunGlobalOutOfRange, "global block start wraps 64 bits",
                descOff, 0, inode, path);
            return -1;
        }
        std::uint64_t gend = 0;
        if (!checkedAdd(gstart, run.len, gend)) {
            add(Code::RunGlobalOutOfRange, "global block end wraps 64 bits",
                descOff, gstart, inode, path);
            return -1;
        }
        if (gend > g.numBlocks) {
            add(Code::RunGlobalOutOfRange,
                "block_run global interval [" + std::to_string(gstart) + "," +
                    std::to_string(gend) + ") exceeds num_blocks " +
                    std::to_string(g.numBlocks),
                descOff, gstart, inode, path);
            return -1;
        }
        const std::uint64_t byteEnd = gend * g.blockSize; // gend<=numBlocks and
                                                          // numBlocks*bs<=size
        if (byteEnd > g.imageSize) {
            add(Code::RunGlobalOutOfRange,
                "block_run byte interval exceeds image length", descOff, gstart, inode, path);
            return -1;
        }
        out.run = run;
        out.startBlock = gstart;
        out.endBlock = gend;
        return 1;
    }

    // Validate and register a run for overlap/metadata analysis.
    bool considerRun(const Run& run, std::size_t descOff, std::uint32_t inode,
                     RunPath path, ResolvedRun& out, bool& present) {
        const int status = checkRun(run, descOff, inode, path, out);
        present = (status == 1);
        if (status != 1) return status == 0;
        TrackedRun tr;
        tr.rr = out;
        tr.inode = inode;
        tr.path = path;
        tr.descOff = descOff;
        tr.seq = nextSeq_++;
        tracked.push_back(std::move(tr));
        return true;
    }

    Report& rep;
    const Reader& rd;
    Geometry& g;
    std::vector<TrackedRun> tracked;
    std::vector<ReservedInterval> reserved;

private:
    static bool checkedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
        if (a > UINT64_MAX - b) return false;
        result = a + b;
        return true;
    }
    std::uint64_t nextSeq_ = 0;
};

bool isPowerOfTwo(std::uint32_t v) {
    return v != 0 && (v & (v - 1)) == 0;
}

std::string runLabel(const TrackedRun& t) {
    const Run& r = t.rr.run;
    return "inode " + std::to_string(t.inode) + " " + runPathName(t.path) +
           " run(ag=" + std::to_string(r.ag) + ",start=" + std::to_string(r.start) +
           ",len=" + std::to_string(r.len) + ") blocks [" +
           std::to_string(t.rr.startBlock) + "," + std::to_string(t.rr.endBlock) + ")";
}

std::string hex64(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

// Parse the inline small_data attribute list of one inode.
void checkSmallData(const InodeInfo& ino, std::uint32_t inodeSize, ScanContext& ctx) {
    const std::size_t base = static_cast<std::size_t>(ino.base);
    std::size_t pos = IN_SMALL_DATA; // offset relative to inode start
    while (pos + SD_HEADER_SIZE <= inodeSize) {
        std::uint16_t nameSize = 0;
        std::uint16_t dataSize = 0;
        std::uint32_t type = 0;
        const std::size_t headerOff = base + pos;
        if (!ctx.rd.readU32(headerOff + SD_TYPE, type) ||
            !ctx.rd.readU16(headerOff + SD_NAME_SIZE, nameSize) ||
            !ctx.rd.readU16(headerOff + SD_DATA_SIZE, dataSize)) {
            ctx.add(Code::TruncatedStructure, "small_data entry header unreadable",
                    headerOff, ino.block, ino.num, RunPath::Unknown);
            return;
        }
        // An all-zero header terminates the inline list (zero padding).
        if (nameSize == 0 && dataSize == 0 && type == 0) break;
        // Wide arithmetic models the vulnerable name_size+data_size sum and
        // exposes 16/32-bit wrap attempts instead of wrapping inside the parser.
        const std::uint64_t entrySpan =
            std::uint64_t(SD_HEADER_SIZE) + std::uint64_t(nameSize) + std::uint64_t(dataSize);
        if (entrySpan > std::uint64_t(inodeSize) - pos) {
            ctx.add(Code::SmallDataOverflow,
                "small_data entry name_size+data_size (" + std::to_string(nameSize) + "+" +
                    std::to_string(dataSize) + ") escapes inode_size " +
                    std::to_string(inodeSize),
                headerOff, ino.block, ino.num);
            return;
        }
        pos += static_cast<std::size_t>(entrySpan);
    }
}

// Walk direct / single-indirect / double-indirect run trees of one inode and
// register every physical extent for overlap analysis. Also verifies that the
// declared stream size fits the summed data-extent bytes.
void walkInodeRuns(const InodeInfo& ino, ScanContext& ctx) {
    std::uint64_t dataCapBytes = 0;
    const std::uint32_t bs = ctx.g.blockSize;

    for (std::size_t i = 0; i < DS_DIRECT_COUNT; ++i) {
        const std::size_t descOff = ino.base + IN_DATA_STREAM + DS_DIRECT + i * kBlockRunSize;
        ResolvedRun rr;
        bool present = false;
        if (!ctx.considerRun(ino.direct[i], descOff, ino.num, RunPath::Direct, rr, present)) {
            continue;
        }
        if (present) dataCapBytes += std::uint64_t(rr.run.len) * bs;
    }

    // Single indirect: the indirect run locates a block full of block_run
    // descriptors, each describing a data extent.
    if (!ino.indirect.absent()) {
        const std::size_t descOff = ino.base + IN_DATA_STREAM + DS_INDIRECT;
        ResolvedRun table;
        bool present = false;
        if (ctx.considerRun(ino.indirect, descOff, ino.num, RunPath::IndirectTable, table, present) &&
            present) {
            const std::size_t entries = bs / kBlockRunSize;
            const std::size_t tableByte = static_cast<std::size_t>(table.startBlock * bs);
            for (std::size_t i = 0; i < entries; ++i) {
                Run entry;
                const std::size_t eoff = tableByte + i * kBlockRunSize;
                if (!readRun(ctx.rd, eoff, entry)) {
                    ctx.add(Code::TruncatedStructure,
                            "indirect block_run table entry unreadable", eoff,
                            table.startBlock, ino.num, RunPath::IndirectTable);
                    break;
                }
                ResolvedRun data;
                bool ep = false;
                if (ctx.considerRun(entry, eoff, ino.num, RunPath::IndirectData, data, ep) && ep) {
                    dataCapBytes += std::uint64_t(data.run.len) * bs;
                }
            }
        }
    }

    // Double indirect: double_indirect run -> top table of L1 block runs ->
    // each L1 block holds data runs (two-level pointer tree).
    if (!ino.doubleIndirect.absent()) {
        const std::size_t descOff = ino.base + IN_DATA_STREAM + DS_DOUBLE_INDIRECT;
        ResolvedRun top;
        bool present = false;
        if (ctx.considerRun(ino.doubleIndirect, descOff, ino.num, RunPath::DoubleTop, top, present) &&
            present) {
            const std::size_t entries = bs / kBlockRunSize;
            const std::size_t topByte = static_cast<std::size_t>(top.startBlock * bs);
            for (std::size_t i = 0; i < entries; ++i) {
                Run l1;
                const std::size_t l1DescOff = topByte + i * kBlockRunSize;
                if (!readRun(ctx.rd, l1DescOff, l1)) {
                    ctx.add(Code::TruncatedStructure,
                            "double-indirect top entry unreadable", l1DescOff,
                            top.startBlock, ino.num, RunPath::DoubleTop);
                    break;
                }
                ResolvedRun l1rr;
                bool l1p = false;
                if (!ctx.considerRun(l1, l1DescOff, ino.num, RunPath::DoubleL1, l1rr, l1p) || !l1p) {
                    continue;
                }
                const std::size_t l1Byte = static_cast<std::size_t>(l1rr.startBlock * bs);
                for (std::size_t j = 0; j < entries; ++j) {
                    Run l2;
                    const std::size_t l2DescOff = l1Byte + j * kBlockRunSize;
                    if (!readRun(ctx.rd, l2DescOff, l2)) {
                        ctx.add(Code::TruncatedStructure,
                                "double-indirect L2 entry unreadable", l2DescOff,
                                l1rr.startBlock, ino.num, RunPath::DoubleL1);
                        break;
                    }
                    ResolvedRun data;
                    bool dp = false;
                    if (ctx.considerRun(l2, l2DescOff, ino.num, RunPath::DoubleData, data, dp) && dp) {
                        dataCapBytes += std::uint64_t(data.run.len) * bs;
                    }
                }
            }
        }
    }

    // Extended-attribute directory run (cycle analysis happens separately).
    if (!ino.attributes.absent()) {
        const std::size_t descOff = ino.base + IN_ATTR_RUN;
        ResolvedRun attr;
        bool present = false;
        ctx.considerRun(ino.attributes, descOff, ino.num, RunPath::AttrDir, attr, present);
    }

    if (ino.streamSize > dataCapBytes) {
        ctx.add(Code::StreamSizeTooLarge,
                "data_stream.size " + std::to_string(ino.streamSize) +
                    " exceeds mapped data byte cap " + std::to_string(dataCapBytes),
                ino.base + IN_DATA_STREAM + DS_SIZE, ino.block, ino.num, RunPath::Direct);
    }

    checkSmallData(ino, ctx.g.inodeSize, ctx);
}

// Report every overlapping pair among validated intervals via a start-sorted
// sweep. Each pair is reported once (the later-starting run is the primary).
void detectOverlaps(ScanContext& ctx) {
    std::vector<TrackedRun>& runs = ctx.tracked;
    std::sort(runs.begin(), runs.end(), [](const TrackedRun& a, const TrackedRun& b) {
        if (a.rr.startBlock != b.rr.startBlock) return a.rr.startBlock < b.rr.startBlock;
        return a.seq < b.seq;
    });
    std::vector<std::size_t> active;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const TrackedRun& cur = runs[i];
        active.erase(std::remove_if(active.begin(), active.end(),
                                   [&](std::size_t j) {
                                       return runs[j].rr.endBlock <= cur.rr.startBlock;
                                   }),
                     active.end());
        for (std::size_t j : active) {
            const TrackedRun& prev = runs[j];
            const std::uint64_t overlapStart =
                std::max(cur.rr.startBlock, prev.rr.startBlock);
            const std::uint64_t overlapEnd = std::min(cur.rr.endBlock, prev.rr.endBlock);
            std::string msg = "physical block interval overlap [" +
                              std::to_string(overlapStart) + "," + std::to_string(overlapEnd) +
                              ") between " + runLabel(cur) + " and " + runLabel(prev);
            Finding& f = ctx.add(Code::RunOverlap, std::move(msg),
                    static_cast<std::size_t>(overlapStart * ctx.g.blockSize),
                    overlapStart, cur.inode, cur.path);
            f.inodeOther = prev.inode;
            f.pathOther = prev.path;
        }
        active.push_back(i);
    }

    // Metadata intrusion: any tracked run intersecting the superblock/bitmap/log
    // reserved windows.
    for (const TrackedRun& t : runs) {
        for (const ReservedInterval& ri : ctx.reserved) {
            if (t.rr.startBlock < ri.endBlock && ri.startBlock < t.rr.endBlock) {
                ctx.add(Code::RunInvadesMetadata,
                        runLabel(t) + " invades the " + ri.region + " region blocks [" +
                            std::to_string(ri.startBlock) + "," + std::to_string(ri.endBlock) + ")",
                        t.descOff, t.rr.startBlock, t.inode, t.path);
            }
        }
    }
}

enum BtEdgeKind : int {
    BT_EDGE_DOWN = 0,
    BT_EDGE_LEFT = 1,
    BT_EDGE_RIGHT = 2,
    BT_EDGE_OVERFLOW = 3
};

const char* btEdgeName(int kind) {
    switch (kind) {
        case BT_EDGE_DOWN: return "value-child";
        case BT_EDGE_LEFT: return "left";
        case BT_EDGE_RIGHT: return "right";
        default: return "overflow";
    }
}

struct BtNodeInfo {
    std::uint64_t left = 0;
    std::uint64_t right = 0;
    std::uint64_t overflow = 0;
    std::uint16_t keyCount = 0;
    std::uint16_t keyLength = 0;
    int depth = 1;
};

struct BtEdge {
    std::uint64_t to;
    int kind;
};

// Validate and analyze one directory/index B+Tree rooted at the header located
// at hdrOff (absolute image offset). Performs pointer graph traversal with
// cycle detection, depth limit, node alignment/containment and key-array
// bounds checks.
void analyzeBTree(std::size_t hdrOff, const char* label, ScanContext& ctx) {
    const Reader& rd = ctx.rd;
    const std::size_t imageSize = rd.size();

    std::uint32_t magic = 0;
    std::uint32_t nodeSize = 0;
    std::uint32_t maxLevels = 0;
    std::uint64_t rootPtr = 0;
    if (!rd.readU32(hdrOff + BH_MAGIC, magic) ||
        !rd.readU32(hdrOff + BH_NODE_SIZE, nodeSize) ||
        !rd.readU32(hdrOff + BH_MAX_LEVELS, maxLevels) ||
        !rd.readU64(hdrOff + BH_ROOT_NODE_PTR, rootPtr)) {
        ctx.add(Code::TruncatedStructure,
                std::string(label) + " bplustree_header unreadable", hdrOff);
        return;
    }
    if (magic != kBTreeHeaderMagic) {
        ctx.add(Code::BTreeMagic,
                std::string(label) + " bplustree bad magic 0x" +
                    [](std::uint32_t v) { char b[16]; std::snprintf(b, sizeof(b), "%08x", v); return std::string(b); }(magic),
                hdrOff);
        return;
    }
    if (nodeSize < BN_FIXED_SIZE || nodeSize > imageSize) {
        ctx.add(Code::BTreeHeaderInvalid,
                std::string(label) + " bplustree node_size " + std::to_string(nodeSize) + " unusable",
                hdrOff + BH_NODE_SIZE);
        return;
    }

    auto pointerUsable = [&](std::uint64_t ptr, std::size_t fieldOff, const char* what) -> bool {
        if (ptr == 0) return true; // null pointer terminates a chain
        if (ptr % nodeSize != 0) {
            ctx.add(Code::BTreeNodeUnaligned,
                    std::string(label) + " " + what + " pointer " + hex64(ptr) +
                        " is not aligned to node_size " + std::to_string(nodeSize),
                    fieldOff, ptr / ctx.g.blockSize);
            return false;
        }
        if (ptr > imageSize || std::uint64_t(nodeSize) > imageSize - ptr) {
            ctx.add(Code::BTreeNodeOutOfImage,
                    std::string(label) + " " + what + " node at " + hex64(ptr) +
                        " (" + std::to_string(nodeSize) + " bytes) exceeds "
                        "image length",
                    fieldOff, ptr / ctx.g.blockSize);
            return false;
        }
        return true;
    };

    if (rootPtr == 0) {
        ctx.add(Code::BTreeHeaderInvalid,
                std::string(label) + " root_node_ptr is null",
                hdrOff + BH_ROOT_NODE_PTR);
        return;
    }
    if (!pointerUsable(rootPtr, hdrOff + BH_ROOT_NODE_PTR, "root_node_ptr")) {
        return;
    }

    std::unordered_map<std::uint64_t, BtNodeInfo> nodes;
    std::vector<std::uint64_t> work;
    std::vector<std::uint64_t> nodeOrder;
    nodes.emplace(rootPtr, BtNodeInfo{});
    nodes[rootPtr].depth = 1;
    work.push_back(rootPtr);
    nodeOrder.push_back(rootPtr);

    std::vector<std::pair<std::uint64_t, BtEdge>> allEdges;
    std::uint64_t maxDepth = 1;
    bool depthExceeded = false;

    while (!work.empty()) {
        const std::uint64_t off = work.back();
        work.pop_back();
        BtNodeInfo& info = nodes[off];
        const int depth = info.depth;

        std::uint16_t count = 0;
        std::uint16_t keyLength = 0;
        if (!rd.readU64(off + BN_LEFT, info.left) ||
            !rd.readU64(off + BN_RIGHT, info.right) ||
            !rd.readU64(off + BN_OVERFLOW, info.overflow) ||
            !rd.readU16(off + BN_KEY_COUNT, count) ||
            !rd.readU16(off + BN_KEY_LENGTH, keyLength)) {
            ctx.add(Code::TruncatedStructure,
                    std::string(label) + " bplustree_node header unreadable",
                    static_cast<std::size_t>(off), off / ctx.g.blockSize);
            continue;
        }
        info.keyCount = count;
        info.keyLength = keyLength;

        // Mandated invariant: all_key_length + all_key_count*(2+8) must fit
        // inside node_size (key bytes + u16 key-offset array + u64 value array).
        const std::uint64_t footprint =
            std::uint64_t(keyLength) + std::uint64_t(count) * std::uint64_t(2 + 8);
        bool arraysFit = footprint <= std::uint64_t(nodeSize);

        // Precise layout fit including the fixed header and 8-byte value
        // alignment; guards the actual array reads below.
        const std::size_t valueRel = alignUp(BN_FIXED_SIZE + std::size_t(count) * 2u, 8);
        const std::uint64_t preciseFootprint =
            std::uint64_t(valueRel) + std::uint64_t(count) * 8u + std::uint64_t(keyLength);
        if (preciseFootprint > std::uint64_t(nodeSize)) arraysFit = false;

        if (!arraysFit) {
            ctx.add(Code::BTreeKeyArrayOverflow,
                    std::string(label) + " node at offset " + std::to_string(off) +
                        ": all_key_length(" + std::to_string(keyLength) + ") + key/value "
                        "tables (" + std::to_string(count) + "*10=" + std::to_string(count * 10u) +
                        ") = " + std::to_string(footprint) + " exceeds node_size " +
                        std::to_string(nodeSize),
                    static_cast<std::size_t>(off + BN_KEY_COUNT), off / ctx.g.blockSize,
                    0, RunPath::Unknown, depth);
        }

        auto enqueuePointer = [&](std::uint64_t ptr, int kind, int childDepth,
                                  std::size_t fieldOff) {
            if (ptr == 0) return; // null sibling/child/overflow terminator
            if (!pointerUsable(ptr, fieldOff, btEdgeName(kind))) return;
            allEdges.emplace_back(off, BtEdge{ptr, kind});
            auto inserted = nodes.emplace(ptr, BtNodeInfo{});
            if (inserted.second) {
                inserted.first->second.depth = childDepth;
                nodeOrder.push_back(ptr);
                work.push_back(ptr);
            }
        };

        enqueuePointer(info.left, BT_EDGE_LEFT, depth, static_cast<std::size_t>(off + BN_LEFT));
        enqueuePointer(info.right, BT_EDGE_RIGHT, depth, static_cast<std::size_t>(off + BN_RIGHT));
        enqueuePointer(info.overflow, BT_EDGE_OVERFLOW, depth,
                       static_cast<std::size_t>(off + BN_OVERFLOW));

        // Value array entries are child node pointers for internal nodes and
        // inode numbers for leaf nodes. A value is treated as a pointer only
        // when it is a non-null, node_size-aligned, contained offset; ordinary
        // inode numbers are small and unaligned and are therefore data.
        if (arraysFit) {
            for (std::uint16_t i = 0; i < count; ++i) {
                std::uint64_t value = 0;
                const std::size_t vOff = static_cast<std::size_t>(off) + valueRel +
                                         std::size_t(i) * 8u;
                if (!rd.readU64(vOff, value)) {
                    ctx.add(Code::BTreeKeyArrayOverflow,
                            std::string(label) + " value array entry unreadable",
                            vOff, off / ctx.g.blockSize, 0, RunPath::Unknown, depth);
                    break;
                }
                if (value == 0) continue;
                const bool aligned = (value % nodeSize) == 0;
                const bool contained = aligned && value <= imageSize &&
                                       std::uint64_t(nodeSize) <= imageSize - value;
                if (!contained) continue; // leaf data (inode id) or non-pointer
                const int childDepth = depth + 1;
                maxDepth = std::max(maxDepth, std::uint64_t(childDepth));
                if (static_cast<std::uint64_t>(childDepth) > maxLevels) depthExceeded = true;
                enqueuePointer(value, BT_EDGE_DOWN, childDepth, vOff);
            }
        }
    }

    if (depthExceeded || maxDepth > maxLevels) {
        ctx.add(Code::BTreeDepthExceeded,
                std::string(label) + " B+Tree downward path reaches depth " +
                    std::to_string(maxDepth) + " but max_number_of_levels is " +
                    std::to_string(maxLevels),
                hdrOff + BH_MAX_LEVELS, 0, 0, RunPath::Unknown,
                static_cast<int>(maxDepth));
    }

    // Build the cycle-analysis graph. Reciprocal left links are the normal
    // reverse direction of a doubly-linked sibling chain and are excluded when
    // the target's right pointer points back; every other edge participates.
    std::unordered_map<std::uint64_t, std::vector<BtEdge>> adj;
    for (const auto& edgePair : allEdges) {
        const std::uint64_t from = edgePair.first;
        const BtEdge& e = edgePair.second;
        if (e.kind == BT_EDGE_LEFT) {
            auto itTarget = nodes.find(e.to);
            auto itFrom = nodes.find(from);
            if (itTarget != nodes.end() && itFrom != nodes.end() &&
                itTarget->second.right == from) {
                continue; // legitimate left/right reciprocity
            }
        }
        adj[from].push_back(e);
    }

    // Iterative DFS coloring to pinpoint a back-edge (self-loop or ring).
    std::unordered_map<std::uint64_t, int> color;
    bool cycleFound = false;
    std::uint64_t cycleFrom = 0;
    std::uint64_t cycleTo = 0;
    int cycleKind = -1;
    for (std::uint64_t start : nodeOrder) {
        if (color[start] != 0) continue;
        std::vector<std::pair<std::uint64_t, std::size_t>> stack;
        color[start] = 1;
        stack.emplace_back(start, 0);
        while (!stack.empty()) {
            std::uint64_t u = stack.back().first;
            std::size_t& nextIdx = stack.back().second;
            auto itAdj = adj.find(u);
            if (itAdj == adj.end() || nextIdx >= itAdj->second.size()) {
                color[u] = 2;
                stack.pop_back();
                continue;
            }
            const BtEdge e = itAdj->second[nextIdx++];
            if (color[e.to] == 0) {
                color[e.to] = 1;
                stack.emplace_back(e.to, 0);
            } else if (color[e.to] == 1) {
                cycleFound = true;
                cycleFrom = u;
                cycleTo = e.to;
                cycleKind = e.kind;
                break;
            }
        }
        if (cycleFound) break;
    }
    if (cycleFound) {
        ctx.add(Code::BTreeCycle,
                std::string(label) + " B+Tree pointer cycle: " + btEdgeName(cycleKind) +
                    " edge from node " + hex64(cycleFrom) + " back to node " +
                    hex64(cycleTo) + " (self-loop or cross-level ring)",
                static_cast<std::size_t>(cycleTo), cycleTo / ctx.g.blockSize,
                0, RunPath::Unknown, 0);
    }
}

// Attribute-directory graph analysis: seeds are every inode's attributes run;
// directory entries carry nested-directory block runs. Detects self references
// and nesting cycles with DFS coloring.
void analyzeAttributes(const std::vector<InodeInfo>& inodes, ScanContext& ctx) {
    const Reader& rd = ctx.rd;
    const std::uint32_t bs = ctx.g.blockSize;

    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> adj;
    std::unordered_set<std::uint64_t> seeds;

    for (const InodeInfo& ino : inodes) {
        if (ino.attributes.absent()) continue;
        // Re-validate through the shared checker (findings already emitted once
        // during run walking; considerRun would double-report, so resolve here
        // with a lightweight range decode using the same geometry rules).
        const Run& ar = ino.attributes;
        if (ar.len == 0 || ar.ag >= ctx.g.numAgs ||
            std::uint32_t(ar.start) + ar.len > ctx.g.blocksPerAg) {
            continue; // already classified
        }
        if (ctx.g.agShift >= 64) continue;
        const std::uint64_t agBase = std::uint64_t(ar.ag) << ctx.g.agShift;
        const std::uint64_t gstart = agBase + ar.start;
        const std::uint64_t gend = gstart + ar.len;
        if (gend > ctx.g.numBlocks) continue;
        if (ino.block == gstart) {
            ctx.add(Code::AttrCycle,
                    "inode " + std::to_string(ino.num) +
                        " attributes block_run points back to the inode's own block " +
                        std::to_string(ino.block) + " (self reference)",
                    ino.base + IN_ATTR_RUN, gstart, ino.num, RunPath::AttrDir);
            continue;
        }
        if (seeds.insert(gstart).second) {
            adj[gstart]; // ensure node exists
        }
    }

    // Expand each attribute directory block and collect nested edges.
    std::vector<std::uint64_t> work(seeds.begin(), seeds.end());
    std::unordered_set<std::uint64_t> visited;
    while (!work.empty()) {
        const std::uint64_t block = work.back();
        work.pop_back();
        if (!visited.insert(block).second) continue;
        const std::size_t dirOff = static_cast<std::size_t>(block) * bs;
        std::uint32_t magic = 0;
        std::uint16_t count = 0;
        if (!rd.readU32(dirOff + AD_MAGIC, magic)) continue; // not an attr dir
        if (magic != kAttrDirMagic) continue;
        if (!rd.readU16(dirOff + AD_ENTRY_COUNT, count)) continue;
        for (std::uint16_t i = 0; i < count; ++i) {
            const std::size_t entryOff = dirOff + AD_ENTRY_START +
                                         std::size_t(i) * AE_HEADER_SIZE;
            Run child;
            if (!readRun(rd, entryOff + AE_CHILD_RUN, child)) break;
            if (child.absent()) continue;
            if (child.len == 0 || child.ag >= ctx.g.numAgs ||
                std::uint32_t(child.start) + child.len > ctx.g.blocksPerAg ||
                ctx.g.agShift >= 64) {
                continue;
            }
            const std::uint64_t cBase = std::uint64_t(child.ag) << ctx.g.agShift;
            const std::uint64_t cstart = cBase + child.start;
            const std::uint64_t cend = cstart + child.len;
            if (cend > ctx.g.numBlocks) continue;
            adj[block].push_back(cstart);
            if (!visited.count(cstart)) work.push_back(cstart);
        }
    }

    // DFS coloring cycle detection over the attribute nesting graph.
    std::unordered_map<std::uint64_t, int> color;
    bool cycleFound = false;
    std::uint64_t cycFrom = 0;
    std::uint64_t cycTo = 0;
    for (const auto& seed : seeds) {
        if (color[seed] != 0) continue;
        std::vector<std::pair<std::uint64_t, std::size_t>> stack;
        color[seed] = 1;
        stack.emplace_back(seed, 0);
        while (!stack.empty()) {
            std::uint64_t u = stack.back().first;
            std::size_t& idx = stack.back().second;
            auto it = adj.find(u);
            if (it == adj.end() || idx >= it->second.size()) {
                color[u] = 2;
                stack.pop_back();
                continue;
            }
            const std::uint64_t v = it->second[idx++];
            if (color[v] == 0) {
                color[v] = 1;
                stack.emplace_back(v, 0);
            } else if (color[v] == 1) {
                cycleFound = true;
                cycFrom = u;
                cycTo = v;
                break;
            }
        }
        if (cycleFound) break;
    }
    if (cycleFound) {
        ctx.add(Code::AttrCycle,
                "extended-attribute directory nesting cycle: directory block " +
                    std::to_string(cycFrom) + " references directory block " +
                    std::to_string(cycTo) + " (self-loop or recursive attribute ring)",
                static_cast<std::size_t>(cycTo) * bs, cycTo);
    }
}

} // namespace

Report scanImage(const std::uint8_t* data, std::size_t size) {
    Report report;
    if (data == nullptr || size < kSuperblockOffset + SB_FIELD_END) {
        report.findings.push_back(Finding{Code::InputTooShort, codeName(Code::InputTooShort),
            "image is too small to contain the BFS superblock fields", size, 0, 0,
            RunPath::Unknown, 0});
        return report;
    }

    Reader rd(data, size);
    Geometry geo;
    ScanContext ctx(report, rd, geo);
    geo.imageSize = size;

    // ---- Stage 1: superblock magic -------------------------------------
    std::uint32_t m1 = 0, m2 = 0, m3 = 0;
    rd.readU32(kSuperblockOffset + SB_MAGIC1, m1);
    rd.readU32(kSuperblockOffset + SB_MAGIC2, m2);
    rd.readU32(kSuperblockOffset + SB_MAGIC3, m3);
    if (m1 != kSuperblockMagic1 || m2 != kSuperblockMagic2 || m3 != kSuperblockMagic3) {
        std::string detail;
        if (m1 != kSuperblockMagic1) detail += "magic1";
        if (m2 != kSuperblockMagic2) { if (!detail.empty()) detail += ","; detail += "magic2"; }
        if (m3 != kSuperblockMagic3) { if (!detail.empty()) detail += ","; detail += "magic3"; }
        ctx.add(Code::SuperblockMagic,
                "superblock magic mismatch (" + detail + ")", kSuperblockOffset);
        return report;
    }

    // ---- Stage 2: block geometry and 64-bit wrap/interception -----------
    if (!rd.readU32(kSuperblockOffset + SB_BLOCK_SIZE, geo.blockSize) ||
        !rd.readU32(kSuperblockOffset + SB_BLOCK_SHIFT, geo.blockShift) ||
        !rd.readU64(kSuperblockOffset + SB_NUM_BLOCKS, geo.numBlocks) ||
        !rd.readU64(kSuperblockOffset + SB_USED_BLOCKS, geo.usedBlocks) ||
        !rd.readU32(kSuperblockOffset + SB_INODE_SIZE, geo.inodeSize) ||
        !rd.readU32(kSuperblockOffset + SB_BLOCKS_PER_AG, geo.blocksPerAg) ||
        !rd.readU32(kSuperblockOffset + SB_AG_SHIFT, geo.agShift) ||
        !rd.readU32(kSuperblockOffset + SB_NUM_AGS, geo.numAgs)) {
        ctx.add(Code::TruncatedStructure, "superblock geometry fields unreadable",
                kSuperblockOffset);
        return report;
    }

    if (geo.blockSize < 512 || geo.blockSize > 8192 || !isPowerOfTwo(geo.blockSize) ||
        geo.blockShift >= 32 || (std::uint32_t(1) << geo.blockShift) != geo.blockSize) {
        ctx.add(Code::InvalidBlockSize,
                "block_size " + std::to_string(geo.blockSize) +
                    " must be a power of two in [512,8192] and 1<<block_shift (" +
                    std::to_string(geo.blockShift) + ") must equal block_size",
                kSuperblockOffset + SB_BLOCK_SIZE);
        return report;
    }
    if (geo.inodeSize < IN_SMALL_DATA + SD_HEADER_SIZE) {
        ctx.add(Code::InvalidInodeSize,
                "inode_size " + std::to_string(geo.inodeSize) + " is too small",
                kSuperblockOffset + SB_INODE_SIZE);
        return report;
    }

    // Aggregate all geometry wrap / exceeds-image conditions into a single
    // classification so a mutated superblock yields one precise finding.
    std::string overflowDetail;
    auto noteOverflow = [&](const std::string& msg) {
        if (!overflowDetail.empty()) overflowDetail += "; ";
        overflowDetail += msg;
    };

    if (geo.numAgs == 0 || geo.agShift >= 64) {
        noteOverflow("invalid allocation-group geometry (num_ags=" +
                     std::to_string(geo.numAgs) + ", ag_shift=" +
                     std::to_string(geo.agShift) + ")");
    } else {
        const std::uint64_t agBlocks = std::uint64_t(1) << geo.agShift;
        if (geo.numAgs > UINT64_MAX / agBlocks) {
            noteOverflow("num_ags * (1ULL << ag_shift) overflows 64 bits: num_ags=" +
                          std::to_string(geo.numAgs) + " ag_shift=" +
                          std::to_string(geo.agShift));
        } else {
            const std::uint64_t agTotalBlocks = std::uint64_t(geo.numAgs) * agBlocks;
            if (agTotalBlocks > UINT64_MAX / geo.blockSize) {
                noteOverflow("allocation-group byte span overflows 64 bits");
            } else {
                const std::uint64_t agTotalBytes = agTotalBlocks * geo.blockSize;
                if (agTotalBytes > size) {
                    noteOverflow("num_ags*(1<<ag_shift)*block_size = " +
                                 std::to_string(agTotalBytes) +
                                 " exceeds image length " + std::to_string(size));
                }
            }
            geo.agGeometryCoherent =
                (std::uint64_t(geo.blocksPerAg) == agBlocks) &&
                (geo.numBlocks == agTotalBlocks);
            if (!geo.agGeometryCoherent) {
                ctx.add(Code::GeometryInconsistent,
                    "geometry mismatch: blocks_per_ag=" + std::to_string(geo.blocksPerAg) +
                        " vs 1<<ag_shift=" + std::to_string(agBlocks) +
                        ", num_blocks=" + std::to_string(geo.numBlocks) +
                        " vs num_ags*ag_blocks=" + std::to_string(agTotalBlocks),
                    kSuperblockOffset + SB_BLOCKS_PER_AG);
            }
        }
    }

    if (geo.numBlocks > UINT64_MAX / geo.blockSize) {
        noteOverflow("num_blocks * block_size overflows 64 bits");
    } else {
        const std::uint64_t blockBytes = geo.numBlocks * geo.blockSize;
        if (blockBytes > size) {
            noteOverflow("num_blocks*block_size = " + std::to_string(blockBytes) +
                         " exceeds image length " + std::to_string(size));
        }
    }

    if (!overflowDetail.empty()) {
        // Geometry-dependent traversal is unsafe; the geometry finding is the
        // precise classification for this image.
        ctx.add(Code::GeometryOverflow, overflowDetail, kSuperblockOffset);
        return report;
    }

    // ---- Stage 3: mandatory superblock runs and reserved regions --------
    Run logRun, rootRun, indicesRun;
    if (!readRun(rd, kSuperblockOffset + SB_LOG_RUN, logRun) ||
        !readRun(rd, kSuperblockOffset + SB_ROOT_RUN, rootRun) ||
        !readRun(rd, kSuperblockOffset + SB_INDICES_RUN, indicesRun)) {
        ctx.add(Code::TruncatedStructure, "superblock block_run descriptors unreadable",
                kSuperblockOffset + SB_LOG_RUN);
        return report;
    }

    ResolvedRun logResolved;
    // The log run is metadata: validate it (classifies malformed log runs) but
    // keep its interval as a reserved region rather than an overlap participant.
    const int logStatus = ctx.checkRun(logRun, kSuperblockOffset + SB_LOG_RUN, 0,
                                       RunPath::Unknown, logResolved);
    if (logStatus == 1 && logResolved.endBlock > logResolved.startBlock) {
        ctx.reserved.push_back({logResolved.startBlock, logResolved.endBlock, "journal/log"});
    }

    ResolvedRun rootResolved;
    bool rootPresent = false;
    ctx.considerRun(rootRun, kSuperblockOffset + SB_ROOT_RUN, 0, RunPath::RootDir,
                    rootResolved, rootPresent);
    if (rootRun.absent()) {
        ctx.add(Code::RunLengthZero, "mandatory root_dir block_run is all-zero",
                kSuperblockOffset + SB_ROOT_RUN, 0, 0, RunPath::RootDir);
    }

    ResolvedRun indicesResolved;
    bool indicesPresent = false;
    ctx.considerRun(indicesRun, kSuperblockOffset + SB_INDICES_RUN, 0, RunPath::Indices,
                    indicesResolved, indicesPresent);
    if (indicesRun.absent()) {
        ctx.add(Code::RunLengthZero, "mandatory indices block_run is all-zero",
                kSuperblockOffset + SB_INDICES_RUN, 0, 0, RunPath::Indices);
    }

    // Reserved superblock/boot window and block-bitmap window derived from the
    // geometry profile (bitmap occupies ceil(num_blocks bits / block_size).
    const std::uint64_t sbBlocks =
        (std::uint64_t(kSuperblockOffset) + kSuperblockSize + geo.blockSize - 1) /
        geo.blockSize;
    ctx.reserved.push_back({0, sbBlocks, "superblock/boot"});
    const std::uint64_t bitmapBytes = (geo.numBlocks + 7u) / 8u;
    const std::uint64_t bitmapBlocks =
        std::max<std::uint64_t>(1, (bitmapBytes + geo.blockSize - 1) / geo.blockSize);
    ctx.reserved.push_back({sbBlocks, sbBlocks + bitmapBlocks, "block bitmap"});

    // ---- Stage 4: discover inodes by block-aligned magic scan ----------
    // In this profile every inode starts at a block boundary inside a run.
    std::vector<InodeInfo> inodes;
    for (std::size_t off = 0; off + 4 <= size; off += geo.blockSize) {
        std::uint32_t magic = 0;
        if (!rd.readU32(off + IN_MAGIC, magic) || magic != kInodeMagic) continue;
        if (off + geo.inodeSize > size) {
            ctx.add(Code::InodeTruncated,
                    "inode at offset " + std::to_string(off) + " extends past image end",
                    off, off / geo.blockSize);
            continue;
        }
        InodeInfo ino;
        ino.base = off;
        ino.block = off / geo.blockSize;
        std::uint32_t num = 0;
        if (!rd.readU32(off + IN_NUM, num)) continue;
        ino.num = num;
        for (std::size_t i = 0; i < DS_DIRECT_COUNT; ++i) {
            readRun(rd, off + IN_DATA_STREAM + DS_DIRECT + i * kBlockRunSize, ino.direct[i]);
        }
        std::uint64_t tmp64 = 0;
        rd.readU64(off + IN_DATA_STREAM + DS_MAX_DIRECT_RANGE, tmp64);
        readRun(rd, off + IN_DATA_STREAM + DS_INDIRECT, ino.indirect);
        rd.readU64(off + IN_DATA_STREAM + DS_MAX_INDIRECT_RANGE, tmp64);
        readRun(rd, off + IN_DATA_STREAM + DS_DOUBLE_INDIRECT, ino.doubleIndirect);
        rd.readU64(off + IN_DATA_STREAM + DS_MAX_DOUBLE_RANGE, tmp64);
        rd.readU64(off + IN_DATA_STREAM + DS_SIZE, ino.streamSize);
        readRun(rd, off + IN_ATTR_RUN, ino.attributes);
        inodes.push_back(ino);
    }

    // The root_dir run must locate the root inode structure.
    if (rootPresent && rootResolved.endBlock > rootResolved.startBlock) {
        const std::size_t rootByte = static_cast<std::size_t>(rootResolved.startBlock * geo.blockSize);
        std::uint32_t rootMagic = 0;
        if (rd.readU32(rootByte + IN_MAGIC, rootMagic) && rootMagic != kInodeMagic) {
            ctx.add(Code::InodeMagic,
                    "root_dir run points to offset " + std::to_string(rootByte) +
                        " but inode magic is 0x" +
                        [](std::uint32_t v) { char b[16]; std::snprintf(b, sizeof(b), "%08x", v); return std::string(b); }(rootMagic),
                    rootByte, rootResolved.startBlock);
        }
    }

    // ---- Stage 5: walk every inode's run trees -------------------------
    for (const InodeInfo& ino : inodes) {
        walkInodeRuns(ino, ctx);
    }

    // ---- Stage 6: overlap + metadata intrusion sweep ------------------
    detectOverlaps(ctx);

    // ---- Stage 7: B+Tree analyses (root directory + indices) ----------
    std::size_t rootTreeHeader = 0;
    bool haveRootTree = false;
    for (const InodeInfo& ino : inodes) {
        if (rootPresent && ino.block == rootResolved.startBlock && !ino.direct[0].absent()) {
            // direct[0] was already validated during the run walk; recompute
            // its byte start from geometry to locate the B+Tree header.
            const Run& d = ino.direct[0];
            if (d.len != 0 && d.ag < geo.numAgs &&
                std::uint32_t(d.start) + d.len <= geo.blocksPerAg && geo.agShift < 64) {
                rootTreeHeader = static_cast<std::size_t>(
                    (std::uint64_t(d.ag) << geo.agShift) * geo.blockSize +
                    std::uint64_t(d.start) * geo.blockSize);
                haveRootTree = true;
            }
            break;
        }
    }
    if (haveRootTree) {
        analyzeBTree(rootTreeHeader, "root-directory", ctx);
    }
    if (indicesPresent && indicesResolved.endBlock > indicesResolved.startBlock) {
        const std::size_t idxHeader =
            static_cast<std::size_t>(indicesResolved.startBlock * geo.blockSize);
        analyzeBTree(idxHeader, "indices", ctx);
    }

    // ---- Stage 8: attribute directory recursion + small_data -----------
    // (small_data is checked inside walkInodeRuns; here we build the attr
    // nesting graph and detect cycles.)
    analyzeAttributes(inodes, ctx);

    return report;
}

Report scanImage(const std::vector<std::uint8_t>& image) {
    return scanImage(image.data(), image.size());
}

} // namespace bfsdetect
