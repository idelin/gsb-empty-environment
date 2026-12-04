// hdf5_fixture.hpp - deterministic builders for in-memory HDF5 images.
//
// These builders encode the same on-disk layouts the auditor understands.
// They let the unit tests construct a complete valid hierarchy and every
// class of malformed / hostile file without depending on libhdf5 or network.

#pragma once

#include "hdf5_audit/hdf5_audit.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace hf {

using hdf5audit::kHdf5Signature;

constexpr uint64_t UNDEF64 = UINT64_MAX;

using Msg = std::pair<uint16_t, std::vector<uint8_t>>;

inline void putLe(uint8_t* p, uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) {
        p[i] = static_cast<uint8_t>(value >> (8 * i));
    }
}

class Builder {
public:
    std::vector<uint8_t> bytes;
    uint64_t pos = 0;

    explicit Builder(uint64_t base = 0) {
        bytes.resize(static_cast<size_t>(base), 0);
        pos = base;
    }

    void ensure(uint64_t count) {
        if (bytes.size() < static_cast<size_t>(count)) {
            bytes.resize(static_cast<size_t>(count), 0);
        }
    }
    uint64_t tell() const { return pos; }
    size_t size() const { return bytes.size(); }

    void raw(const void* data, size_t count) {
        ensure(pos + count);
        std::memcpy(bytes.data() + static_cast<size_t>(pos), data, count);
        pos += count;
    }
    void vector(const std::vector<uint8_t>& data) {
        raw(data.data(), data.size());
    }
    void u8(uint8_t value) {
        ensure(pos + 1);
        bytes[static_cast<size_t>(pos++)] = value;
    }
    void u16(uint16_t value) {
        u8(static_cast<uint8_t>(value));
        u8(static_cast<uint8_t>(value >> 8));
    }
    void u32(uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) {
            u8(static_cast<uint8_t>(value >> (8 * i)));
        }
    }
    void u64(uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) {
            u8(static_cast<uint8_t>(value >> (8 * i)));
        }
    }
    void cstr(const std::string& text) {
        raw(text.data(), text.size());
        u8(0);
    }
    void patchU64(uint64_t offset, uint64_t value) {
        ensure(offset + 8);
        putLe(bytes.data() + static_cast<size_t>(offset), value, 8);
    }
    void patchU32(uint64_t offset, uint32_t value) {
        ensure(offset + 4);
        putLe(bytes.data() + static_cast<size_t>(offset), value, 4);
    }
    void patchU8(uint64_t offset, uint8_t value) {
        ensure(offset + 1);
        bytes[static_cast<size_t>(offset)] = value;
    }
    std::vector<uint8_t> finish() { return std::move(bytes); }
};

inline Msg makeMsg(uint16_t type, std::vector<uint8_t> data) {
    return {type, std::move(data)};
}

inline std::vector<uint8_t> msgStab(uint64_t btree, uint64_t heap) {
    std::vector<uint8_t> data(16, 0);
    putLe(data.data(), btree, 8);
    putLe(data.data() + 8, heap, 8);
    return data;
}

inline std::vector<uint8_t> msgContinuation(uint64_t offset, uint64_t length) {
    std::vector<uint8_t> data(16, 0);
    putLe(data.data(), offset, 8);
    putLe(data.data() + 8, length, 8);
    return data;
}

inline std::vector<uint8_t> msgDataspaceV1(std::initializer_list<uint64_t> dims,
                                            bool includeMaxima = false) {
    uint32_t rank = static_cast<uint32_t>(dims.size());
    size_t length = 4 + static_cast<size_t>(rank) * 8;
    if (includeMaxima) length += static_cast<size_t>(rank) * 8;
    std::vector<uint8_t> data(length, 0);
    data[0] = 1;  // version 1
    data[1] = static_cast<uint8_t>(rank);
    data[2] = includeMaxima ? 0x01 : 0x00;
    data[3] = 0;  // reserved
    uint32_t index = 0;
    for (uint64_t dim : dims) {
        putLe(data.data() + 4 + static_cast<size_t>(index) * 8, dim, 8);
        ++index;
    }
    return data;
}

inline std::vector<uint8_t> msgDataspaceV1Rank(uint32_t rank, uint64_t value) {
    std::vector<uint8_t> data(4 + static_cast<size_t>(rank) * 8, 0);
    data[0] = 1;
    data[1] = static_cast<uint8_t>(rank);
    data[2] = 0;
    data[3] = 0;
    for (uint32_t i = 0; i < rank; ++i) {
        putLe(data.data() + 4 + static_cast<size_t>(i) * 8, value, 8);
    }
    return data;
}

inline std::vector<uint8_t> msgDatatype(uint32_t elementSize,
                                         uint8_t classAndFlags = 0x00) {
    std::vector<uint8_t> data(14, 0);
    data[0] = 1;  // datatype message version
    data[1] = classAndFlags;
    putLe(data.data() + 2, elementSize, 4);
    return data;
}

inline std::vector<uint8_t> msgLayoutChunkV3(
    uint8_t rank, uint8_t indexType, const std::vector<uint64_t>& chunkDims,
    uint64_t indexAddress) {
    size_t length = 4 + static_cast<size_t>(rank) * 8;
    if (indexType == 1 || indexType == 2) length += 8;
    std::vector<uint8_t> data(length, 0);
    data[0] = 3;  // layout message version 3
    data[1] = 1;  // class: chunked
    data[2] = rank;
    data[3] = indexType;
    for (uint8_t i = 0; i < rank; ++i) {
        putLe(data.data() + 4 + static_cast<size_t>(i) * 8, chunkDims[i], 8);
    }
    if (indexType == 1 || indexType == 2) {
        putLe(data.data() + 4 + static_cast<size_t>(rank) * 8, indexAddress, 8);
    }
    return data;
}

struct FilterSpec {
    uint16_t id;
    uint16_t flags = 0;
    std::vector<uint32_t> values;
};

inline std::vector<uint8_t> msgFilterPipeline(
    const std::vector<FilterSpec>& filters, uint8_t version = 1) {
    size_t length = 2;
    for (const FilterSpec& filter : filters) {
        length += 6 + filter.values.size() * 4;
    }
    std::vector<uint8_t> data(length, 0);
    data[0] = version;
    data[1] = static_cast<uint8_t>(filters.size());
    size_t p = 2;
    for (const FilterSpec& filter : filters) {
        putLe(data.data() + p, filter.id, 2);
        putLe(data.data() + p + 2, filter.flags, 2);
        putLe(data.data() + p + 4, filter.values.size(), 2);
        p += 6;
        for (uint32_t value : filter.values) {
            putLe(data.data() + p, value, 4);
            p += 4;
        }
    }
    return data;
}

inline std::vector<uint8_t> msgLinkInfoIndexed(uint64_t fractalHeap,
                                              uint64_t v2BTree) {
    std::vector<uint8_t> data(18, 0);
    data[0] = 0;  // link info version
    data[1] = 0x02;  // creation order indexed -> fheap + v2 btree
    putLe(data.data() + 2, fractalHeap, 8);
    putLe(data.data() + 10, v2BTree, 8);
    return data;
}

inline std::vector<uint8_t> serializeClassic(const std::vector<Msg>& messages) {
    std::vector<uint8_t> area;
    for (const Msg& message : messages) {
        uint8_t header[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        putLe(header + 0, message.first, 2);
        putLe(header + 2, message.second.size(), 2);
        area.insert(area.end(), header, header + 8);
        area.insert(area.end(), message.second.begin(), message.second.end());
    }
    return area;
}

struct OhResult {
    uint64_t address = 0;
    uint64_t areaStart = 0;
    uint32_t areaSize = 0;
    std::vector<uint64_t> dataOffsets;
};

inline OhResult writeOhV1(Builder& builder, const std::vector<Msg>& messages) {
    OhResult result;
    result.address = builder.tell();
    std::vector<uint8_t> area = serializeClassic(messages);
    result.areaStart = result.address + 12;
    result.areaSize = static_cast<uint32_t>(area.size());
    uint64_t cursor = result.areaStart;
    for (const Msg& message : messages) {
        result.dataOffsets.push_back(cursor + 8);
        cursor += 8 + message.second.size();
    }
    builder.u8(1);  // object header version 1
    builder.u8(0);  // reserved
    builder.u16(static_cast<uint16_t>(messages.size()));
    builder.u32(static_cast<uint32_t>(area.size()));
    builder.u32(1);  // reference count
    builder.vector(area);
    return result;
}

// Version 2 object header with the compact 4-byte message header encoding
// (type u8, size u16, flags u8) and a one-byte chunk0 size field.
inline OhResult writeOhV2Compact4(Builder& builder,
                                  const std::vector<Msg>& messages) {
    OhResult result;
    result.address = builder.tell();
    std::vector<uint8_t> area;
    for (const Msg& message : messages) {
        uint8_t header[4];
        header[0] = static_cast<uint8_t>(message.first);
        header[1] = static_cast<uint8_t>(message.second.size() & 0xFFu);
        header[2] = static_cast<uint8_t>((message.second.size() >> 8) & 0xFFu);
        header[3] = 0;
        area.insert(area.end(), header, header + 4);
        area.insert(area.end(), message.second.begin(), message.second.end());
    }
    result.areaStart = result.address + 3;
    result.areaSize = static_cast<uint32_t>(area.size());
    uint64_t cursor = result.areaStart;
    for (const Msg& message : messages) {
        result.dataOffsets.push_back(cursor + 4);
        cursor += 4 + message.second.size();
    }
    builder.u8(2);  // object header version 2
    builder.u8(0);  // flags: no optional fields, 1-byte chunk0 size
    builder.u8(static_cast<uint8_t>(area.size()));
    builder.vector(area);
    return result;
}

struct SbV0Patches {
    uint64_t address = 0;
    uint64_t rootOhPatch = 0;
    uint64_t eofPatch = 0;
    uint64_t scratchBTreePatch = 0;
    uint64_t scratchHeapPatch = 0;
};

inline SbV0Patches writeSuperblockV0(Builder& builder, uint64_t rootOh,
                                     uint64_t rootBTree, uint64_t rootHeap,
                                     uint64_t eof) {
    SbV0Patches patches;
    patches.address = builder.tell();
    builder.raw(kHdf5Signature, 8);
    builder.u8(0);  // superblock version 0
    builder.u8(0);  // free-space storage version
    builder.u8(0);  // root symbol table entry version
    builder.u8(0);  // reserved
    builder.u8(0);  // shared header message format version
    builder.u8(8);  // offsetSize
    builder.u8(8);  // lengthSize
    builder.u8(0);  // reserved
    builder.u16(4);   // group leaf node K
    builder.u16(16);  // group internal node K
    builder.u32(0);   // file consistency flags
    builder.u64(0);          // base address
    builder.u64(UNDEF64);    // free-space info address (undefined)
    patches.eofPatch = builder.tell();
    builder.u64(eof);        // end of file address
    builder.u64(UNDEF64);    // driver information block address
    builder.u64(0);          // root entry link name offset (heap offset of ".")
    patches.rootOhPatch = builder.tell();
    builder.u64(rootOh);     // root object header address
    builder.u32(1);          // root entry cache type: symbol table
    builder.u32(0);          // reserved
    patches.scratchBTreePatch = builder.tell();
    builder.u64(rootBTree);
    patches.scratchHeapPatch = builder.tell();
    builder.u64(rootHeap);
    return patches;  // total 96 bytes
}

inline uint64_t writeSuperblockV2(Builder& builder, uint8_t version,
                                  uint8_t offsetSize, uint8_t lengthSize,
                                  uint64_t rootOh) {
    uint64_t address = builder.tell();
    builder.raw(kHdf5Signature, 8);
    builder.u8(version);
    builder.u8(offsetSize);
    builder.u8(lengthSize);
    builder.u8(0);  // reserved
    builder.u64(0);              // base address
    builder.u64(UNDEF64);        // superblock extension address
    builder.u64(0);              // EOF address (patched by caller at +28)
    builder.u64(rootOh);         // root object header address
    builder.u32(0);              // checksum (not verified by auditor)
    return address;  // total 48 bytes with 8-byte sizes
}

struct HeapResult {
    uint64_t address = 0;
    uint64_t dataStart = 0;
    uint64_t dataSize = 0;
};

inline HeapResult writeLocalHeap(Builder& builder,
                                 const std::vector<uint8_t>& data,
                                 uint64_t freeHead = UNDEF64) {
    HeapResult result;
    result.address = builder.tell();
    builder.raw("HEAP", 4);
    builder.u8(0);  // heap version
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);  // reserved
    builder.u64(data.size());   // data segment size
    builder.u64(freeHead);      // free-list head offset (relative to segment)
    uint64_t dataAddressPatch = builder.tell();
    builder.u64(0);             // data segment absolute address
    result.dataStart = builder.tell();
    builder.vector(data);
    result.dataSize = data.size();
    builder.patchU64(dataAddressPatch, result.dataStart);
    return result;
}

inline void writeTreeHeader(Builder& builder, uint8_t nodeType, uint8_t level,
                            uint16_t entryCount, uint64_t left = UNDEF64,
                            uint64_t right = UNDEF64) {
    builder.raw("TREE", 4);
    builder.u8(nodeType);
    builder.u8(level);
    builder.u16(entryCount);
    builder.u64(left);
    builder.u64(right);
}

inline std::vector<uint8_t> symEntry(uint64_t nameOffset, uint64_t objectHeader,
                                     uint32_t cacheType,
                                     uint64_t stabBTree = 0,
                                     uint64_t stabHeap = 0) {
    std::vector<uint8_t> entry(40, 0);
    putLe(entry.data() + 0, nameOffset, 8);
    putLe(entry.data() + 8, objectHeader, 8);
    putLe(entry.data() + 16, cacheType, 4);
    putLe(entry.data() + 24, stabBTree, 8);
    putLe(entry.data() + 32, stabHeap, 8);
    return entry;
}

inline std::vector<uint8_t> chunkRecord(
    uint64_t chunkAddress, uint64_t storedSize, uint32_t filterMask,
    const std::vector<uint64_t>& coordinates) {
    std::vector<uint8_t> record(8 + 8 + 4 + coordinates.size() * 8, 0);
    putLe(record.data() + 0, chunkAddress, 8);
    putLe(record.data() + 8, storedSize, 8);
    putLe(record.data() + 16, filterMask, 4);
    for (size_t i = 0; i < coordinates.size(); ++i) {
        putLe(record.data() + 20 + i * 8, coordinates[i], 8);
    }
    return record;
}

// ---------------------------------------------------------------------------
// Complete valid hierarchy:
//   superblock v0 -> root OH (STAB) -> root local heap + v1 group B-tree leaf
//     -> dataset OH (dataspace/datatype/filter/layout) -> chunk v1 B-tree
//        -> chunk record -> chunk payload
//     -> subgroup OH (STAB) -> subgroup heap + empty B-tree
// ---------------------------------------------------------------------------
inline std::vector<uint8_t> buildNormalClassic(uint64_t base = 0) {
    Builder builder(base);

    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);

    // Dataset object header.
    std::vector<Msg> datasetMessages;
    datasetMessages.push_back(makeMsg(0x0001, msgDataspaceV1({4, 3})));
    datasetMessages.push_back(makeMsg(0x0003, msgDatatype(4, 0x00)));
    datasetMessages.push_back(makeMsg(
        0x000B, msgFilterPipeline({{1, 0, {6}}, {2, 0, {}}})));
    const size_t layoutIndex = datasetMessages.size();
    datasetMessages.push_back(
        makeMsg(0x0008, msgLayoutChunkV3(2, 1, {2, 2}, 0)));
    OhResult datasetOh = writeOhV1(builder, datasetMessages);

    // Actual (declared compressed) chunk payload.
    uint64_t chunkDataAddress = builder.tell();
    const uint8_t payload[12] = {0x78, 0x9c, 0x01, 0x02, 0x03, 0x04,
                                 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a};
    builder.raw(payload, sizeof(payload));

    // Dataset chunk index: v1 B-tree leaf with one chunk record.
    std::vector<uint8_t> record =
        chunkRecord(chunkDataAddress, sizeof(payload), 0, {0, 0});
    uint64_t chunkBTreeAddress = builder.tell();
    writeTreeHeader(builder, 1 /*chunk tree*/, 0 /*leaf*/, 1);
    builder.vector(record);
    builder.patchU64(datasetOh.dataOffsets[layoutIndex] + 4 + 2 * 8,
                     chunkBTreeAddress);

    // Subgroup with its own local heap and empty group B-tree.
    HeapResult subgroupHeap =
        writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});
    uint64_t subgroupBTree = builder.tell();
    writeTreeHeader(builder, 0 /*group tree*/, 0, 0);
    OhResult subgroupOh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(subgroupBTree, subgroupHeap.address))});

    // Root local heap: "." at offset 0, "dataset" at 8, "subgrp" at 16.
    std::vector<uint8_t> rootHeapData;
    rootHeapData.push_back('.');
    rootHeapData.push_back(0);
    rootHeapData.insert(rootHeapData.end(), 6, 0);
    const std::string datasetName = "dataset";
    rootHeapData.insert(rootHeapData.end(), datasetName.begin(), datasetName.end());
    rootHeapData.push_back(0);
    const std::string groupName = "subgrp";
    rootHeapData.insert(rootHeapData.end(), groupName.begin(), groupName.end());
    rootHeapData.push_back(0);
    HeapResult rootHeap = writeLocalHeap(builder, rootHeapData);

    // Root group B-tree leaf listing the dataset and the subgroup.
    std::vector<uint8_t> datasetEntry =
        symEntry(8 /*offset of "dataset"*/, datasetOh.address, 0);
    std::vector<uint8_t> groupEntry =
        symEntry(16 /*offset of "subgrp"*/, subgroupOh.address, 1,
                 subgroupBTree, subgroupHeap.address);
    uint64_t rootBTree = builder.tell();
    writeTreeHeader(builder, 0 /*group tree*/, 0 /*leaf*/, 2);
    builder.vector(datasetEntry);
    builder.vector(groupEntry);

    // Root object header with the symbol table message.
    OhResult rootOh =
        writeOhV1(builder, {makeMsg(0x0011, msgStab(rootBTree, rootHeap.address))});

    builder.patchU64(sb.rootOhPatch, rootOh.address);
    builder.patchU64(sb.scratchBTreePatch, rootBTree);
    builder.patchU64(sb.scratchHeapPatch, rootHeap.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildNoMagic() {
    return std::vector<uint8_t>(256, 0x58);  // 'X'
}

inline std::vector<uint8_t> buildPatchedNormal(size_t offset, uint8_t value) {
    std::vector<uint8_t> image = buildNormalClassic();
    image[offset] = value;
    return image;
}

inline std::vector<uint8_t> buildSuperblockV2File(uint8_t version) {
    Builder builder;
    uint64_t sb = writeSuperblockV2(builder, version, 8, 8, 0);
    HeapResult heap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});
    uint64_t btree = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);
    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(btree, heap.address))});
    builder.patchU64(sb + 36, oh.address);  // root OH field (os=8)
    builder.patchU64(sb + 28, builder.size());  // EOF field
    return builder.finish();
}

inline std::vector<uint8_t> buildSuperblockV2BadSize() {
    std::vector<uint8_t> image = buildSuperblockV2File(2);
    image[9] = 7;  // offsetSize = 7 (illegal)
    return image;
}

inline std::vector<uint8_t> buildContOutOfBounds() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    const uint64_t wildOffset = 0x0000000000100000ULL;  // 1 MiB
    OhResult oh = writeOhV1(builder, {makeMsg(
                                        0x0010, msgContinuation(wildOffset, 64))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildContCycleAB() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    OhResult rootOh =
        writeOhV1(builder, {makeMsg(0x0010, msgContinuation(0, 24))});
    builder.patchU64(sb.rootOhPatch, rootOh.address);

    // Block A: one CONT message pointing at B (patched after B is placed).
    uint64_t blockA = builder.tell();
    std::vector<uint8_t> blockABytes(24, 0);
    putLe(blockABytes.data() + 0, 0x0010, 2);   // message type CONT
    putLe(blockABytes.data() + 2, 16, 2);       // data size
    // data at +8: offset/length placeholders (zeros)
    builder.vector(blockABytes);

    // Block B: CONT pointing back at A.
    uint64_t blockB = builder.tell();
    std::vector<Msg> bMessages = {
        makeMsg(0x0010, msgContinuation(blockA, 24))};
    builder.vector(serializeClassic(bMessages));

    builder.patchU64(blockA + 8, blockB);
    builder.patchU64(blockA + 16, 24);
    builder.patchU64(rootOh.dataOffsets[0], blockA);
    builder.patchU64(rootOh.dataOffsets[0] + 8, 24);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildContSelfCycle() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    OhResult rootOh =
        writeOhV1(builder, {makeMsg(0x0010, msgContinuation(0, 24))});
    builder.patchU64(sb.rootOhPatch, rootOh.address);

    uint64_t blockA = builder.tell();
    std::vector<uint8_t> blockBytes =
        serializeClassic({makeMsg(0x0010, msgContinuation(blockA, 24))});
    builder.vector(blockBytes);
    builder.patchU64(rootOh.dataOffsets[0], blockA);
    builder.patchU64(rootOh.dataOffsets[0] + 8,
                     static_cast<uint64_t>(blockBytes.size()));
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildContDepthChain(uint32_t blockCount) {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    OhResult rootOh =
        writeOhV1(builder, {makeMsg(0x0010, msgContinuation(0, 24))});
    builder.patchU64(sb.rootOhPatch, rootOh.address);

    const uint64_t chainStart = builder.tell();
    const uint64_t stride = 24;
    for (uint32_t i = 0; i < blockCount; ++i) {
        uint64_t address = chainStart + static_cast<uint64_t>(i) * stride;
        if (i + 1 < blockCount) {
            uint64_t next = chainStart + static_cast<uint64_t>(i + 1) * stride;
            std::vector<uint8_t> block(24, 0);
            putLe(block.data() + 0, 0x0010, 2);
            putLe(block.data() + 2, 16, 2);
            putLe(block.data() + 8, next, 8);
            putLe(block.data() + 16, 24, 8);
            builder.vector(block);
        } else {
            // Terminal block: a NIL message header only.
            std::vector<uint8_t> nilHeader(8, 0);
            builder.vector(nilHeader);
            (void)address;
        }
    }
    builder.patchU64(rootOh.dataOffsets[0], chainStart);
    builder.patchU64(rootOh.dataOffsets[0] + 8, stride);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildHeapMagicBad() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    HeapResult goodHeap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});
    uint64_t goodTree = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);

    uint64_t badHeap = builder.tell();
    std::vector<uint8_t> bad(64, 0);
    std::memcpy(bad.data(), "XXXX", 4);
    builder.vector(bad);

    OhResult oh = writeOhV1(builder, {makeMsg(
                                         0x0011, msgStab(goodTree, badHeap))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    (void)goodHeap;
    return builder.finish();
}

inline std::vector<uint8_t> buildHeapFreeCycle() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t goodTree = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);

    uint64_t heap = builder.tell();
    builder.raw("HEAP", 4);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.u64(64);  // data segment size
    builder.u64(0);   // free head at segment offset 0
    builder.u64(heap + 32);  // data segment address
    std::vector<uint8_t> segment(64, 0);
    putLe(segment.data() + 0, 16, 8);   // free block size
    putLe(segment.data() + 8, 0, 8);    // next -> itself
    builder.vector(segment);

    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(goodTree, heap))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildHeapFreePointerOob() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t goodTree = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);

    uint64_t heap = builder.tell();
    builder.raw("HEAP", 4);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.u8(0);
    builder.u64(64);
    builder.u64(0);  // free head offset 0
    builder.u64(heap + 32);
    std::vector<uint8_t> segment(64, 0);
    putLe(segment.data() + 0, 16, 8);
    putLe(segment.data() + 8, 0x1000, 8);  // next offset beyond segment
    builder.vector(segment);

    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(goodTree, heap))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildBTreeV1ChildOob() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    HeapResult heap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});

    uint64_t validLeaf = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);

    uint64_t badRoot = builder.tell();
    writeTreeHeader(builder, 0, 1 /*internal*/, 1);
    builder.u64(0);  // group key: name offset
    builder.u64(0x0000000000DEAD00ULL);  // child 0: wild pointer
    builder.u64(validLeaf);               // child 1: valid empty leaf

    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(badRoot, heap.address))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildBTreeV1Cycle() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    HeapResult heap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});

    uint64_t leaf1 = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);
    uint64_t leaf2 = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);

    uint64_t nodeB = builder.tell();
    writeTreeHeader(builder, 0, 1, 1);
    builder.u64(0);                 // key
    builder.u64(0 /*patched A*/);  // child 0 = A
    builder.u64(leaf2);             // child 1
    uint64_t nodeA = builder.tell();
    writeTreeHeader(builder, 0, 1, 1);
    builder.u64(0);
    builder.u64(nodeB);   // child 0 = B
    builder.u64(leaf1);   // child 1
    builder.patchU64(nodeB + 8 + 2 * 8 + 8 /*header24 + key8 + child0*/, nodeA);

    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(nodeA, heap.address))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildBTreeSiblingCycle() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    HeapResult heap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});

    uint64_t leaf1 = builder.tell();
    writeTreeHeader(builder, 0, 0, 0, UNDEF64, 0 /*right patched*/);
    uint64_t leaf2 = builder.tell();
    writeTreeHeader(builder, 0, 0, 0, UNDEF64, leaf1);
    builder.patchU64(leaf1 + 8 + 8 /*right sibling field*/, leaf2);

    OhResult oh = writeOhV1(
        builder, {makeMsg(0x0011, msgStab(leaf1, heap.address))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildV2BTreeCycle() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);

    auto makeNode = [&](const char* magic, uint64_t pointerAt32) -> uint64_t {
        uint64_t address = builder.tell();
        std::vector<uint8_t> node(256, 0);
        std::memcpy(node.data(), magic, 4);
        node[4] = 0;  // version
        node[5] = 0;  // type
        putLe(node.data() + 32, pointerAt32, 8);
        builder.vector(node);
        return address;
    };

    uint64_t nodeY = makeNode("BTIN", 0 /*patched to X*/);
    uint64_t nodeX = makeNode("BTIN", nodeY);

    uint64_t header = builder.tell();
    std::vector<uint8_t> bthd(128, 0);
    std::memcpy(bthd.data(), "BTHD", 4);
    bthd[4] = 0;
    bthd[5] = 0;
    putLe(bthd.data() + 6, 256, 4);  // node size
    putLe(bthd.data() + 16, nodeX, 8);  // root node
    builder.vector(bthd);
    builder.patchU64(nodeY + 32, nodeX);  // Y -> X closes the cycle

    OhResult oh = writeOhV1(builder, {makeMsg(
                                         0x0002, msgLinkInfoIndexed(0, header))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildV2BTreeOob() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);

    uint64_t nodeX = builder.tell();
    std::vector<uint8_t> node(256, 0);
    std::memcpy(node.data(), "BTIN", 4);
    putLe(node.data() + 32, 0x0000000000C0FFEEULL, 8);  // wild child
    builder.vector(node);

    uint64_t header = builder.tell();
    std::vector<uint8_t> bthd(128, 0);
    std::memcpy(bthd.data(), "BTHD", 4);
    putLe(bthd.data() + 6, 256, 4);
    putLe(bthd.data() + 16, nodeX, 8);
    builder.vector(bthd);

    OhResult oh = writeOhV1(builder, {makeMsg(
                                         0x0002, msgLinkInfoIndexed(0, header))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildDataspaceOverflow() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t emptyTree = builder.tell();
    writeTreeHeader(builder, 1, 0, 0);
    std::vector<Msg> messages = {
        makeMsg(0x0001, msgDataspaceV1({0x100000000ULL, 0x100000000ULL})),
        makeMsg(0x0003, msgDatatype(4)),
        makeMsg(0x0008, msgLayoutChunkV3(2, 1, {2, 2}, emptyTree)),
    };
    OhResult oh = writeOhV1(builder, messages);
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildDataspaceRankTooLarge() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    OhResult oh = writeOhV1(builder, {makeMsg(
                                         0x0001, msgDataspaceV1Rank(200, 1))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildChunkLogicalTooLarge() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t emptyTree = builder.tell();
    writeTreeHeader(builder, 1, 0, 0);
    std::vector<Msg> messages = {
        makeMsg(0x0001, msgDataspaceV1({1000000ULL, 1000000ULL})),
        makeMsg(0x0003, msgDatatype(16)),
        makeMsg(0x000B, msgFilterPipeline({{1, 0, {6}}})),
        makeMsg(0x0008, msgLayoutChunkV3(2, 1, {1000000ULL, 1000000ULL},
                                         emptyTree)),
    };
    OhResult oh = writeOhV1(builder, messages);
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildChunkDimsOverflow() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    std::vector<Msg> messages = {
        makeMsg(0x0001, msgDataspaceV1({2, 2})),
        makeMsg(0x0003, msgDatatype(4)),
        makeMsg(0x0008, msgLayoutChunkV3(2, 1,
                                         {0x100000000ULL, 0x100000000ULL}, 0)),
    };
    OhResult oh = writeOhV1(builder, messages);
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildCompressionRatioExceeded() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t payload = builder.tell();
    builder.u8(0x78);  // one declared compressed byte
    uint64_t chunkTree = builder.tell();
    std::vector<uint8_t> record =
        chunkRecord(payload, 1, 0, {0, 0});
    writeTreeHeader(builder, 1, 0, 1);
    builder.vector(record);
    std::vector<Msg> messages = {
        makeMsg(0x0001, msgDataspaceV1({1024, 1024})),
        makeMsg(0x0003, msgDatatype(4)),
        makeMsg(0x000B, msgFilterPipeline({{1, 0, {9}}})),
        makeMsg(0x0008, msgLayoutChunkV3(2, 1, {1024, 1024}, chunkTree)),
    };
    OhResult oh = writeOhV1(builder, messages);
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildCompressionRatioZeroStored() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t chunkTree = builder.tell();
    std::vector<uint8_t> record =
        chunkRecord(0, 0 /*zero stored*/, 0, {0, 0});
    writeTreeHeader(builder, 1, 0, 1);
    builder.vector(record);
    std::vector<Msg> messages = {
        makeMsg(0x0001, msgDataspaceV1({2, 2})),
        makeMsg(0x0003, msgDatatype(4)),
        makeMsg(0x000B, msgFilterPipeline({{1, 0, {6}}})),
        makeMsg(0x0008, msgLayoutChunkV3(2, 1, {2, 2}, chunkTree)),
    };
    OhResult oh = writeOhV1(builder, messages);
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildFilterPipelineTruncated() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    std::vector<uint8_t> plineData;
    plineData.push_back(1);   // version
    plineData.push_back(3);   // declares 3 filters
    uint8_t filterHeader[6] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    plineData.insert(plineData.end(), filterHeader, filterHeader + 6);
    OhResult oh = writeOhV1(
        builder, {makeMsg(0x000B, std::move(plineData))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildFilterCountTooLarge() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    std::vector<uint8_t> plineData = {1, 40};  // 40 filters
    OhResult oh = writeOhV1(
        builder, {makeMsg(0x000B, std::move(plineData))});
    builder.patchU64(sb.rootOhPatch, oh.address);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildMessageHeaderTruncated() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    // OH prefix with declared area size 11: one NIL header (8 bytes) plus
    // 3 stray bytes that cannot form another 8-byte message header.
    uint64_t oh = builder.tell();
    builder.u8(1);
    builder.u8(0);
    builder.u16(2);  // claims 2 messages
    builder.u32(11);  // message area size
    builder.u32(1);
    const uint8_t area[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0xAA, 0xBB, 0xCC};
    builder.raw(area, sizeof(area));
    builder.patchU64(sb.rootOhPatch, oh);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

inline std::vector<uint8_t> buildMessageDataTruncated() {
    Builder builder;
    SbV0Patches sb = writeSuperblockV0(builder, 0, 0, 0, 0);
    uint64_t oh = builder.tell();
    builder.u8(1);
    builder.u8(0);
    builder.u16(1);
    builder.u32(12);  // header 8 + declared data 100, but only 4 bytes exist
    builder.u32(1);
    uint8_t header[8] = {0x01, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00};
    builder.raw(header, 8);
    const uint8_t tail[4] = {1, 0, 0, 0};
    builder.raw(tail, 4);
    builder.patchU64(sb.rootOhPatch, oh);
    builder.patchU64(sb.eofPatch, builder.size());
    return builder.finish();
}

// A version-2 object header carrying a STAB message in compact encoding,
// pointing at a valid heap and empty v1 B-tree.
inline std::vector<uint8_t> buildOhV2CompactNormal() {
    Builder builder;
    uint64_t sb = writeSuperblockV2(builder, 2, 8, 8, 0);
    HeapResult heap = writeLocalHeap(builder, std::vector<uint8_t>{'.', 0});
    uint64_t btree = builder.tell();
    writeTreeHeader(builder, 0, 0, 0);
    OhResult oh = writeOhV2Compact4(
        builder, {makeMsg(0x0011, msgStab(btree, heap.address))});
    builder.patchU64(sb + 36, oh.address);
    builder.patchU64(sb + 28, builder.size());
    return builder.finish();
}

}  // namespace hf
