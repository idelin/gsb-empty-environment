#ifndef CABAUDIT_TEST_CAB_TEST_BUILDER_H
#define CABAUDIT_TEST_CAB_TEST_BUILDER_H

#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include "cabaudit/cab_audit.h"

namespace cabaudit::test {

struct CabBlockSpec {
    std::vector<uint8_t> payload;
    uint16_t cbUncomp = 0;  // 0 means use payload.size()
};

struct CabFolderSpec {
    uint16_t typeCompress = 0;
    std::vector<CabBlockSpec> blocks;
    bool overrideOffset = false;
    uint32_t forcedOffset = 0;
};

struct CabFileSpec {
    std::string name;
    uint32_t cbFile = 0;
    uint32_t uoffFolderStart = 0;
    uint16_t iFolder = 0;
    uint16_t attribs = 0;
};

struct CabBuildOptions {
    uint16_t cbCFHeader = 0;
    uint16_t cbCFFolder = 0;
    uint16_t cbCFData = 0;
    bool prevCabinet = false;
    bool nextCabinet = false;
    bool zeroAllChecksums = false;
    bool corruptChecksum = false;   // flip payload while keeping a valid csum
    size_t corruptBlockIndex = 0;   // sequential block index across folders
    bool forceCoffFiles = false;
    uint32_t forcedCoffFiles = 0;
};

inline void putU16(std::vector<uint8_t>& out, size_t offset, uint16_t value) {
    assert(offset + 2u <= out.size());
    out[offset] = static_cast<uint8_t>(value & 0xffu);
    out[offset + 1u] = static_cast<uint8_t>((value >> 8) & 0xffu);
}

inline void putU32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
    assert(offset + 4u <= out.size());
    for (int shift = 0; shift < 32; shift += 8) {
        out[offset + static_cast<size_t>(shift / 8)] =
            static_cast<uint8_t>((value >> shift) & 0xffu);
    }
}

inline void appendU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xffu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xffu));
}

inline void appendU32(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xffu));
    }
}

// Builds a little-endian MSCF image from in-memory structures. The result is
// intentionally fully malleable so tests can reproduce hostile layouts.
inline std::vector<uint8_t> buildCab(
    const std::vector<CabFolderSpec>& folders,
    const std::vector<CabFileSpec>& files,
    const CabBuildOptions& options = CabBuildOptions{}) {
    const uint16_t folderCount = static_cast<uint16_t>(folders.size());
    const uint16_t fileCount = static_cast<uint16_t>(files.size());

    uint16_t flags = 0;
    if (options.cbCFHeader != 0u || options.cbCFFolder != 0u ||
        options.cbCFData != 0u) {
        flags |= 0x0004u;
    }
    if (options.prevCabinet) {
        flags |= 0x0001u;
    }
    if (options.nextCabinet) {
        flags |= 0x0002u;
    }

    size_t headerEnd = 36;
    if ((flags & 0x0004u) != 0u) {
        headerEnd += 6;
    }
    auto appendCabinetString = [&](const std::string& text) {
        headerEnd += text.size() + 1u;
    };
    if (options.prevCabinet) {
        appendCabinetString("prev.cab");
        appendCabinetString("PREVINF");
    }
    if (options.nextCabinet) {
        appendCabinetString("next.cab");
        appendCabinetString("NEXTINF");
    }
    headerEnd += options.cbCFHeader;

    const size_t folderTableSize =
        static_cast<size_t>(folderCount) * (8u + options.cbCFFolder);
    const size_t folderTableEnd = headerEnd + folderTableSize;

    size_t fileTableSize = 0;
    for (const CabFileSpec& file : files) {
        fileTableSize += 16u + file.name.size() + 1u;
    }
    const uint32_t coffFiles =
        options.forceCoffFiles ? options.forcedCoffFiles
                              : static_cast<uint32_t>(folderTableEnd);
    const size_t dataStart =
        static_cast<size_t>(coffFiles) + fileTableSize;

    // First pass: assign physical block offsets sequentially.
    std::vector<uint32_t> folderStarts(folderCount);
    std::vector<uint16_t> blockCounts(folderCount);
    size_t cursor = dataStart;
    size_t minimumBlockStart = dataStart;
    size_t lastBlockEnd = dataStart;
    for (uint16_t index = 0; index < folderCount; ++index) {
        const CabFolderSpec& folder = folders[index];
        folderStarts[index] = folder.overrideOffset
                                  ? folder.forcedOffset
                                  : static_cast<uint32_t>(cursor);
        blockCounts[index] = static_cast<uint16_t>(folder.blocks.size());
        if (folder.overrideOffset) {
            cursor = static_cast<size_t>(folder.forcedOffset);
        }
        minimumBlockStart = std::min(
            minimumBlockStart, static_cast<size_t>(folderStarts[index]));
        for (const CabBlockSpec& block : folder.blocks) {
            cursor += 8u + block.payload.size() + options.cbCFData;
        }
        lastBlockEnd = std::max(lastBlockEnd, cursor);
    }
    const size_t totalSize =
        lastBlockEnd + (dataStart - minimumBlockStart);

    std::vector<uint8_t> cab(totalSize, 0);

    // CFHEADER
    cab[0] = 'M';
    cab[1] = 'S';
    cab[2] = 'C';
    cab[3] = 'F';
    putU32(cab, 4, 0);
    putU32(cab, 8, static_cast<uint32_t>(totalSize));
    putU32(cab, 12, 0);
    putU32(cab, 16, coffFiles);
    putU32(cab, 20, 0);
    cab[24] = 3;
    cab[25] = 1;
    putU16(cab, 26, folderCount);
    putU16(cab, 28, fileCount);
    putU16(cab, 30, flags);
    putU16(cab, 32, 0x1234);  // setID
    putU16(cab, 34, 0);       // iCabinet

    size_t pos = 36;
    if ((flags & 0x0004u) != 0u) {
        putU16(cab, pos, options.cbCFHeader);
        putU16(cab, pos + 2u, options.cbCFFolder);
        putU16(cab, pos + 4u, options.cbCFData);
        pos += 6;
    }
    auto writeString = [&](const std::string& text) {
        for (char ch : text) {
            cab[pos++] = static_cast<uint8_t>(ch);
        }
        cab[pos++] = 0;
    };
    if (options.prevCabinet) {
        writeString("prev.cab");
        writeString("PREVINF");
    }
    if (options.nextCabinet) {
        writeString("next.cab");
        writeString("NEXTINF");
    }
    pos += options.cbCFHeader;
    assert(pos == headerEnd);

    // CFFOLDER table
    for (uint16_t index = 0; index < folderCount; ++index) {
        putU32(cab, pos, folderStarts[index]);
        putU16(cab, pos + 4u, blockCounts[index]);
        putU16(cab, pos + 6u, folders[index].typeCompress);
        pos += 8;
        pos += options.cbCFFolder;
    }
    assert(pos == folderTableEnd || options.forceCoffFiles);

    // CFFILE table
    pos = coffFiles;
    for (const CabFileSpec& file : files) {
        putU32(cab, pos, file.cbFile);
        putU32(cab, pos + 4u, file.uoffFolderStart);
        putU16(cab, pos + 8u, file.iFolder);
        putU16(cab, pos + 10u, 0);  // date
        putU16(cab, pos + 12u, 0);  // time
        putU16(cab, pos + 14u, file.attribs);
        pos += 16;
        for (char ch : file.name) {
            cab[pos++] = static_cast<uint8_t>(ch);
        }
        cab[pos++] = 0;
    }

    // CFDATA blocks
    size_t blockOrdinal = 0;
    size_t runningOffset = dataStart;
    for (uint16_t folderIndex = 0; folderIndex < folderCount; ++folderIndex) {
        const CabFolderSpec& folder = folders[folderIndex];
        if (folder.overrideOffset) {
            runningOffset = folder.forcedOffset;
        }
        for (CabBlockSpec block : folder.blocks) {
            const uint16_t cbData =
                static_cast<uint16_t>(block.payload.size());
            const uint16_t cbUncomp =
                block.cbUncomp == 0u ? cbData : block.cbUncomp;
            const bool tamper = options.corruptChecksum &&
                                blockOrdinal == options.corruptBlockIndex;
            // Compute the checksum over the pristine payload first; a tamper
            // test then mutates the body so the stored checksum becomes stale.
            const uint32_t checksum =
                options.zeroAllChecksums
                    ? 0u
                    : cfdataChecksum(cbData, cbUncomp, block.payload.data());
            if (tamper && !block.payload.empty()) {
                block.payload[0] =
                    static_cast<uint8_t>(block.payload[0] ^ 0xffu);
            }
            putU32(cab, runningOffset, checksum);
            putU16(cab, runningOffset + 4u, cbData);
            putU16(cab, runningOffset + 6u, cbUncomp);
            std::copy(block.payload.begin(), block.payload.end(),
                      cab.begin() +
                          static_cast<std::ptrdiff_t>(runningOffset + 8u));
            runningOffset += 8u + block.payload.size() + options.cbCFData;
            ++blockOrdinal;
        }
    }

    return cab;
}

inline std::vector<uint8_t> payloadOf(size_t size, uint8_t seed = 0x41) {
    std::vector<uint8_t> data(size);
    for (size_t index = 0; index < size; ++index) {
        data[index] = static_cast<uint8_t>(seed + static_cast<uint8_t>(index));
    }
    return data;
}

}  // namespace cabaudit::test

#endif  // CABAUDIT_TEST_CAB_TEST_BUILDER_H
