// bfs_detect.hpp - Embeddable static BFS (Haiku/BeOS Be File System)
// vulnerability detection gateway API.
//
// The library is pure C++17 with no external dependencies. Feed it a complete
// disk image byte buffer; `scanImage` performs all structural and invariant
// checks and returns a structured `Report`. A gateway should reject the image
// whenever `Report::clean()` is false (every emitted finding is a blocking
// malformed-structure / attack indicator).
#pragma once
#ifndef BFSDETECT_BFS_DETECT_HPP
#define BFSDETECT_BFS_DETECT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bfsdetect {

// Stable classification codes. The numeric values are part of the API and
// must not be renumbered; `codeName()` returns stable machine-readable tokens.
enum class Code : int {
    None = 0,
    InputTooShort,            // Buffer cannot even contain the superblock.
    SuperblockMagic,          // One of the three superblock magics mismatch.
    InvalidBlockSize,         // block_size/block_shift geometry invalid.
    InvalidInodeSize,         // inode_size too small for the parsed inode.
    GeometryOverflow,         // 64-bit wrap or geometry span exceeds image.
    GeometryInconsistent,     // AG/block geometry fields disagree.
    InodeMagic,               // Inode magic mismatch at a referenced inode.
    InodeTruncated,           // Inode structure runs past the image end.
    RunLengthZero,            // Active block_run has len == 0.
    RunAgOutOfRange,          // allocation_group >= num_ags.
    RunAgExtentOverflow,      // start + len exceeds blocks_per_ag.
    RunGlobalOutOfRange,      // Global block interval exceeds num_blocks/image.
    RunInvadesMetadata,       // Run touches superblock/bitmap/log region.
    RunOverlap,               // Physical block intervals overlap (intra/inter-file).
    StreamSizeTooLarge,       // data_stream.size exceeds mapped data bytes.
    BTreeMagic,               // bplustree_header magic mismatch.
    BTreeHeaderInvalid,       // node_size / level fields unusable.
    BTreeNodeUnaligned,        // Node pointer not aligned to node_size.
    BTreeNodeOutOfImage,      // Node window runs past the image end.
    BTreeKeyArrayOverflow,     // key length + key-offset/value tables exceed node.
    BTreeCycle,               // Pointer graph contains a self/cross-level cycle.
    BTreeDepthExceeded,        // Downward path deeper than max_number_of_levels.
    AttrCycle,                // Attribute directory self-reference / nesting cycle.
    SmallDataOverflow,        // Inline small_data entry escapes inode_size.
    TruncatedStructure        // A table/structure read was truncated.
};

// Which structural path produced a run-related finding.
enum class RunPath : int {
    Unknown = 0,
    RootDir,
    Indices,
    Direct,
    IndirectTable,
    IndirectData,
    DoubleTop,
    DoubleL1,
    DoubleData,
    AttrDir
};

struct Finding {
    Code code = Code::None;
    std::string codeName;      // Stable token, e.g. "RUN_OVERLAP".
    std::string message;       // Human-readable diagnostics (English).
    std::uint64_t offset = 0;  // Most relevant image byte offset.
    std::uint64_t block = 0;   // Most relevant global physical block.
    std::uint32_t inode = 0;   // Owning inode number (0 for superblock-level).
    RunPath path = RunPath::Unknown;
    std::uint32_t inodeOther = 0; // Counterpart owner for overlap findings.
    RunPath pathOther = RunPath::Unknown;
    int depth = 0;             // B+Tree / attribute traversal depth.
};

struct Report {
    std::vector<Finding> findings;

    // True when no blocking defect was detected (zero false-positive gate).
    bool clean() const noexcept { return findings.empty(); }

    bool has(Code code) const;
    std::size_t count(Code code) const;

    // Multi-line human-readable report used by the CLI.
    std::string text() const;
};

// Stable machine-readable name for a classification code.
const char* codeName(Code code) noexcept;
const char* runPathName(RunPath path) noexcept;

// Scan a complete image buffer. Never dereferences outside [data, data+size)
// and never performs unchecked integer arithmetic. Malformed images produce
// findings rather than crashes.
Report scanImage(const std::uint8_t* data, std::size_t size);

// Convenience overload for a byte vector.
Report scanImage(const std::vector<std::uint8_t>& image);

} // namespace bfsdetect

#endif // BFSDETECT_BFS_DETECT_HPP
