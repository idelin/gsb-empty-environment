#pragma once

#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cfb_test {

constexpr uint32_t kFreeSect = 0xFFFFFFFFu;
constexpr uint32_t kEndOfChain = 0xFFFFFFFEu;
constexpr uint32_t kFatSect = 0xFFFFFFFDu;
constexpr uint32_t kDifSect = 0xFFFFFFFCu;
constexpr uint32_t kNoStream = 0xFFFFFFFFu;

constexpr size_t kHeaderSize = 512;
constexpr size_t kDirEntrySize = 128;

struct Node {
    std::string name;
    std::vector<uint8_t> data;
    bool storage = false;
    bool orphan = false;
    std::vector<Node> children;

    static Node storageNode(std::string name, std::vector<Node> children = {}) {
        Node node;
        node.name = std::move(name);
        node.storage = true;
        node.children = std::move(children);
        return node;
    }

    static Node streamNode(std::string name, std::vector<uint8_t> data) {
        Node node;
        node.name = std::move(name);
        node.data = std::move(data);
        node.storage = false;
        return node;
    }

    static Node hiddenStreamNode(std::string name, std::vector<uint8_t> data) {
        Node node = streamNode(std::move(name), std::move(data));
        node.orphan = true;
        return node;
    }
};

inline std::vector<uint8_t> patternBytes(size_t length, uint8_t seed) {
    std::vector<uint8_t> out(length);
    for (size_t i = 0; i < length; ++i) {
        out[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i * 13u + (i >> 3)));
    }
    return out;
}

struct BuiltImage {
    std::vector<uint8_t> bytes;
    uint32_t sectorSize = 512;
    uint16_t majorVersion = 3;
    uint32_t nextSector = 0;
    uint32_t fatSector = 0;
    uint32_t miniFatSector = kNoStream;
    std::vector<uint32_t> directorySectors;
    std::map<std::string, int> indexByPath;
    std::map<std::string, uint32_t> startByPath;

    uint32_t allocSector() {
        uint32_t sid = nextSector++;
        size_t required = static_cast<size_t>(sid + 2u) * sectorSize;
        if (bytes.size() < required) {
            bytes.resize(required, 0);
        }
        return sid;
    }

    size_t sectorOffset(uint32_t sid) const {
        return static_cast<size_t>(sid + 1u) * sectorSize;
    }

    uint8_t* sectorData(uint32_t sid) {
        return bytes.data() + sectorOffset(sid);
    }

    const uint8_t* sectorData(uint32_t sid) const {
        return bytes.data() + sectorOffset(sid);
    }

    void write8(size_t offset, uint8_t value) {
        bytes[offset] = value;
    }

    void write16(size_t offset, uint16_t value) {
        bytes[offset] = static_cast<uint8_t>(value & 0xFFu);
        bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    }

    void write32(size_t offset, uint32_t value) {
        bytes[offset] = static_cast<uint8_t>(value & 0xFFu);
        bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    }

    void write64(size_t offset, uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            bytes[offset + i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    }

    uint16_t read16(size_t offset) const {
        return static_cast<uint16_t>(bytes[offset]) |
               static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1]) << 8);
    }

    uint32_t read32(size_t offset) const {
        return static_cast<uint32_t>(bytes[offset]) |
               (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<uint32_t>(bytes[offset + 3]) << 24);
    }

    size_t entryOffset(int index) const {
        uint32_t perSector = sectorSize / kDirEntrySize;
        uint32_t sector = directorySectors[static_cast<size_t>(index / perSector)];
        return sectorOffset(sector) +
               static_cast<size_t>(index % perSector) * kDirEntrySize;
    }

    void patchEntry8(int index, size_t fieldOffset, uint8_t value) {
        write8(entryOffset(index) + fieldOffset, value);
    }

    void patchEntry16(int index, size_t fieldOffset, uint16_t value) {
        write16(entryOffset(index) + fieldOffset, value);
    }

    void patchEntry32(int index, size_t fieldOffset, uint32_t value) {
        write32(entryOffset(index) + fieldOffset, value);
    }

    void patchEntry64(int index, size_t fieldOffset, uint64_t value) {
        write64(entryOffset(index) + fieldOffset, value);
    }

    void rewriteEntryName(int index, const std::string& utf8Name) {
        size_t base = entryOffset(index) + 0x00;
        std::memset(bytes.data() + base, 0, 64);
        size_t unit = 0;
        for (size_t i = 0; i < utf8Name.size(); ) {
            unsigned char c = static_cast<unsigned char>(utf8Name[i]);
            uint32_t cp = 0;
            size_t len = 1;
            if (c < 0x80) {
                cp = c;
            } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8Name.size()) {
                cp = c & 0x1Fu;
                cp = (cp << 6) | (static_cast<unsigned char>(utf8Name[i + 1]) & 0x3Fu);
                len = 2;
            } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8Name.size()) {
                cp = c & 0x0Fu;
                cp = (cp << 6) | (static_cast<unsigned char>(utf8Name[i + 1]) & 0x3Fu);
                cp = (cp << 6) | (static_cast<unsigned char>(utf8Name[i + 2]) & 0x3Fu);
                len = 3;
            } else {
                cp = '?';
            }
            if (cp < 0x10000 && unit < 31) {
                bytes[base + 2 * unit] = static_cast<uint8_t>(cp & 0xFFu);
                bytes[base + 2 * unit + 1] =
                    static_cast<uint8_t>((cp >> 8) & 0xFFu);
                ++unit;
            }
            i += len;
        }
        write16(entryOffset(index) + 0x40, static_cast<uint16_t>((unit + 1) * 2));
    }

    uint32_t fatEntry(uint32_t sid) const {
        return read32(sectorOffset(fatSector) + static_cast<size_t>(sid) * 4u);
    }

    void setFatEntry(uint32_t sid, uint32_t value) {
        write32(sectorOffset(fatSector) + static_cast<size_t>(sid) * 4u, value);
    }

    int indexOf(const std::string& path) const {
        auto it = indexByPath.find(path);
        return it == indexByPath.end() ? -1 : it->second;
    }

    uint32_t startOf(const std::string& path) const {
        auto it = startByPath.find(path);
        return it == startByPath.end() ? kNoStream : it->second;
    }
};

namespace detail {

struct PlannedEntry {
    const Node* node = nullptr;
    int index = -1;
    std::string path;
    bool root = false;
    bool orphan = false;
    uint32_t left = kNoStream;
    uint32_t right = kNoStream;
    uint32_t child = kNoStream;
    uint32_t start = kEndOfChain;
    uint64_t size = 0;
};

inline void encodeDirectoryEntry(uint8_t* out, const PlannedEntry& plan) {
    std::memset(out, 0, kDirEntrySize);
    const std::string& name = plan.root ? std::string("Root Storage")
                                       : plan.node->name;
    size_t unit = 0;
    for (size_t i = 0; i < name.size(); ) {
        unsigned char c = static_cast<unsigned char>(name[i]);
        uint32_t cp = c;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < name.size()) {
            cp = c & 0x1Fu;
            cp = (cp << 6) | (static_cast<unsigned char>(name[i + 1]) & 0x3Fu);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < name.size()) {
            cp = c & 0x0Fu;
            cp = (cp << 6) | (static_cast<unsigned char>(name[i + 1]) & 0x3Fu);
            cp = (cp << 6) | (static_cast<unsigned char>(name[i + 2]) & 0x3Fu);
            len = 3;
        }
        if (cp < 0x10000 && unit < 31) {
            out[2 * unit] = static_cast<uint8_t>(cp & 0xFFu);
            out[2 * unit + 1] = static_cast<uint8_t>((cp >> 8) & 0xFFu);
            ++unit;
        }
        i += len;
    }
    uint16_t nameLength = static_cast<uint16_t>((unit + 1) * 2);
    out[0x40] = static_cast<uint8_t>(nameLength & 0xFFu);
    out[0x41] = static_cast<uint8_t>((nameLength >> 8) & 0xFFu);
    out[0x42] = plan.root ? 0x05u : (plan.node->storage ? 0x01u : 0x02u);
    out[0x43] = 0x01u;
    auto put32 = [&](size_t off, uint32_t value) {
        out[off] = static_cast<uint8_t>(value & 0xFFu);
        out[off + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        out[off + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        out[off + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    };
    put32(0x44, plan.left);
    put32(0x48, plan.right);
    put32(0x4C, plan.child);
    put32(0x74, plan.start);
    for (int i = 0; i < 8; ++i) {
        out[0x78 + i] =
            static_cast<uint8_t>((plan.size >> (8 * i)) & 0xFFu);
    }
}

} // namespace detail

// Builds a structurally valid CFB image. `root.children` are the top-level
// entries; nodes flagged `orphan` are allocated and populated but excluded
// from the red-black tree (hidden entries).
inline BuiltImage buildCfbImage(const Node& root, int majorVersion = 3) {
    BuiltImage img;
    img.majorVersion = static_cast<uint16_t>(majorVersion);
    uint16_t shift = (majorVersion == 4) ? 12 : 9;
    img.sectorSize = static_cast<uint32_t>(1u << shift);
    const uint32_t fatEntries = img.sectorSize / 4;
    const uint32_t entriesPerDirSector = img.sectorSize / kDirEntrySize;

    img.bytes.assign(img.sectorSize, 0);

    img.fatSector = img.allocSector();
    std::vector<uint32_t> fat(fatEntries, kFreeSect);
    fat[img.fatSector] = kFatSect;

    std::vector<detail::PlannedEntry> plans;
    detail::PlannedEntry rootPlan;
    rootPlan.node = &root;
    rootPlan.index = 0;
    rootPlan.root = true;
    rootPlan.path = "/";
    rootPlan.start = kEndOfChain;
    plans.push_back(rootPlan);

    std::map<int, std::vector<int>> childrenByParent;
    int nextIndex = 1;

    std::function<void(const Node&, int, const std::string&)> planLinked =
        [&](const Node& node, int parentIndex, const std::string& parentPath) {
            std::string path = parentPath == "/" ? ("/" + node.name)
                                                 : (parentPath + "/" + node.name);
            detail::PlannedEntry plan;
            plan.node = &node;
            plan.index = nextIndex++;
            plan.path = path;
            plan.size = node.data.size();
            plans.push_back(plan);
            img.indexByPath[path] = plan.index;
            childrenByParent[parentIndex].push_back(plan.index);
            if (node.storage) {
                for (const Node& child : node.children) {
                    if (!child.orphan) {
                        planLinked(child, plan.index, path);
                    }
                }
            }
        };

    for (const Node& child : root.children) {
        if (!child.orphan) {
            planLinked(child, 0, "/");
        }
    }

    for (const Node& child : root.children) {
        if (!child.orphan) {
            continue;
        }
        detail::PlannedEntry plan;
        plan.node = &child;
        plan.index = nextIndex++;
        plan.orphan = true;
        plan.path = "/" + child.name;
        plan.size = child.data.size();
        plans.push_back(plan);
        img.indexByPath[plan.path] = plan.index;
    }

    const int totalEntries = static_cast<int>(plans.size());
    uint32_t dirSectorCount =
        (static_cast<uint32_t>(totalEntries) + entriesPerDirSector - 1) /
        entriesPerDirSector;
    for (uint32_t i = 0; i < dirSectorCount; ++i) {
        img.directorySectors.push_back(img.allocSector());
    }
    for (uint32_t i = 0; i < dirSectorCount; ++i) {
        fat[img.directorySectors[i]] =
            (i + 1 < dirSectorCount) ? img.directorySectors[i + 1]
                                     : kEndOfChain;
    }

    uint32_t miniUsed = 0;
    struct MiniAlloc {
        int entryIndex;
        uint32_t start;
        uint32_t count;
        const std::vector<uint8_t>* data;
    };
    std::vector<MiniAlloc> miniAllocs;
    for (detail::PlannedEntry& plan : plans) {
        if (plan.root || plan.node->storage) {
            continue;
        }
        const std::vector<uint8_t>& data = plan.node->data;
        if (data.empty() || data.size() >= 4096) {
            continue;
        }
        uint32_t count = static_cast<uint32_t>((data.size() + 63u) / 64u);
        uint32_t start = miniUsed;
        miniUsed += count;
        miniAllocs.push_back({plan.index, start, count, &data});
        plan.start = start;
        img.startByPath[plan.path] = start;
    }

    std::vector<uint8_t> miniContainer(static_cast<size_t>(miniUsed) * 64u, 0);
    for (const MiniAlloc& alloc : miniAllocs) {
        std::memcpy(miniContainer.data() + static_cast<size_t>(alloc.start) * 64u,
                    alloc.data->data(), alloc.data->size());
    }

    uint32_t rootMiniMainStart = kEndOfChain;
    if (!miniContainer.empty()) {
        uint32_t mainCount = static_cast<uint32_t>(
            (miniContainer.size() + img.sectorSize - 1) / img.sectorSize);
        std::vector<uint32_t> mainSids;
        for (uint32_t i = 0; i < mainCount; ++i) {
            mainSids.push_back(img.allocSector());
        }
        for (uint32_t i = 0; i < mainCount; ++i) {
            fat[mainSids[i]] =
                (i + 1 < mainCount) ? mainSids[i + 1] : kEndOfChain;
        }
        for (uint32_t i = 0; i < mainCount; ++i) {
            uint8_t* dst = img.sectorData(mainSids[i]);
            size_t offset = static_cast<size_t>(i) * img.sectorSize;
            size_t chunk = std::min<size_t>(img.sectorSize,
                                            miniContainer.size() - offset);
            std::memcpy(dst, miniContainer.data() + offset, chunk);
        }
        rootMiniMainStart = mainSids.front();
        plans[0].size = miniContainer.size();
        plans[0].start = rootMiniMainStart;
        img.startByPath["/"] = rootMiniMainStart;
    }

    uint32_t miniFatSector = kNoStream;
    if (miniUsed > 0) {
        miniFatSector = img.allocSector();
        img.miniFatSector = miniFatSector;
        fat[miniFatSector] = kEndOfChain;
        std::vector<uint32_t> miniFatTable(fatEntries, kFreeSect);
        for (const MiniAlloc& alloc : miniAllocs) {
            for (uint32_t k = 0; k < alloc.count; ++k) {
                uint32_t miniSid = alloc.start + k;
                miniFatTable[miniSid] =
                    (k + 1 < alloc.count) ? (alloc.start + k + 1u) : kEndOfChain;
            }
        }
        for (uint32_t i = 0; i < fatEntries; ++i) {
            img.write32(img.sectorOffset(miniFatSector) + 4u * i,
                        miniFatTable[i]);
        }
    }

    for (detail::PlannedEntry& plan : plans) {
        if (plan.root || plan.node->storage) {
            continue;
        }
        const std::vector<uint8_t>& data = plan.node->data;
        if (data.empty() || data.size() < 4096) {
            continue;
        }
        uint32_t sectorCount = static_cast<uint32_t>(
            (data.size() + img.sectorSize - 1) / img.sectorSize);
        std::vector<uint32_t> chain;
        for (uint32_t i = 0; i < sectorCount; ++i) {
            chain.push_back(img.allocSector());
        }
        for (uint32_t i = 0; i < sectorCount; ++i) {
            fat[chain[i]] =
                (i + 1 < sectorCount) ? chain[i + 1] : kEndOfChain;
        }
        for (uint32_t i = 0; i < sectorCount; ++i) {
            uint8_t* dst = img.sectorData(chain[i]);
            size_t offset = static_cast<size_t>(i) * img.sectorSize;
            size_t chunk = std::min<size_t>(img.sectorSize, data.size() - offset);
            std::memcpy(dst, data.data() + offset, chunk);
        }
        plan.start = chain.front();
        img.startByPath[plan.path] = chain.front();
    }

    for (const auto& [parentIndex, childIndices] : childrenByParent) {
        if (childIndices.empty()) {
            continue;
        }
        plans[static_cast<size_t>(parentIndex)].child = childIndices.front();
        for (size_t k = 0; k < childIndices.size(); ++k) {
            detail::PlannedEntry& child =
                plans[static_cast<size_t>(childIndices[k])];
            child.left = kNoStream;
            child.right = (k + 1 < childIndices.size())
                              ? childIndices[k + 1]
                              : kNoStream;
        }
    }

    assert(img.nextSector <= fatEntries &&
           "test image exceeds the single built FAT sector capacity");
    for (uint32_t i = 0; i < fatEntries; ++i) {
        img.write32(img.sectorOffset(img.fatSector) + 4u * i, fat[i]);
    }

    for (const detail::PlannedEntry& plan : plans) {
        uint8_t* entry = img.bytes.data() + img.entryOffset(plan.index);
        detail::encodeDirectoryEntry(entry, plan);
    }

    static const uint8_t kMagic[8] = {0xD0, 0xCF, 0x11, 0xE0,
                                      0xA1, 0xB1, 0x1A, 0xE1};
    std::memcpy(img.bytes.data(), kMagic, 8);
    img.write16(0x18, 0x003E);
    img.write16(0x1A, static_cast<uint16_t>(majorVersion));
    img.write16(0x1C, 0xFFFE);
    img.write16(0x1E, shift);
    img.write16(0x20, 6);
    img.write32(0x28, majorVersion == 3 ? 0u : dirSectorCount);
    img.write32(0x2C, 1);
    img.write32(0x30, img.directorySectors.front());
    img.write32(0x34, 0);
    img.write32(0x38, 4096);
    img.write32(0x3C, miniFatSector == kNoStream ? kEndOfChain : miniFatSector);
    img.write32(0x40, miniFatSector == kNoStream ? 0u : 1u);
    img.write32(0x44, kEndOfChain);
    img.write32(0x48, 0);
    for (uint32_t i = 0; i < 109; ++i) {
        img.write32(0x4C + 4u * i, kFreeSect);
    }
    img.write32(0x4C, img.fatSector);

    return img;
}

} // namespace cfb_test
