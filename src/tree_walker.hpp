#pragma once

#include <cstdint>
#include <unordered_map>

#include "btrfs_guard/btrfs_guard.hpp"
#include "chunk_map.hpp"
#include "image_source.hpp"

namespace btrfs_guard {

struct WalkConfig {
    const ImageSource& image;
    const std::uint8_t* fs_uuid; // 16-byte filesystem UUID from superblock
    std::uint32_t nodesize;
    std::uint16_t csum_type;
    ChunkMap& map;
    Report& report;
    Stats& stats;
    // Shared DFS color map: 1 = node on the active DFS path, 2 = fully done.
    std::unordered_map<std::uint64_t, std::uint8_t>& color;
    // True while walking the chunk tree (extracts BTRFS_CHUNK_ITEM entries).
    bool extract_chunks = false;
};

// Walks one B-Tree starting at root_bytenr. Every reachable node is read
// through the chunk map, fully validated, and (for leaves) every item range
// is checked. Cycles and shared child blocks are recorded as findings and
// never cause unbounded recursion.
void walkTree(std::uint64_t root_bytenr, std::uint8_t expected_root_level,
              WalkConfig& config);

} // namespace btrfs_guard
