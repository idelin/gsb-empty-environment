#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace btrfs_guard {

struct Stripe {
    std::uint64_t devid = 0;
    std::uint64_t physical_offset = 0; // Offset inside the raw image device.
};

// One BTRFS_CHUNK_ITEM (or one entry of the superblock sys_chunk_array).
struct Chunk {
    std::uint64_t logical_start = 0; // btrfs_disk_key.offset
    std::uint64_t length = 0;        // btrfs_chunk.length
    std::uint64_t stripe_length = 0;  // btrfs_chunk.stripe_len
    std::uint64_t type_flags = 0;    // BTRFS_BLOCK_GROUP_* bits
    std::uint16_t num_stripes = 0;
    std::uint16_t sub_stripes = 0;
    std::vector<Stripe> stripes;
    bool from_sys_array = false;
};

struct MapError {
    std::string code;
    std::string message;
    std::uint64_t offset = 0;
};

enum class TranslateStatus {
    Ok,
    NotMapped,           // Address not covered by any chunk.
    UnsupportedGeometry, // Profile geometry cannot be mapped safely here.
};

// Safe logical-address -> physical-image-offset table.
//
// Insertion validates 64-bit overflow of logical_start+length, rejects
// overlapping distinct logical intervals, and proves every stripe's physical
// reachable range stays inside the image. The system chunk array and the chunk
// tree describe the same bootstrap chunk twice; identical re-definitions are
// accepted as duplicates.
class ChunkMap {
public:
    explicit ChunkMap(std::uint64_t image_size) : image_size_(image_size) {}

    // Validates and inserts the chunk. Returns false and fills error on a
    // policy violation. A byte-for-byte identical re-definition returns true
    // without adding a second entry.
    bool insert(const Chunk& chunk, MapError& error);

    // Translate a logical tree-block bytenr to the primary physical offset in
    // the image.
    TranslateStatus translate(std::uint64_t logical,
                                std::uint64_t& physical) const;

    std::size_t size() const { return chunks_.size(); }
    const std::vector<Chunk>& chunks() const { return chunks_; }

private:
    std::uint64_t image_size_;
    std::vector<Chunk> chunks_;
};

} // namespace btrfs_guard
