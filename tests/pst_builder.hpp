// Synthetic PST NDB image builder for unit tests.  It emits the exact
// binary contract implemented by pst::ndb::Engine (see src/ndb_format.hpp)
// and hands back every structural offset so tests can surgically mutate
// keys, levels, BREFs, trailers and indirect-block arrays.

#pragma once

#include "ndb_format.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace psttest {

using pst::ndb::detail::Bref;
using pst::ndb::detail::Profile;
using pst::ndb::detail::kBlockAlign;
using pst::ndb::detail::kHeaderSize;
using pst::ndb::detail::kPageSize;
using pst::ndb::detail::kRootBbtBrefOffset;
using pst::ndb::detail::kRootNbtBrefOffset;
using pst::ndb::detail::kVersionAnsi;
using pst::ndb::detail::kVersionUnicode;
using pst::ndb::detail::readU16;
using pst::ndb::detail::writeId;
using pst::ndb::detail::writeU16;
using pst::ndb::detail::writeU32;

struct BlockHandle {
    std::uint64_t bid = 0;
    std::uint64_t off = 0;
    std::uint64_t extent = 0;
    std::uint16_t cb = 0;
    std::uint64_t dataTotal = 0;  // lcbTotal reported by an XBLOCK root
};

struct PageInfo {
    std::uint64_t off = 0;
    std::uint64_t bid = 0;
    unsigned level = 0;
    unsigned kind = 0;  // 0 = BBT, 1 = NBT
    unsigned cent = 0;
    unsigned cbEnt = 0;
};

struct NbtNode {
    std::uint32_t nid = 0;
    BlockHandle block;
};

struct BuiltImage {
    std::vector<std::uint8_t> bytes;
    Profile profile;
    std::uint64_t bbtRootOff = 0;
    std::uint64_t bbtRootBid = 0;
    std::uint64_t nbtRootOff = 0;
    std::uint64_t nbtRootBid = 0;
    std::vector<PageInfo> pages;
    std::unordered_map<std::uint64_t, BlockHandle> blocks;

    std::uint8_t* at(std::uint64_t offset) { return bytes.data() + offset; }
    const std::uint8_t* at(std::uint64_t offset) const {
        return bytes.data() + offset;
    }
    void setU16(std::uint64_t offset, std::uint16_t value) {
        writeU16(bytes.data() + offset, value);
    }
    void setU32(std::uint64_t offset, std::uint32_t value) {
        writeU32(bytes.data() + offset, value);
    }
    void setId(std::uint64_t offset, std::uint64_t value) {
        writeId(bytes.data() + offset, profile.idBytes, value);
    }
    void setByte(std::uint64_t offset, std::uint8_t value) {
        bytes[offset] = value;
    }

    const PageInfo* findPage(unsigned kind, unsigned level,
                             std::size_t ordinal = 0) const {
        std::size_t seen = 0;
        for (const PageInfo& page : pages) {
            if (page.kind == kind && page.level == level) {
                if (seen == ordinal) {
                    return &page;
                }
                ++seen;
            }
        }
        return nullptr;
    }

    const BlockHandle* block(std::uint64_t bid) const {
        const auto it = blocks.find(bid);
        return it == blocks.end() ? nullptr : &it->second;
    }
};

class PstBuilder {
public:
    explicit PstBuilder(std::uint16_t version = kVersionUnicode)
        : profile_(Profile::forVersion(version)) {}

    static PstBuilder ansi() { return PstBuilder(kVersionAnsi); }
    static PstBuilder unicode() { return PstBuilder(kVersionUnicode); }

    const Profile& profile() const { return profile_; }

    std::uint64_t alloc(std::size_t bytes, std::size_t alignment) {
        const std::uint64_t aligned =
            ((cursor_ + alignment - 1) / alignment) * alignment;
        cursor_ = aligned;
        const std::uint64_t offset = cursor_;
        cursor_ += bytes;
        if (buffer_.size() < cursor_) {
            buffer_.resize(static_cast<std::size_t>(cursor_), 0);
        }
        return offset;
    }

    BlockHandle writeDataBlock(std::uint64_t bid,
                               const std::vector<std::uint8_t>& payload) {
        return placeBlock(bid, payload, /*dataTotal=*/0);
    }

    BlockHandle writeDataBlock(std::uint64_t bid, const std::string& tag) {
        std::vector<std::uint8_t> payload(tag.begin(), tag.end());
        return writeDataBlock(bid, payload);
    }

    BlockHandle writeXBlock(std::uint64_t bid,
                           const std::vector<BlockHandle>& children,
                           std::uint32_t declaredTotal = 0xFFFFFFFFu) {
        std::uint64_t total = 0;
        for (const BlockHandle& child : children) {
            total += child.cb;
        }
        if (declaredTotal == 0xFFFFFFFFu) {
            declaredTotal = static_cast<std::uint32_t>(total);
        }

        std::vector<std::uint8_t> payload(8 + children.size() * profile_.brefBytes,
                                          0);
        payload[0] = pst::ndb::detail::kBlockTypeIndirect;
        payload[1] = pst::ndb::detail::kLevelXBlock;
        writeU16(payload.data() + 2, static_cast<std::uint16_t>(children.size()));
        writeU32(payload.data() + 4, declaredTotal);
        for (std::size_t i = 0; i < children.size(); ++i) {
            const std::size_t at = 8 + i * profile_.brefBytes;
            writeId(payload.data() + at, profile_.idBytes, children[i].bid);
            writeId(payload.data() + at + profile_.idBytes, profile_.idBytes,
                    children[i].off);
        }
        BlockHandle handle = placeBlock(bid, payload, total);
        handle.dataTotal = declaredTotal;
        blocks_[bid] = handle;
        return handle;
    }

    BlockHandle writeXXBlock(std::uint64_t bid,
                             const std::vector<BlockHandle>& xblocks,
                            std::uint32_t declaredTotal = 0xFFFFFFFFu) {
        std::uint64_t total = 0;
        for (const BlockHandle& xblock : xblocks) {
            total += xblock.dataTotal;
        }
        if (declaredTotal == 0xFFFFFFFFu) {
            declaredTotal = static_cast<std::uint32_t>(total);
        }

        std::vector<std::uint8_t> payload(8 + xblocks.size() * profile_.idBytes,
                                          0);
        payload[0] = pst::ndb::detail::kBlockTypeIndirect;
        payload[1] = pst::ndb::detail::kLevelXxBlock;
        writeU16(payload.data() + 2, static_cast<std::uint16_t>(xblocks.size()));
        writeU32(payload.data() + 4, declaredTotal);
        for (std::size_t i = 0; i < xblocks.size(); ++i) {
            writeId(payload.data() + 8 + i * profile_.idBytes,
                    profile_.idBytes, xblocks[i].bid);
        }
        BlockHandle handle = placeBlock(bid, payload, total);
        handle.dataTotal = declaredTotal;
        blocks_[bid] = handle;
        return handle;
    }

    void buildBbt(const std::vector<BlockHandle>& blocks) {
        std::vector<TreeEntry> entries;
        entries.reserve(blocks.size());
        for (const BlockHandle& block : blocks) {
            entries.push_back(TreeEntry{block.bid, block.bid, block.off});
        }
        BuiltTree tree = buildTree(0, std::move(entries));
        bbtRootOff_ = tree.rootOff;
        bbtRootBid_ = tree.rootBid;
    }

    void buildNbt(const std::vector<NbtNode>& nodes) {
        std::vector<TreeEntry> entries;
        entries.reserve(nodes.size());
        for (const NbtNode& node : nodes) {
            entries.push_back(
                TreeEntry{static_cast<std::uint64_t>(node.nid),
                          node.block.bid, node.block.off});
        }
        BuiltTree tree = buildTree(1, std::move(entries));
        nbtRootOff_ = tree.rootOff;
        nbtRootBid_ = tree.rootBid;
    }

    BuiltImage finish() {
        if (buffer_.size() < kHeaderSize) {
            buffer_.resize(kHeaderSize, 0);
        }
        buffer_[0] = 0x21;  // '!'
        buffer_[1] = 0x42;  // 'B'
        buffer_[2] = 0x44;  // 'D'
        buffer_[3] = 0x4E;  // 'N'
        writeU16(buffer_.data() + pst::ndb::detail::kClientMagicOffset,
                pst::ndb::detail::kMagicClientSm);
        writeU16(buffer_.data() + pst::ndb::detail::kVersionOffset,
                profile_.version);
        writeU16(buffer_.data() + 12, profile_.version);  // wVerClient
        buffer_[14] = 0x01;  // bPlatformCreate
        buffer_[15] = 0x01;  // bPlatformAccess

        writeBref(kRootNbtBrefOffset, nbtRootBid_, nbtRootOff_);
        writeBref(kRootBbtBrefOffset, bbtRootBid_, bbtRootOff_);

        BuiltImage image;
        image.bytes = std::move(buffer_);
        image.profile = profile_;
        image.bbtRootOff = bbtRootOff_;
        image.bbtRootBid = bbtRootBid_;
        image.nbtRootOff = nbtRootOff_;
        image.nbtRootBid = nbtRootBid_;
        image.pages = pages_;
        image.blocks = blocks_;
        return image;
    }

private:
    struct TreeEntry {
        std::uint64_t key;
        std::uint64_t refBid;
        std::uint64_t refIb;
    };

    struct BuiltTree {
        std::uint64_t rootOff = 0;
        std::uint64_t rootBid = 0;
    };

    struct ChildDescriptor {
        std::uint64_t firstKey;
        std::uint64_t off;
        std::uint64_t bid;
    };

    Profile profile_;
    std::vector<std::uint8_t> buffer_;
    std::uint64_t cursor_ = kHeaderSize;
    std::uint64_t nextPageBid_ = 0x1000;
    std::vector<PageInfo> pages_;
    std::unordered_map<std::uint64_t, BlockHandle> blocks_;
    std::uint64_t bbtRootOff_ = 0;
    std::uint64_t bbtRootBid_ = 0;
    std::uint64_t nbtRootOff_ = 0;
    std::uint64_t nbtRootBid_ = 0;

    BlockHandle placeBlock(std::uint64_t bid,
                           const std::vector<std::uint8_t>& payload,
                           std::uint64_t dataTotal) {
        if (payload.size() > 0xFFFFu) {
            throw std::runtime_error("test builder block payload exceeds u16 cb");
        }
        const std::uint16_t cb = static_cast<std::uint16_t>(payload.size());
        const std::uint64_t extent =
            pst::ndb::detail::alignUp64(
                static_cast<std::uint64_t>(cb) + profile_.trailerBytes,
                kBlockAlign);
        const std::uint64_t off = alloc(static_cast<std::size_t>(extent),
                                        kBlockAlign);
        std::memcpy(buffer_.data() + off, payload.data(), payload.size());
        const std::size_t trailerAt =
            static_cast<std::size_t>(off + extent - profile_.trailerBytes);
        writeU16(buffer_.data() + trailerAt + 0, cb);
        writeU16(buffer_.data() + trailerAt + 2,
                 pst::ndb::detail::kBlockSig);
        writeU32(buffer_.data() + trailerAt + 4, 0);  // CRC placeholder
        writeId(buffer_.data() + trailerAt + 8, profile_.idBytes, bid);

        BlockHandle handle;
        handle.bid = bid;
        handle.off = off;
        handle.extent = extent;
        handle.cb = cb;
        handle.dataTotal = dataTotal;
        blocks_[bid] = handle;
        return handle;
    }

    void writeBref(std::size_t offset, std::uint64_t bid,
                    std::uint64_t ib) {
        writeId(buffer_.data() + offset, profile_.idBytes, bid);
        writeId(buffer_.data() + offset + profile_.idBytes,
                profile_.idBytes, ib);
    }

    void writeKeyAt(std::uint8_t* entry, std::uint64_t key,
                    unsigned keyWidth) {
        if (keyWidth == 8) {
            writeId(entry, 8, key);
        } else {
            writeU32(entry, static_cast<std::uint32_t>(key));
        }
    }

    void writeBrefAt(std::uint8_t* entry, std::size_t refOffset,
                     std::uint64_t bid, std::uint64_t ib) {
        writeId(entry + refOffset, profile_.idBytes, bid);
        writeId(entry + refOffset + profile_.idBytes, profile_.idBytes, ib);
    }

    void finalizePage(std::vector<std::uint8_t>& page, unsigned cent,
                      unsigned centMax, unsigned cbEnt, unsigned level,
                      std::uint64_t pageBid) {
        const std::size_t meta = profile_.tailMetaOffset();
        page[meta + 0] = static_cast<std::uint8_t>(cent);
        page[meta + 1] = static_cast<std::uint8_t>(centMax);
        page[meta + 2] = static_cast<std::uint8_t>(cbEnt);
        page[meta + 3] = static_cast<std::uint8_t>(level);
        const std::size_t trailer = profile_.trailerOffset();
        writeU32(page.data() + trailer + 0, 0);
        writeU16(page.data() + trailer + 4,
                 pst::ndb::detail::kBlockSig);
        writeU16(page.data() + trailer + 6, 0);
        writeId(page.data() + trailer + 8, profile_.idBytes, pageBid);
    }

    BuiltTree buildTree(unsigned kind, std::vector<TreeEntry> entries) {
        std::sort(entries.begin(), entries.end(),
                  [](const TreeEntry& a, const TreeEntry& b) {
                      return a.key < b.key;
                  });

        const unsigned keyWidth =
            (kind == 0) ? profile_.idBytes : 4u;
        const std::size_t refOffset =
            (kind == 0) ? profile_.idBytes : profile_.nbtRefOffset();
        const std::size_t stride =
            (kind == 0) ? profile_.bbtStride() : profile_.nbtStride();
        const unsigned capacity =
            static_cast<unsigned>(profile_.entryCapacity / stride);

        std::vector<ChildDescriptor> current;
        unsigned level = 0;

        for (std::size_t start = 0; start < entries.size();
             start += capacity) {
            const std::size_t count =
                std::min<std::size_t>(capacity, entries.size() - start);
            const std::uint64_t pageBid = nextPageBid_++;
            std::vector<std::uint8_t> page(kPageSize, 0);
            for (std::size_t i = 0; i < count; ++i) {
                const TreeEntry& entry = entries[start + i];
                std::uint8_t* slot = page.data() + i * stride;
                writeKeyAt(slot, entry.key, keyWidth);
                writeBrefAt(slot, refOffset, entry.refBid, entry.refIb);
            }
            finalizePage(page, static_cast<unsigned>(count), capacity,
                         static_cast<unsigned>(stride), level, pageBid);
            const std::uint64_t off =
                alloc(kPageSize, kPageSize);
            std::memcpy(buffer_.data() + off, page.data(), kPageSize);
            pages_.push_back(PageInfo{off, pageBid, level, kind,
                                      static_cast<unsigned>(count),
                                      static_cast<unsigned>(stride)});
            current.push_back({entries[start].key, off, pageBid});
        }

        while (current.size() > 1) {
            const unsigned parentLevel = level + 1;
            std::vector<ChildDescriptor> next;
            for (std::size_t start = 0; start < current.size();
                 start += capacity) {
                const std::size_t count =
                    std::min<std::size_t>(capacity, current.size() - start);
                const std::uint64_t pageBid = nextPageBid_++;
                std::vector<std::uint8_t> page(kPageSize, 0);
                for (std::size_t i = 0; i < count; ++i) {
                    const ChildDescriptor& child = current[start + i];
                    std::uint8_t* slot = page.data() + i * stride;
                    writeKeyAt(slot, child.firstKey, keyWidth);
                    writeBrefAt(slot, refOffset, child.bid, child.off);
                }
                finalizePage(page, static_cast<unsigned>(count), capacity,
                             static_cast<unsigned>(stride), parentLevel,
                             pageBid);
                const std::uint64_t off = alloc(kPageSize, kPageSize);
                std::memcpy(buffer_.data() + off, page.data(), kPageSize);
                pages_.push_back(PageInfo{off, pageBid, parentLevel, kind,
                                          static_cast<unsigned>(count),
                                          static_cast<unsigned>(stride)});
                next.push_back({current[start].firstKey, off, pageBid});
            }
            current.swap(next);
            level = parentLevel;
        }

        BuiltTree tree;
        tree.rootOff = current.front().off;
        tree.rootBid = current.front().bid;
        return tree;
    }
};

}  // namespace psttest
