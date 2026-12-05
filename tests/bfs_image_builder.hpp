// bfs_image_builder.hpp - Builds the canonical "valid micro BFS image" and a
// family of single-defect malicious images used by the test suite and the
// bfs_fixtures tool. Layout offsets come from src/bfs_format.hpp so the
// generator and the detector never drift apart.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bfsfixture {

using Image = std::vector<std::uint8_t>;

// The known-good tiny image: 512-byte blocks, 32 blocks/AG, 8 AGs
// (256 blocks = 128 KiB), 512-byte inodes. It exercises all 12 direct runs,
// a single-indirect table, a two-level double-indirect tree, a root directory
// B+Tree with internal/leaf/overflow nodes and sibling links, an indices
// B+Tree, a DAG of nested attribute directories and inline small_data.
Image buildValid();

// Required attack fixtures (each is a minimal mutation of buildValid()).
Image makeSuperblockOverflow();        // num_ags * (1<<ag_shift) wraps u64
Image makeSuperblockExceedsImage();   // num_blocks*block_size > buffer length
Image makeDoubleIndirectOverlap();    // double-indirect data run aliases a direct run (intra-file)
Image makeDoubleIndirectCrossFile();  // double-indirect data run aliases another inode's direct run
Image makeBTreeCycle();               // leaf left pointer crosses back to root
Image makeBTreeSelfLoop();            // root right pointer references itself
Image makeBTreeKeyOverflow();         // all_key_length pushes sum past node_size
Image makeBTreeUnaligned();           // root_node_ptr not aligned to node_size
Image makeBTreeDepthExceeded();       // declared max_levels below real depth
Image makeAttrCycle();                // nested attribute directory ring
Image makeAttrSelfLoop();             // inode attributes run points at its own block
Image makeSmallDataOverflow();        // name_size+data_size escapes inode_size
Image makeRunLengthZero();            // active run with len == 0
Image makeRunInvadesMetadata();       // data run aliases the superblock window
Image makeStreamSizeTooLarge();       // data_stream.size exceeds mapped bytes
Image makeSuperblockMagic();          // corrupted magic1
Image makeInvalidBlockSize();         // block_size not a power of two

// Write every fixture (valid + malicious) into dir as *.bfs files. Returns the
// number of files written; creates dir if needed.
int writeFixtures(const std::string& dir);

// Stable file names for the fixture set.
const char* validFileName();

} // namespace bfsfixture
