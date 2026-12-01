// SPDX-License-Identifier: MIT
//
// btrfs_guard: embeddable, zero-dependency C++17 safety verifier for
// untrusted read-only Btrfs raw disk images.
//
// The library parses the on-disk Btrfs format directly from a byte stream
// and rejects images that could make a host kernel perform out-of-bounds
// reads, unbounded recursion, or out-of-range chunk physical accesses.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace btrfs_guard {

// On-disk checksum algorithm ids (btrfs_disk_format.h). Only CRC32C and
// SHA-256 are implemented by this library; other ids are fail-closed.
enum class ChecksumAlgorithm : std::uint16_t {
    Crc32c = 0,
    XxHash64 = 1,
    Sha256 = 2,
    Blake2b = 3,
};

struct Finding {
    std::string code;        // Stable machine-readable rule id, e.g. "LEAF_ITEM_OVERLAP".
    std::string stage;       // Pipeline stage: "image", "superblock", "chunk-map", "tree".
    std::string message;      // Human-readable description.
    std::uint64_t offset = 0; // Relevant image / logical offset when available.

    std::string toText() const;
};

struct Stats {
    std::uint64_t image_bytes = 0;
    std::uint32_t sectorsize = 0;
    std::uint32_t nodesize = 0;
    std::uint16_t csum_type = 0;
    std::uint32_t sys_chunk_array_size = 0;
    std::size_t sys_chunk_entries = 0;
    std::size_t chunk_items_loaded = 0;
    std::size_t chunk_mappings = 0;
    std::size_t nodes_visited = 0;
    std::size_t leaf_nodes = 0;
    std::size_t internal_nodes = 0;
    std::size_t leaf_items_checked = 0;
    std::size_t key_pointers_checked = 0;
    unsigned highest_level = 0;
};

struct Report {
    // True only when every mandatory check passed and no Finding was recorded.
    bool accepted = false;
    std::vector<Finding> findings;
    Stats stats;

    bool ok() const noexcept { return accepted; }

    std::string renderText(const std::string& image_path = {}) const;
    // When image_path is non-empty it is embedded as the "image" field.
    std::string renderJson(const std::string& image_path = {}) const;
};

// Verify a raw image already resident in memory. The buffer must remain valid
// for the duration of the call. This entry point never performs I/O.
Report verifyBuffer(const std::uint8_t* data, std::size_t size);

// Verify a raw image file by path. Throws std::runtime_error if the file
// cannot be opened or read; malformed images are returned as rejected Reports.
Report verifyFile(const std::string& path);

// Convenience wrapper for a mount approver: returns true iff the image is
// accepted. When reason is non-null it receives the first finding text.
bool approveFile(const std::string& path, std::string* reason = nullptr);

} // namespace btrfs_guard
