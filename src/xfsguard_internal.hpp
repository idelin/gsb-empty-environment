// SPDX-License-Identifier: MIT
//
// Internal shared state and phase declarations for the xfsguard detector.
// Not part of the public embedding API.

#pragma once

#include "xfsguard/crc32c.hpp"
#include "xfsguard/endian.hpp"
#include "xfsguard/extent.hpp"
#include "xfsguard/format.hpp"
#include "xfsguard/xfsguard.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace xfsguard {

struct InodeRef {
    uint32_t agno = 0;
    uint32_t agino = 0;
};

inline uint64_t inodeOwnerKey(const InodeRef& ref, uint8_t fork) {
    return (static_cast<uint64_t>(ref.agno) << 33) |
           (static_cast<uint64_t>(ref.agino) << 1) |
           static_cast<uint64_t>(fork & 1u);
}

std::string inodeLabel(const InodeRef& ref, uint8_t fork);

// One validated/collected physical extent belonging to a file fork.
struct CollectedExtent {
    InodeRef owner;
    uint8_t fork = 0; // 0=data, 1=attribute
    uint64_t logicalOff = 0;
    uint32_t agno = 0;
    uint32_t agbno = 0;
    uint32_t length = 0;
    bool physicalValid = false;
};

struct ScanContext {
    const uint8_t* data = nullptr;
    size_t size = 0;
    Options options;
    Report report;
    Geometry geo;
    bool geoValid = false;

    std::vector<CollectedExtent> extents;
    // Linear filesystem block keys (agno * agBlocks + agbno) occupied by
    // metadata: AG headers, btree blocks and inode chunk blocks.
    std::unordered_set<uint64_t> metadataBlocks;
    // Blocks already visited during tree walks (loop / resource protection).
    std::unordered_set<uint64_t> visitedBlocks;

    size_t btreeBlocksVisited = 0;
    size_t inodesParsed = 0;
    size_t extentRecords = 0;
    size_t inobtRecords = 0;

    void addIssue(IssueCode code, Severity severity, std::string message,
                  uint64_t offset = UINT64_MAX,
                  uint32_t agno = UINT32_MAX,
                  uint32_t agbno = UINT32_MAX,
                  uint64_t ino = UINT64_MAX);

    void addMetadataBlock(uint32_t agno, uint32_t agbno);

    bool blockAvailable(uint64_t byteOffset) const {
        return byteOffset <= size &&
               static_cast<size_t>(geo.blockSize) <= size - byteOffset;
    }
};

// Phase 1: parse and validate the primary superblock; fills ctx.geo.
bool parseSuperblock(ScanContext& ctx);

// Phase 2: validate every AGF/AGI header and walk INOBT trees to discover
// and parse all allocated inodes (which in turn walk BMAP trees).
void scanAllocationGroups(ScanContext& ctx);

// Parse one inode slot (agino is the AG-relative inode index).
void scanInodeSlot(ScanContext& ctx, uint32_t agno, uint32_t agino);

// Phase 3: global physical block conflict / metadata overlap scan.
void runConflictScan(ScanContext& ctx);

// ---------------------------------------------------------------------------
// B+tree handling
// ---------------------------------------------------------------------------

enum class BtreeKind {
    Inobt,    // short header, IABT/IAB3 magics, AG-relative u32 pointers
    AllocBno, // short header, ABTB/AB3B magics (AGF by-block free tree)
    AllocCnt, // short header, ABTC/AB3C magics (AGF by-count free tree)
    Bmap      // long header, BMAP/BMA3 magics, filesystem-wide u64 pointers
};

struct BtreeHeader {
    uint32_t magic = 0;
    uint16_t level = 0;
    uint16_t numrecs = 0;
    uint64_t leftSib = 0;  // linear address in the tree's address space
    uint64_t rightSib = 0;
    bool longHeader = false;
    bool crcMagic = false;
    size_t headerLen = 0;
    size_t crcOffset = 0;
    uint64_t absOffset = 0; // image byte offset of the block start
    uint32_t agno = 0;
    uint32_t agbno = 0;
    uint64_t linearAddr = 0; // agbno (short) or fsb (long)
};

// Read and validate a btree block header.  For BtreeKind::Inobt, `addr` is
// an AG-relative block number and `agnoHint` selects the AG.  For BtreeKind
//::Bmap, `addr` is a linear filesystem block number.  Emits issues on
// magic/CRC/truncation failures and returns false when the block cannot be
// interpreted.
bool readBtreeHeader(ScanContext& ctx, BtreeKind kind, uint32_t agnoHint,
                     uint64_t addr, BtreeHeader& header);

// Verify sibling back-links and detect cycles in the right-sibling chain.
void checkSiblingChain(ScanContext& ctx, BtreeKind kind,
                       const BtreeHeader& header);

// Walk an INOBT tree rooted at an AG-relative block, collecting leaf
// inobt records and parsing every referenced inode.  storedLevel is the
// AGI agi_level field used for the root height cross-check (0 = skip).
void walkInobtTree(ScanContext& ctx, uint32_t agno, uint32_t rootAgbno,
                   uint32_t storedLevel);

// Walk a BMAP tree block reached from an inode fork.  `fsb` is the linear
// filesystem block of the block; `expectedLevel` is the parent level - 1.
void walkBmapBlock(ScanContext& ctx, const InodeRef& owner, uint8_t fork,
                   uint64_t fsb, uint16_t expectedLevel);

// Validate a contiguous array of 16-byte packed extent records and collect
// their physical ranges.  `availableBytes` bounds the array inside the
// containing inode slot or btree block.
void validateExtentArray(ScanContext& ctx, const InodeRef& owner,
                         uint8_t fork, const uint8_t* records,
                         size_t count, size_t availableBytes);

} // namespace xfsguard
