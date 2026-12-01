#include "tree_walker.hpp"

#include "btrfs_format.hpp"
#include "byte_codec.hpp"
#include "checksums.hpp"
#include "codes.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace btrfs_guard {

namespace {

using namespace btrfs_guard::fmt;

void addFinding(Report& report, const char* code, const char* stage,
                std::string message, std::uint64_t offset = 0) {
    report.findings.push_back(
        Finding{code, stage, std::move(message), offset});
}

struct ItemInfo {
    std::uint64_t objectid = 0;
    std::uint8_t type = 0;
    std::uint64_t key_offset = 0;
    std::uint32_t data_offset = 0;
    std::uint32_t data_size = 0;
};

struct ChildPtr {
    std::uint64_t logical = 0;
    std::uint8_t expected_level = 0;
};

struct Frame {
    std::uint64_t logical = 0;
    std::vector<ChildPtr> children;
    std::size_t next_child = 0;
};

Frame loadFrame(std::uint64_t logical, std::uint8_t expected_level,
                WalkConfig& cfg) {
    Frame frame;
    frame.logical = logical;
    cfg.stats.nodes_visited += 1;

    std::uint64_t physical = 0;
    const TranslateStatus translate_status = cfg.map.translate(logical,
                                                                  physical);
    if (translate_status == TranslateStatus::NotMapped) {
        addFinding(cfg.report, codes::kTreePtrUnmapped, "tree",
                   "tree block bytenr " + std::to_string(logical) +
                       " is not covered by any chunk mapping",
                   logical);
        return frame;
    }
    if (translate_status == TranslateStatus::UnsupportedGeometry) {
        addFinding(cfg.report, codes::kTreeUnsupportedMapping, "tree",
                   "chunk geometry covering bytenr " +
                       std::to_string(logical) + " cannot be mapped safely",
                   logical);
        return frame;
    }

    const std::uint64_t node_size64 =
        static_cast<std::uint64_t>(cfg.nodesize);
    if (physical > cfg.image.size() ||
        node_size64 > cfg.image.size() - physical) {
        addFinding(cfg.report, codes::kNodeReadOob, "tree",
                   "node logical " + std::to_string(logical) +
                       " maps to physical " + std::to_string(physical) +
                       " and a " + std::to_string(cfg.nodesize) +
                       "-byte node exceeds image size " +
                       std::to_string(cfg.image.size()),
                   physical);
        return frame;
    }

    std::vector<std::uint8_t> node(cfg.nodesize);
    if (!cfg.image.readAt(physical, node.data(), node.size())) {
        addFinding(cfg.report, codes::kNodeIo, "tree",
                   "short read while loading node at physical " +
                       std::to_string(physical),
                   physical);
        return frame;
    }

    const codec::ByteSpan header(node.data(), node.size());
    std::uint64_t bytenr = 0;
    std::uint32_t nritems = 0;
    std::uint8_t level = 0;
    if (!header.le64(kHeaderBytenr, bytenr) ||
        !header.le32(kHeaderNritems, nritems) ||
        !header.u8(kHeaderLevel, level)) {
        addFinding(cfg.report, codes::kNodeHeaderTruncated, "tree",
                   "node header at logical " + std::to_string(logical) +
                       " is truncated",
                   logical);
        return frame;
    }

    if (std::memcmp(node.data() + kHeaderFsUuid, cfg.fs_uuid, 16) != 0) {
        addFinding(cfg.report, codes::kNodeFsid, "tree",
                   "node fs_uuid does not match the superblock fs_uuid",
                   logical);
    }
    if (bytenr != logical) {
        addFinding(cfg.report, codes::kNodeBytenr, "tree",
                   "header bytenr " + std::to_string(bytenr) +
                       " does not match pointer target " +
                       std::to_string(logical),
                   bytenr);
    }
    if (level > kMaxAcceptedLevel) {
        addFinding(cfg.report, codes::kNodeLevel, "tree",
                   "node level " + std::to_string(static_cast<unsigned>(level)) +
                       " violates level < 8",
                   logical);
    }
    if (expected_level != 0xFFU && level != expected_level) {
        addFinding(cfg.report, codes::kNodeLevelSequence, "tree",
                   "node level " +
                       std::to_string(static_cast<unsigned>(level)) +
                       " does not match expected level " +
                       std::to_string(static_cast<unsigned>(expected_level)),
                   logical);
    }
    cfg.stats.highest_level =
        std::max(cfg.stats.highest_level, static_cast<unsigned>(level));

    std::uint8_t digest[kCsumSize] = {};
    checksum::computeDigest(cfg.csum_type, node.data() + kCsumSize,
                            node.size() - kCsumSize, digest);
    if (!checksum::constantTimeEqual(digest, node.data() + kHeaderCsum,
                                     kCsumSize)) {
        addFinding(cfg.report, codes::kNodeCsum, "tree",
                   "tree node checksum mismatch at logical bytenr " +
                       std::to_string(logical),
                   logical);
    }

    const std::size_t entry_size =
        (level == 0U) ? kItemSize : kKeyPtrSize;
    const std::size_t max_entries =
        (node.size() - kHeaderSize) / entry_size;
    if (static_cast<std::uint64_t>(nritems) >
        static_cast<std::uint64_t>(max_entries)) {
        addFinding(cfg.report, codes::kNodeNritemsCapacity, "tree",
                   "nritems " + std::to_string(nritems) +
                       " exceeds node capacity " +
                       std::to_string(max_entries) + " for nodesize " +
                       std::to_string(cfg.nodesize),
                   logical);
        return frame;
    }
    const std::size_t array_end =
        kHeaderSize + static_cast<std::size_t>(nritems) * entry_size;
    if (array_end > node.size()) {
        addFinding(cfg.report, codes::kNodeNritemsCapacity, "tree",
                   "item/key-pointer array overruns node at logical " +
                       std::to_string(logical),
                   logical);
        return frame;
    }

    if (level == 0U) {
        cfg.stats.leaf_nodes += 1;

        std::vector<ItemInfo> items;
        items.reserve(static_cast<std::size_t>(nritems));
        for (std::uint32_t i = 0; i < nritems; ++i) {
            const std::size_t header_offset =
                kHeaderSize + static_cast<std::size_t>(i) * kItemSize;
            codec::ByteSpan item_header(node.data() + header_offset,
                                        kItemSize);
            ItemInfo info;
            if (!item_header.le64(kKeyObjectid, info.objectid) ||
                !item_header.u8(kKeyType, info.type) ||
                !item_header.le64(kKeyOffset, info.key_offset) ||
                !item_header.le32(kItemDataOffset, info.data_offset) ||
                !item_header.le32(kItemDataSize, info.data_size)) {
                addFinding(cfg.report, codes::kNodeHeaderTruncated, "tree",
                           "leaf item header " + std::to_string(i) +
                               " is unreadable",
                           logical);
                continue;
            }
            cfg.stats.leaf_items_checked += 1;
            items.push_back(info);
        }

        struct Region {
            std::uint64_t start;
            std::uint64_t end;
            std::uint32_t index;
        };
        std::vector<Region> regions;
        regions.reserve(items.size());

        for (std::uint32_t i = 0; i < items.size(); ++i) {
            const ItemInfo& item = items[static_cast<std::size_t>(i)];
            if (item.data_size == 0U) {
                continue;
            }
            const std::uint64_t start =
                static_cast<std::uint64_t>(item.data_offset);
            const std::uint64_t end =
                start + static_cast<std::uint64_t>(item.data_size);
            if (end > static_cast<std::uint64_t>(node.size())) {
                addFinding(cfg.report, codes::kLeafItemOob, "tree",
                           "leaf item " + std::to_string(i) + " data [" +
                               std::to_string(start) + "," +
                               std::to_string(end) +
                               ") escapes node of size " +
                               std::to_string(node.size()),
                           item.data_offset);
            }
            if (start < static_cast<std::uint64_t>(array_end)) {
                addFinding(cfg.report, codes::kLeafItemHeaderOverlap, "tree",
                           "leaf item " + std::to_string(i) +
                               " data offset " + std::to_string(start) +
                               " intrudes into the item header array ending " +
                               std::to_string(array_end),
                           item.data_offset);
            }
            regions.push_back(Region{start, end, i});
        }

        std::sort(regions.begin(), regions.end(),
                  [](const Region& a, const Region& b) {
                      return a.start < b.start;
                  });
        for (std::size_t i = 1; i < regions.size(); ++i) {
            if (regions[i - 1].end > regions[i].start) {
                addFinding(cfg.report, codes::kLeafItemOverlap, "tree",
                           "leaf item data regions overlap: item " +
                               std::to_string(regions[i - 1].index) +
                               " ends at " +
                               std::to_string(regions[i - 1].end) +
                               " while item " +
                               std::to_string(regions[i].index) +
                               " starts at " +
                               std::to_string(regions[i].start),
                           regions[i].start);
            }
        }

        if (cfg.extract_chunks) {
            for (std::uint32_t i = 0; i < items.size(); ++i) {
                const ItemInfo& item = items[static_cast<std::size_t>(i)];
                if (item.type != kKeyTypeChunkItem) {
                    continue;
                }
                cfg.stats.chunk_items_loaded += 1;

                codec::ByteSpan data;
                if (!header.span(static_cast<std::size_t>(item.data_offset),
                                 static_cast<std::size_t>(item.data_size),
                                 data)) {
                    addFinding(cfg.report, codes::kChunkMalformed,
                               "chunk-map",
                               "chunk item " + std::to_string(i) +
                                   " data region is outside its leaf node",
                               item.key_offset);
                    continue;
                }
                if (data.size() < kChunkFixedSize) {
                    addFinding(cfg.report, codes::kChunkMalformed,
                               "chunk-map",
                               "chunk item " + std::to_string(i) +
                                   " is shorter than btrfs_chunk fixed part",
                               item.key_offset);
                    continue;
                }

                Chunk chunk;
                chunk.logical_start = item.key_offset;
                if (!data.le64(kChunkLength, chunk.length) ||
                    !data.le64(kChunkStripeLen, chunk.stripe_length) ||
                    !data.le64(kChunkType, chunk.type_flags) ||
                    !data.le16(kChunkNumStripes, chunk.num_stripes) ||
                    !data.le16(kChunkSubStripes, chunk.sub_stripes)) {
                    addFinding(cfg.report, codes::kChunkMalformed,
                               "chunk-map",
                               "chunk item " + std::to_string(i) +
                                   " fixed fields are unreadable",
                               item.key_offset);
                    continue;
                }

                const std::size_t stripe_bytes =
                    static_cast<std::size_t>(chunk.num_stripes) * kStripeSize;
                if (kChunkFixedSize + stripe_bytes > data.size()) {
                    addFinding(cfg.report, codes::kChunkMalformed,
                               "chunk-map",
                               "chunk item " + std::to_string(i) +
                                   " stripe array overruns item data",
                               item.key_offset);
                    continue;
                }

                chunk.stripes.resize(
                    static_cast<std::size_t>(chunk.num_stripes));
                bool stripes_readable = true;
                for (std::uint16_t s = 0; s < chunk.num_stripes; ++s) {
                    const std::size_t stripe_offset =
                        kChunkFixedSize +
                        static_cast<std::size_t>(s) * kStripeSize;
                    if (!data.le64(stripe_offset + kStripeDevid,
                                   chunk.stripes[static_cast<std::size_t>(s)]
                                       .devid) ||
                        !data.le64(stripe_offset + kStripePhysicalOffset,
                                   chunk.stripes[static_cast<std::size_t>(s)]
                                       .physical_offset)) {
                        stripes_readable = false;
                        break;
                    }
                }
                if (!stripes_readable) {
                    addFinding(cfg.report, codes::kChunkMalformed,
                               "chunk-map",
                               "chunk item " + std::to_string(i) +
                                   " stripe entries are unreadable",
                               item.key_offset);
                    continue;
                }

                MapError map_error;
                if (!cfg.map.insert(chunk, map_error)) {
                    addFinding(cfg.report, map_error.code.c_str(),
                               "chunk-map", map_error.message,
                               map_error.offset);
                }
            }
        }
    } else {
        cfg.stats.internal_nodes += 1;
        for (std::uint32_t i = 0; i < nritems; ++i) {
            const std::size_t pointer_offset =
                kHeaderSize + static_cast<std::size_t>(i) * kKeyPtrSize;
            std::uint64_t blockptr = 0;
            if (!header.le64(pointer_offset + kKeyPtrBlockptr, blockptr)) {
                addFinding(cfg.report, codes::kNodeHeaderTruncated, "tree",
                           "key pointer " + std::to_string(i) +
                               " is unreadable",
                           logical);
                continue;
            }
            cfg.stats.key_pointers_checked += 1;
            const std::uint8_t child_level =
                (level >= 1U)
                    ? static_cast<std::uint8_t>(level - 1U)
                    : static_cast<std::uint8_t>(0);
            frame.children.push_back(ChildPtr{blockptr, child_level});
        }
    }

    return frame;
}

} // namespace

void walkTree(std::uint64_t root_bytenr,
              std::uint8_t expected_root_level, WalkConfig& config) {
    Frame root_frame = loadFrame(root_bytenr, expected_root_level, config);
    config.color[root_bytenr] = 1;

    std::vector<Frame> stack;
    stack.reserve(16);
    stack.push_back(std::move(root_frame));

    while (!stack.empty()) {
        Frame& current = stack.back();
        if (current.next_child >= current.children.size()) {
            config.color[current.logical] = 2;
            stack.pop_back();
            continue;
        }

        const ChildPtr child = current.children[current.next_child];
        current.next_child += 1;

        const auto color_it = config.color.find(child.logical);
        if (color_it != config.color.end()) {
            if (color_it->second == 1U) {
                addFinding(config.report, codes::kTreeCycle, "tree",
                           "tree pointer forms a parent-child cycle at "
                           "bytenr " +
                               std::to_string(child.logical),
                           child.logical);
            } else {
                addFinding(config.report, codes::kTreeSharedBlock, "tree",
                           "tree block bytenr " +
                               std::to_string(child.logical) +
                               " is referenced by more than one parent",
                           child.logical);
            }
            continue;
        }

        if (stack.size() >= kMaxWalkDepth) {
            addFinding(config.report, codes::kTreeDepthLimit, "tree",
                       "tree walk exceeded depth limit near bytenr " +
                           std::to_string(child.logical),
                       child.logical);
            continue;
        }

        config.color[child.logical] = 1;
        Frame child_frame = loadFrame(child.logical, child.expected_level,
                                       config);
        stack.push_back(std::move(child_frame));
    }
}

} // namespace btrfs_guard
