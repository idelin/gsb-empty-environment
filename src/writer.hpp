// ISO 9660 + Rock Ridge image writer used for round-trip tests.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"

namespace isorr {

struct WNode {
    WNode() = default;
    WNode(const WNode&) = delete;
    WNode& operator=(const WNode&) = delete;
    std::string name;
    NodeType type = NodeType::File;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    std::vector<uint8_t> content;
    std::string symlinkTarget;

    WNode* parent = nullptr;
    std::vector<std::unique_ptr<WNode>> children;
    std::vector<WNode*> placeholderChildren;
    std::vector<WNode*> movedLinks;
    bool isRoot = false;
    bool isMovedRoot = false;
    bool relocated = false;

    uint32_t dataLba = 0;
    uint32_t dataBytes = 0;
    uint32_t dirBlocks = 0;
    uint16_t pathId = 0;
    uint16_t parentPathId = 1;
    std::vector<Extent> fileExtents;

    // For relocated roots: placeholder's logical parent info.
    WNode* logicalParent = nullptr;
};

struct CeArea {
    uint32_t lba = 0;
    std::vector<uint8_t> payload;  // Entries without ST.
};

class ImageWriter {
public:
    ImageWriter(const WriteNode& input, const WriteOptions& options);

    bool build(MemoryImage& image, WriteStats& stats, std::string& err);

private:
    std::unique_ptr<WNode> buildTree(const WriteNode& input, std::string& err,
                                     bool isRoot = false);
    bool validateNode(const WNode& node, std::string& err) const;
    void markRelocation(WNode& node, bool atRoot);
    void computePathIds(WNode& node, uint16_t& counter);
    std::string isoName(const WNode& node) const;
    void buildSuspEntries(const WNode& node,
                          std::vector<std::vector<uint8_t>>& out,
                          bool placeholder = false,
                          bool inMovedArea = false) const;
    std::vector<uint8_t> buildEntryBytes(
        const WNode& node, const std::string& fileId,
        const std::vector<std::vector<uint8_t>>* susp,
        std::vector<CeArea>& cePool, size_t& firstCeIdx) const;
    std::vector<uint8_t> makeRecord(
        const WNode& node, const std::string& fileId, uint8_t flags,
        uint32_t lba, uint32_t bytes,
        const std::vector<std::vector<uint8_t>>* susp,
        std::vector<CeArea>& cePool, size_t& firstCeIdx) const;
    void packSusp(const std::vector<std::vector<uint8_t>>& entries,
                  uint8_t capacity, bool inRecord,
                  std::vector<uint8_t>& head,
                  std::vector<std::vector<uint8_t>>& rest,
                  std::vector<CeArea>& cePool, size_t& firstCeIdx) const;
    void serializeDirectory(WNode& node, std::vector<CeArea>& cePool,
                            std::vector<std::vector<uint8_t>>& sectors,
                            WriteStats& stats);
    void serializePathTable(WNode& node, bool littleEndian,
                            std::vector<uint8_t>& out) const;
    void serializePvd(MemoryImage& image, uint32_t volumeBlocks,
                      uint32_t rootLba, uint32_t rootBytes,
                      uint32_t ptLLba, uint32_t ptMLba, uint32_t ptSize);

    const WriteNode& input_;
    const WriteOptions& opts_;
    mutable std::map<std::string, int> isoNameCounts_;
};

}  // namespace isorr
