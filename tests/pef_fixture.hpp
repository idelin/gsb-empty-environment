#ifndef PEF_TEST_FIXTURE_HPP
#define PEF_TEST_FIXTURE_HPP

#include "pef_security/pef.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace pef_test {

constexpr std::uint32_t kArchPpc = 0x70777063u;  // 'pwpc'
constexpr std::uint32_t kTagJoy = 0x4A6F7921u;
constexpr std::uint32_t kTagPeff = 0x70656666u;

inline void putBe16(std::vector<std::uint8_t>& buf, std::size_t off,
                    std::uint16_t value) {
    buf[off] = static_cast<std::uint8_t>(value >> 8);
    buf[off + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void putBe32(std::vector<std::uint8_t>& buf, std::size_t off,
                    std::uint32_t value) {
    buf[off] = static_cast<std::uint8_t>(value >> 24);
    buf[off + 1] = static_cast<std::uint8_t>(value >> 16);
    buf[off + 2] = static_cast<std::uint8_t>(value >> 8);
    buf[off + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

inline void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

inline std::vector<std::uint8_t> chunkBytes(const std::vector<std::uint16_t>& chunks) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(chunks.size() * 2);
    for (std::uint16_t chunk : chunks) appendBe16(bytes, chunk);
    return bytes;
}

// Variable-length 7-bit big-endian count encoding (high bit continuation).
inline std::vector<std::uint8_t> vlqEncode(std::uint64_t value) {
    std::vector<std::uint8_t> groups;
    groups.push_back(static_cast<std::uint8_t>(value & 0x7Fu));
    value >>= 7;
    while (value != 0) {
        groups.push_back(static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    std::vector<std::uint8_t> out;
    for (auto it = groups.rbegin(); it != groups.rend(); ++it) out.push_back(*it);
    return out;
}

// Encode the first count operand: 5-bit field when <= 31, otherwise a zero
// count5 marker followed by a VLQ.
inline void appendFirstCount(std::vector<std::uint8_t>& out, std::uint64_t count) {
    if (count <= 31) {
        out.back() = static_cast<std::uint8_t>((out.back() & 0xE0u) | (count & 0x1Fu));
    } else {
        out.back() = static_cast<std::uint8_t>(out.back() & 0xE0u);  // count5 = 0
        const auto encoded = vlqEncode(count);
        out.insert(out.end(), encoded.begin(), encoded.end());
    }
}

inline std::vector<std::uint8_t> pidZero(std::uint64_t count) {
    std::vector<std::uint8_t> stream{static_cast<std::uint8_t>(0u << 5)};
    appendFirstCount(stream, count);
    return stream;
}

inline std::vector<std::uint8_t> pidBlock(const std::vector<std::uint8_t>& data) {
    std::vector<std::uint8_t> stream{static_cast<std::uint8_t>(1u << 5)};
    appendFirstCount(stream, data.size());
    stream.insert(stream.end(), data.begin(), data.end());
    return stream;
}

// repeatedBlock (opcode 2): blockSize bytes repeated repeatCountActual times.
// The on-disk second argument stores repeatCountActual - 1.
inline std::vector<std::uint8_t> pidRepeat(
    std::uint32_t blockSize, std::uint32_t repeatCountActual,
    const std::vector<std::uint8_t>& pattern) {
    std::vector<std::uint8_t> stream{static_cast<std::uint8_t>(2u << 5)};
    appendFirstCount(stream, blockSize);
    const auto repeatField = vlqEncode(repeatCountActual - 1u);
    stream.insert(stream.end(), repeatField.begin(), repeatField.end());
    stream.insert(stream.end(), pattern.begin(), pattern.end());
    return stream;
}

// interleaveRepeatBlockWithBlockCopy (opcode 3).
inline std::vector<std::uint8_t> pidInterleaveCopy(
    std::uint32_t commonSize, std::uint32_t customSize,
    std::uint32_t repeatCount, const std::vector<std::uint8_t>& common,
    const std::vector<std::uint8_t>& customs) {
    std::vector<std::uint8_t> stream{static_cast<std::uint8_t>(3u << 5)};
    appendFirstCount(stream, commonSize);
    auto customEnc = vlqEncode(customSize);
    auto repeatEnc = vlqEncode(repeatCount);
    stream.insert(stream.end(), customEnc.begin(), customEnc.end());
    stream.insert(stream.end(), repeatEnc.begin(), repeatEnc.end());
    stream.insert(stream.end(), common.begin(), common.end());
    stream.insert(stream.end(), customs.begin(), customs.end());
    return stream;
}

// interleaveRepeatBlockWithZero (opcode 4): common blocks are zero-filled.
inline std::vector<std::uint8_t> pidInterleaveZero(
    std::uint32_t commonSize, std::uint32_t customSize,
    std::uint32_t repeatCount, const std::vector<std::uint8_t>& customs) {
    std::vector<std::uint8_t> stream{static_cast<std::uint8_t>(4u << 5)};
    appendFirstCount(stream, commonSize);
    auto customEnc = vlqEncode(customSize);
    auto repeatEnc = vlqEncode(repeatCount);
    stream.insert(stream.end(), customEnc.begin(), customEnc.end());
    stream.insert(stream.end(), repeatEnc.begin(), repeatEnc.end());
    stream.insert(stream.end(), customs.begin(), customs.end());
    return stream;
}

// --- Relocation chunk encoders (field layouts from PEFBinaryFormat.h) -------

inline std::uint16_t rcWithSkip(std::uint32_t skipCount, std::uint32_t relocCount) {
    return static_cast<std::uint16_t>((skipCount << 6) | (relocCount & 0x3Fu));
}

inline std::uint16_t rcRun(std::uint8_t subop, std::uint32_t runLengthActual) {
    return static_cast<std::uint16_t>(0x4000u | (static_cast<std::uint32_t>(subop) << 9) |
                                      ((runLengthActual - 1u) & 0x1FFu));
}
inline std::uint16_t rcBySectC(std::uint32_t n) { return rcRun(0, n); }
inline std::uint16_t rcBySectD(std::uint32_t n) { return rcRun(1, n); }
inline std::uint16_t rcTVector12(std::uint32_t n) { return rcRun(2, n); }
inline std::uint16_t rcImportRun(std::uint32_t n) { return rcRun(5, n); }

inline std::uint16_t rcSmIndex(std::uint8_t subop, std::uint32_t index) {
    return static_cast<std::uint16_t>(0x6000u | (static_cast<std::uint32_t>(subop) << 9) |
                                      (index & 0x1FFu));
}
inline std::uint16_t rcSmByImport(std::uint32_t index) { return rcSmIndex(0, index); }
inline std::uint16_t rcSmSetSectC(std::uint32_t index) { return rcSmIndex(1, index); }
inline std::uint16_t rcSmSetSectD(std::uint32_t index) { return rcSmIndex(2, index); }
inline std::uint16_t rcSmBySection(std::uint32_t index) { return rcSmIndex(3, index); }

inline std::uint16_t rcIncrPosition(std::uint32_t offsetActual) {
    return static_cast<std::uint16_t>(0x8000u | ((offsetActual - 1u) & 0xFFFu));
}

inline std::uint16_t rcSmRepeat(std::uint32_t chunkCountActual,
                                std::uint32_t repeatCountActual) {
    return static_cast<std::uint16_t>(
        0x9000u | (((chunkCountActual - 1u) & 0x0Fu) << 8) |
        ((repeatCountActual - 1u) & 0xFFu));
}

inline std::vector<std::uint16_t> rcSetPosition(std::uint32_t offset) {
    return {static_cast<std::uint16_t>(0xA000u | ((offset >> 16) & 0x03FFu)),
            static_cast<std::uint16_t>(offset & 0xFFFFu)};
}

inline std::vector<std::uint16_t> rcLgByImport(std::uint32_t index) {
    return {static_cast<std::uint16_t>(0xA400u | ((index >> 16) & 0x03FFu)),
            static_cast<std::uint16_t>(index & 0xFFFFu)};
}

inline std::vector<std::uint16_t> rcLgRepeat(std::uint32_t chunkCountActual,
                                              std::uint32_t repeatCountActual) {
    return {static_cast<std::uint16_t>(
                0xB000u | (((chunkCountActual - 1u) & 0x0Fu) << 6) |
                ((repeatCountActual >> 16) & 0x003Fu)),
            static_cast<std::uint16_t>(repeatCountActual & 0xFFFFu)};
}

inline std::vector<std::uint16_t> rcLgSetOrBySection(std::uint8_t subop,
                                                      std::uint32_t index) {
    return {static_cast<std::uint16_t>(
                0xB400u | (static_cast<std::uint32_t>(subop) << 6) |
                ((index >> 16) & 0x003Fu)),
            static_cast<std::uint16_t>(index & 0xFFFFu)};
}
inline std::vector<std::uint16_t> rcLgBySection(std::uint32_t index) {
    return rcLgSetOrBySection(0, index);
}
inline std::vector<std::uint16_t> rcLgSetSectC(std::uint32_t index) {
    return rcLgSetOrBySection(1, index);
}

// ---------------------------------------------------------------------------
// Loader section assembler
// ---------------------------------------------------------------------------

struct LoaderSpec {
    struct Library {
        std::string name;
        std::uint32_t symbolCount = 0;
        std::uint32_t firstSymbol = 0;
        std::uint8_t options = 0;
    };
    struct Symbol {
        std::uint8_t symbolClass = pef::kPEFCodeSymbol;
        std::string name;
    };
    struct Stream {
        std::uint16_t targetSection = 0;
        std::vector<std::uint16_t> chunks;
        // Overrides for malformed-table tests.
        std::uint32_t declaredChunkCount = 0xFFFFFFFFu;
        std::uint32_t firstOffsetOverride = 0xFFFFFFFFu;
        std::uint16_t headerSectionOverride = 0xFFFFu;
    };

    std::vector<Library> libraries;
    std::vector<Symbol> symbols;
    std::vector<Stream> streams;
    std::int32_t mainSection = -1;
    std::int32_t initSection = -1;
    std::int32_t termSection = -1;
    std::uint32_t relocInstrOffsetOverride = 0xFFFFFFFFu;
    std::uint32_t loaderStringsOffsetOverride = 0xFFFFFFFFu;
};

struct BuiltLoader {
    std::vector<std::uint8_t> bytes;
    std::uint32_t relocInstrOffset = 0;
    std::uint32_t loaderStringsOffset = 0;
    std::vector<pef::RelocHeaderInfo> headers;
    std::vector<std::uint32_t> streamAreaOffsets;
};

inline BuiltLoader buildLoader(const LoaderSpec& spec) {
    BuiltLoader built;

    // Loader string table: leading NUL (offset 0 = null name), then names.
    std::vector<std::uint8_t> strings{0};
    std::unordered_map<std::string, std::uint32_t> stringOffsets;
    auto intern = [&](const std::string& name) -> std::uint32_t {
        if (name.empty()) return 0;
        auto found = stringOffsets.find(name);
        if (found != stringOffsets.end()) return found->second;
        const std::uint32_t offset = static_cast<std::uint32_t>(strings.size());
        stringOffsets.emplace(name, offset);
        strings.insert(strings.end(), name.begin(), name.end());
        strings.push_back(0);
        return offset;
    };

    const std::uint32_t libraryCount = static_cast<std::uint32_t>(spec.libraries.size());
    const std::uint32_t symbolCount = static_cast<std::uint32_t>(spec.symbols.size());
    const std::uint32_t relocCount = static_cast<std::uint32_t>(spec.streams.size());

    const std::uint32_t libTableStart = 56;
    const std::uint32_t symTableStart = libTableStart + 24u * libraryCount;
    const std::uint32_t relocHdrStart = symTableStart + 4u * symbolCount;
    std::uint32_t relocAreaOffset = relocHdrStart + 12u * relocCount;
    if (spec.relocInstrOffsetOverride != 0xFFFFFFFFu)
        relocAreaOffset = spec.relocInstrOffsetOverride;

    std::vector<std::uint8_t> bytes(relocAreaOffset, 0);

    // PEFLoaderInfoHeader.
    putBe32(bytes, 0, static_cast<std::uint32_t>(spec.mainSection));
    putBe32(bytes, 4, 0);  // mainOffset
    putBe32(bytes, 8, static_cast<std::uint32_t>(spec.initSection));
    putBe32(bytes, 12, 0);
    putBe32(bytes, 16, static_cast<std::uint32_t>(spec.termSection));
    putBe32(bytes, 20, 0);
    putBe32(bytes, 24, libraryCount);
    putBe32(bytes, 28, symbolCount);
    putBe32(bytes, 32, relocCount);
    putBe32(bytes, 36, relocAreaOffset);
    // loaderStringsOffset patched after strings are appended.
    putBe32(bytes, 44, 0);  // exportHashOffset placeholder
    putBe32(bytes, 48, 0);  // exportHashTablePower
    putBe32(bytes, 52, 0);  // exportedSymbolCount

    // Imported library table.
    std::size_t libPos = libTableStart;
    for (const LoaderSpec::Library& lib : spec.libraries) {
        putBe32(bytes, libPos + 0, intern(lib.name));
        putBe32(bytes, libPos + 4, 0);  // oldImpVersion
        putBe32(bytes, libPos + 8, 0);  // currentVersion
        putBe32(bytes, libPos + 12, lib.symbolCount);
        putBe32(bytes, libPos + 16, lib.firstSymbol);
        bytes[libPos + 20] = lib.options;
        bytes[libPos + 21] = 0;
        putBe16(bytes, libPos + 22, 0);
        libPos += 24;
    }

    // Imported symbol table.
    std::size_t symPos = symTableStart;
    for (const LoaderSpec::Symbol& sym : spec.symbols) {
        const std::uint32_t nameOffset = intern(sym.name);
        putBe32(bytes, symPos,
                (static_cast<std::uint32_t>(sym.symbolClass) << 24) |
                    (nameOffset & 0x00FFFFFFu));
        symPos += 4;
    }

    // Relocation instruction area (streams concatenated).
    std::vector<std::uint8_t> relocArea;
    std::vector<pef::RelocHeaderInfo> headers;
    std::vector<std::uint32_t> areaOffsets;
    for (const LoaderSpec::Stream& stream : spec.streams) {
        const std::uint32_t areaOffset =
            stream.firstOffsetOverride != 0xFFFFFFFFu
                ? stream.firstOffsetOverride
                : static_cast<std::uint32_t>(relocArea.size());
        areaOffsets.push_back(areaOffset);
        const std::vector<std::uint8_t> streamBytes = chunkBytes(stream.chunks);
        relocArea.insert(relocArea.end(), streamBytes.begin(), streamBytes.end());

        pef::RelocHeaderInfo header;
        header.sectionIndex =
            stream.headerSectionOverride != 0xFFFFu
                ? stream.headerSectionOverride
                : stream.targetSection;
        header.reservedA = 0;
        header.relocChunkCount =
            stream.declaredChunkCount != 0xFFFFFFFFu
                ? stream.declaredChunkCount
                : static_cast<std::uint32_t>(stream.chunks.size());
        header.firstRelocOffset = areaOffset;
        headers.push_back(header);
    }

    bytes.insert(bytes.end(), relocArea.begin(), relocArea.end());

    // Relocation header table (placed before the area in the logical layout;
    // write it at relocHdrStart now that the buffer is sized).
    std::size_t hdrPos = relocHdrStart;
    for (const pef::RelocHeaderInfo& header : headers) {
        putBe16(bytes, hdrPos + 0, header.sectionIndex);
        putBe16(bytes, hdrPos + 2, header.reservedA);
        putBe32(bytes, hdrPos + 4, header.relocChunkCount);
        putBe32(bytes, hdrPos + 8, header.firstRelocOffset);
        hdrPos += 12;
    }

    // Loader string table after the reloc area.
    const std::uint32_t stringsOffset = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), strings.begin(), strings.end());
    putBe32(bytes, 40,
            spec.loaderStringsOffsetOverride != 0xFFFFFFFFu
                ? spec.loaderStringsOffsetOverride
                : stringsOffset);
    putBe32(bytes, 44, static_cast<std::uint32_t>(bytes.size()));  // export hash off

    built.bytes = std::move(bytes);
    built.relocInstrOffset = relocAreaOffset;
    built.loaderStringsOffset = stringsOffset;
    built.headers = std::move(headers);
    built.streamAreaOffsets = std::move(areaOffsets);
    return built;
}

// ---------------------------------------------------------------------------
// Container assembler
// ---------------------------------------------------------------------------

struct SectionSpec {
    std::uint8_t kind = pef::kSectionConstant;
    std::uint8_t shareKind = 0;
    std::uint8_t alignment = 2;
    std::int32_t nameOffset = -1;
    std::uint32_t defaultAddress = 0;
    std::uint32_t totalSize = 0;
    std::uint32_t unpackedSize = 0;
    std::vector<std::uint8_t> data;

    // Optional header field / placement overrides for malformed fixtures.
    std::uint32_t packedSizeOverride = 0xFFFFFFFFu;
    std::uint32_t totalSizeOverride = 0xFFFFFFFFu;
    std::uint32_t unpackedSizeOverride = 0xFFFFFFFFu;
    bool explicitOffset = false;
    std::uint32_t explicitContainerOffset = 0;
};

struct BuiltImage {
    std::vector<std::uint8_t> bytes;
    std::size_t sectionHeaderStart = 40;
    std::vector<std::size_t> sectionHeaderOffsets;
    std::vector<std::size_t> sectionDataOffsets;
    int loaderSectionIndex = -1;

    std::size_t sectionHeaderOffset(std::uint32_t i) const {
        return sectionHeaderOffsets.at(i);
    }
    std::size_t sectionDataOffset(std::uint32_t i) const {
        return sectionDataOffsets.at(i);
    }
    std::size_t loaderHeaderAbsolute() const {
        return sectionDataOffset(static_cast<std::uint32_t>(loaderSectionIndex));
    }
};

inline std::size_t alignUp(std::size_t value, std::size_t alignment) {
    if (alignment <= 1) return value;
    return (value + alignment - 1) & ~(alignment - 1);
}

inline BuiltImage assembleImage(const std::vector<SectionSpec>& sections,
                                std::uint32_t architecture = kArchPpc,
                                std::uint32_t formatVersion = 1,
                                int instantiatedCount = -1,
                                std::uint32_t extraPrefix = 0) {
    BuiltImage image;
    const std::size_t headerSize = 40;
    const std::size_t tableSize = sections.size() * 28;
    image.sectionHeaderStart = headerSize;
    image.sectionHeaderOffsets.resize(sections.size());
    image.sectionDataOffsets.resize(sections.size());

    std::size_t cursor = headerSize + tableSize + extraPrefix;
    std::size_t totalSize = cursor;

    // First pass: assign data offsets and size the buffer.
    std::vector<std::size_t> dataOffsets(sections.size());
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const SectionSpec& spec = sections[i];
        std::size_t offset;
        if (spec.explicitOffset) {
            offset = spec.explicitContainerOffset;
        } else {
            const std::size_t alignment =
                spec.alignment == 0 ? 1u : (std::size_t(1) << spec.alignment);
            offset = alignUp(cursor, alignment);
            cursor = offset + spec.data.size();
            totalSize = std::max(totalSize, cursor);
        }
        dataOffsets[i] = offset;
        totalSize = std::max(totalSize, offset + spec.data.size());
        if (spec.kind == pef::kSectionLoader) image.loaderSectionIndex = static_cast<int>(i);
    }

    image.bytes.assign(totalSize, 0);

    // Container header.
    putBe32(image.bytes, 0, kTagJoy);
    putBe32(image.bytes, 4, kTagPeff);
    putBe32(image.bytes, 8, architecture);
    putBe32(image.bytes, 12, formatVersion);
    putBe32(image.bytes, 16, 0x12345678u);  // dateTimeStamp
    putBe32(image.bytes, 20, 1);           // oldDefVersion
    putBe32(image.bytes, 24, 1);           // oldImpVersion
    putBe32(image.bytes, 28, 1);           // currentVersion
    putBe16(image.bytes, 32, static_cast<std::uint16_t>(sections.size()));
    const int instCount = instantiatedCount >= 0
                              ? instantiatedCount
                              : static_cast<int>(sections.size());
    putBe16(image.bytes, 34, static_cast<std::uint16_t>(instCount));
    putBe32(image.bytes, 36, 0);  // reservedA

    // Section headers + data.
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const SectionSpec& spec = sections[i];
        const std::size_t headerOff = headerSize + i * 28;
        image.sectionHeaderOffsets[i] = headerOff;
        image.sectionDataOffsets[i] = dataOffsets[i];

        const std::uint32_t packedSize =
            spec.packedSizeOverride != 0xFFFFFFFFu
                ? spec.packedSizeOverride
                : static_cast<std::uint32_t>(spec.data.size());
        const std::uint32_t totalSizeField =
            spec.totalSizeOverride != 0xFFFFFFFFu ? spec.totalSizeOverride
                                                  : spec.totalSize;
        const std::uint32_t unpackedSizeField =
            spec.unpackedSizeOverride != 0xFFFFFFFFu ? spec.unpackedSizeOverride
                                                     : spec.unpackedSize;

        putBe32(image.bytes, headerOff + 0,
                static_cast<std::uint32_t>(spec.nameOffset));
        putBe32(image.bytes, headerOff + 4, spec.defaultAddress);
        putBe32(image.bytes, headerOff + 8, totalSizeField);
        putBe32(image.bytes, headerOff + 12, unpackedSizeField);
        putBe32(image.bytes, headerOff + 16, packedSize);
        putBe32(image.bytes, headerOff + 20,
                static_cast<std::uint32_t>(dataOffsets[i]));
        image.bytes[headerOff + 24] = spec.kind;
        image.bytes[headerOff + 25] = spec.shareKind;
        image.bytes[headerOff + 26] = spec.alignment;
        image.bytes[headerOff + 27] = 0;

        if (!spec.data.empty()) {
            std::memcpy(image.bytes.data() + dataOffsets[i], spec.data.data(),
                        spec.data.size());
        }
    }

    return image;
}

}  // namespace pef_test

#endif  // PEF_TEST_FIXTURE_HPP
