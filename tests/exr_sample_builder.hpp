// Minimal, dependency-free OpenEXR byte builder used by unit tests and the
// sample generator. It implements just enough of the wire format to produce
// spec-shaped valid files and precise malformed mutations.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace exrgen {

constexpr std::uint32_t kMagic = 0x01312F76u;
constexpr std::uint32_t kFlagTiled = 0x00000200u;
constexpr std::uint32_t kFlagLongNames = 0x00000400u;
constexpr std::uint32_t kFlagNonImage = 0x00000800u;
constexpr std::uint32_t kFlagMultiPart = 0x00001000u;
constexpr std::uint32_t kFlagDeep = 0x00002000u;

class Writer {
public:
    std::vector<std::uint8_t> bytes;

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
        }
    }

    void i32(std::int32_t value) {
        u32(static_cast<std::uint32_t>(value));
    }

    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
        }
    }

    void f32(float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }

    void raw(const void* data, std::size_t length) {
        const auto* pointer = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), pointer, pointer + length);
    }

    void cstr(const std::string& value) {
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.push_back(0);
    }

    void magicVersion(std::uint32_t versionField) {
        const std::uint8_t magic[4] = {0x76u, 0x2Fu, 0x31u, 0x01u};
        raw(magic, sizeof(magic));
        u32(versionField);
    }

    void attribute(const std::string& name, const std::string& type,
                    const std::vector<std::uint8_t>& value) {
        cstr(name);
        cstr(type);
        i32(static_cast<std::int32_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }

    void endHeader() { u8(0); }

    std::size_t position() const { return bytes.size(); }

    void patchU64(std::size_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            bytes[offset + i] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    }

    void patchI32(std::size_t offset, std::int32_t value) {
        patchU64(offset, static_cast<std::uint32_t>(value) & 0xFFFFFFFFu);
    }

    void patchU8(std::size_t offset, std::uint8_t value) {
        bytes[offset] = value;
    }

    std::vector<std::uint8_t> take() { return std::move(bytes); }

    void writeFile(const std::string& path) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot open " + path);
        file.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!file) throw std::runtime_error("write failed: " + path);
    }
};

inline std::vector<std::uint8_t> box2i(std::int32_t xMin, std::int32_t yMin,
                                      std::int32_t xMax, std::int32_t yMax) {
    Writer writer;
    writer.i32(xMin);
    writer.i32(yMin);
    writer.i32(xMax);
    writer.i32(yMax);
    return writer.take();
}

inline std::vector<std::uint8_t> intValue(std::int32_t value) {
    Writer writer;
    writer.i32(value);
    return writer.take();
}

inline std::vector<std::uint8_t> byteValue(std::uint8_t value) {
    return {value};
}

inline std::vector<std::uint8_t> floatValue(float value) {
    Writer writer;
    writer.f32(value);
    return writer.take();
}

inline std::vector<std::uint8_t> v2fValue(float x, float y) {
    Writer writer;
    writer.f32(x);
    writer.f32(y);
    return writer.take();
}

/// String attribute values include the trailing NUL and its size counts it.
inline std::vector<std::uint8_t> stringValue(const std::string& value) {
    std::vector<std::uint8_t> result(value.begin(), value.end());
    result.push_back(0);
    return result;
}

struct ChannelSpec {
    std::string name = "R";
    int pixelType = 1; // 0=UINT, 1=HALF, 2=FLOAT
    std::int32_t xSampling = 1;
    std::int32_t ySampling = 1;
};

inline std::uint64_t channelBytesPerPixel(int pixelType) {
    return pixelType == 0 ? 4 : pixelType == 2 ? 4 : 2;
}

inline std::vector<std::uint8_t> channelListValue(
    const std::vector<ChannelSpec>& channels) {
    Writer writer;
    for (const ChannelSpec& channel : channels) {
        writer.cstr(channel.name);
        writer.i32(channel.pixelType);
        writer.u8(0); // pLinear
        writer.u8(0);
        writer.u8(0);
        writer.u8(0); // 3 reserved bytes + pLinear above
        writer.i32(channel.xSampling);
        writer.i32(channel.ySampling);
    }
    writer.u8(0); // empty channel name terminates the list
    return writer.take();
}

inline std::vector<std::uint8_t> tileDescriptorValue(
    std::int32_t xSize, std::int32_t ySize, std::uint8_t levelMode = 0,
    std::uint8_t roundingMode = 0) {
    Writer writer;
    writer.i32(xSize);
    writer.i32(ySize);
    writer.u8(levelMode);
    writer.u8(roundingMode);
    return writer.take();
}

struct CommonHeaderOptions {
    std::int32_t xMin = 0;
    std::int32_t yMin = 0;
    std::int32_t xMax = 3;
    std::int32_t yMax = 2;
    std::vector<ChannelSpec> channels = {
        {"R", 1}, {"G", 1}, {"B", 1}};
    std::uint8_t compression = 0;
    int lineOrder = 0; // -1 omits the attribute
    bool standardExtras = true;
};

/// Writes the attributes shared by all image parts (no header terminator).
inline void writeCommonAttributes(Writer& writer,
                                   const CommonHeaderOptions& options) {
    writer.attribute("channels", "chlist",
                     channelListValue(options.channels));
    writer.attribute("compression", "compression",
                     byteValue(options.compression));
    writer.attribute("dataWindow", "box2i",
                     box2i(options.xMin, options.yMin, options.xMax,
                           options.yMax));
    writer.attribute("displayWindow", "box2i",
                     box2i(options.xMin, options.yMin, options.xMax,
                           options.yMax));
    if (options.lineOrder >= 0) {
        writer.attribute("lineOrder", "lineOrder",
                         byteValue(static_cast<std::uint8_t>(
                             options.lineOrder)));
    }
    if (options.standardExtras) {
        writer.attribute("pixelAspectRatio", "float", floatValue(1.0f));
        writer.attribute("screenWindowCenter", "v2f",
                         v2fValue(0.0f, 0.0f));
        writer.attribute("screenWindowWidth", "float", floatValue(1.0f));
    }
}

struct PartLayout {
    std::size_t tableOffset = 0;
    std::vector<std::size_t> tableEntryOffsets;
    std::vector<std::uint64_t> chunkOffsets;
    std::vector<std::size_t> chunkHeaderOffsets;
};

struct BuiltFile {
    std::vector<std::uint8_t> bytes;
    std::vector<PartLayout> parts;
};

inline std::int64_t span64(std::int32_t lo, std::int32_t hi) {
    return static_cast<std::int64_t>(hi) - static_cast<std::int64_t>(lo) + 1;
}

struct ScanlineSampleOptions {
    std::int32_t xMin = 0;
    std::int32_t yMin = 0;
    std::int32_t xMax = 3;
    std::int32_t yMax = 2;
    std::vector<ChannelSpec> channels = {{"R", 1}, {"G", 1}, {"B", 1}};
    std::uint32_t versionFlags = 0;
    int lineOrder = 0;
    bool reversePhysicalOrder = false;
    bool emptyPayload = false;
    bool emitTableAndChunks = true;
    std::uint8_t compression = 0;
    bool writeTypeAttribute = false;
    struct ExtraAttribute {
        std::string name;
        std::string type;
        std::vector<std::uint8_t> value;
    };
    std::vector<ExtraAttribute> extraAttributes;
};

/// Build a valid single-part scanline EXR with raw (compression=0) chunks.
inline BuiltFile buildScanlineSample(const ScanlineSampleOptions& options) {
    Writer header;
    CommonHeaderOptions common;
    common.xMin = options.xMin;
    common.yMin = options.yMin;
    common.xMax = options.xMax;
    common.yMax = options.yMax;
    common.channels = options.channels;
    common.compression = options.compression;
    common.lineOrder = options.lineOrder;
    writeCommonAttributes(header, common);
    if (options.writeTypeAttribute) {
        header.attribute("type", "string", stringValue("scanlineimage"));
    }
    for (const auto& extra : options.extraAttributes) {
        header.attribute(extra.name, extra.type, extra.value);
    }
    header.endHeader();

    Writer out;
    out.magicVersion(2u | options.versionFlags);
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());

    BuiltFile result;
    PartLayout layout;

    if (!options.emitTableAndChunks) {
        result.bytes = out.take();
        result.parts.push_back(std::move(layout));
        return result;
    }

    const std::size_t lineCount =
        static_cast<std::size_t>(span64(options.yMin, options.yMax));
    const std::uint64_t width =
        static_cast<std::uint64_t>(span64(options.xMin, options.xMax));
    std::uint64_t rowBytes = 0;
    for (const ChannelSpec& channel : options.channels) {
        rowBytes += channelBytesPerPixel(channel.pixelType) * width;
    }

    layout.tableOffset = out.position();
    layout.tableEntryOffsets.resize(lineCount);
    layout.chunkOffsets.resize(lineCount);
    layout.chunkHeaderOffsets.resize(lineCount);
    for (std::size_t i = 0; i < lineCount; ++i) {
        layout.tableEntryOffsets[i] = out.position();
        out.u64(0); // placeholder offset
    }

    std::vector<std::size_t> physicalOrder(lineCount);
    for (std::size_t i = 0; i < lineCount; ++i) physicalOrder[i] = i;
    if (options.reversePhysicalOrder) {
        std::reverse(physicalOrder.begin(), physicalOrder.end());
    }

    std::size_t cursor = out.position();
    for (std::size_t k = 0; k < lineCount; ++k) {
        const std::size_t index = physicalOrder[k];
        layout.chunkOffsets[index] = cursor;
        cursor += 8; // y + dataSize
        if (!options.emptyPayload) cursor += static_cast<std::size_t>(rowBytes);
    }

    for (std::size_t i = 0; i < lineCount; ++i) {
        out.patchU64(layout.tableEntryOffsets[i], layout.chunkOffsets[i]);
    }

    for (std::size_t k = 0; k < lineCount; ++k) {
        const std::size_t index = physicalOrder[k];
        layout.chunkHeaderOffsets[index] = out.position();
        const std::int32_t y =
            options.yMin + static_cast<std::int32_t>(index);
        out.i32(y);
        out.i32(options.emptyPayload
                    ? 0
                    : static_cast<std::int32_t>(rowBytes));
        if (!options.emptyPayload) {
            std::vector<std::uint8_t> payload(
                static_cast<std::size_t>(rowBytes), 0);
            out.bytes.insert(out.bytes.end(), payload.begin(), payload.end());
        }
    }

    result.bytes = out.take();
    result.parts.push_back(std::move(layout));
    return result;
}

struct TileSampleOptions {
    std::int32_t xMin = 0;
    std::int32_t yMin = 0;
    std::int32_t xMax = 7;
    std::int32_t yMax = 7;
    std::int32_t tileX = 4;
    std::int32_t tileY = 4;
    std::uint8_t levelMode = 0;
    std::uint8_t roundingMode = 0;
    std::vector<ChannelSpec> channels = {
        {"R", 2}, {"G", 2}, {"B", 2}, {"A", 2}};
    std::uint32_t versionFlags = kFlagTiled;
    bool emptyPayload = false;
    bool emitTableAndChunks = true;
    std::uint8_t compression = 0;
};

/// Build a valid single-part one-level tiled EXR.
inline BuiltFile buildTiledSample(const TileSampleOptions& options) {
    Writer header;
    CommonHeaderOptions common;
    common.xMin = options.xMin;
    common.yMin = options.yMin;
    common.xMax = options.xMax;
    common.yMax = options.yMax;
    common.channels = options.channels;
    common.compression = options.compression;
    common.lineOrder = 0;
    writeCommonAttributes(header, common);
    header.attribute("tiles", "tiledesc",
                     tileDescriptorValue(options.tileX, options.tileY,
                                         options.levelMode,
                                         options.roundingMode));
    header.attribute("type", "string", stringValue("tiledimage"));
    header.endHeader();

    Writer out;
    out.magicVersion(2u | options.versionFlags);
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());

    BuiltFile result;
    PartLayout layout;
    if (!options.emitTableAndChunks) {
        result.bytes = out.take();
        result.parts.push_back(std::move(layout));
        return result;
    }

    const std::uint64_t width =
        static_cast<std::uint64_t>(span64(options.xMin, options.xMax));
    const std::uint64_t height =
        static_cast<std::uint64_t>(span64(options.yMin, options.yMax));
    const std::uint64_t tileX = static_cast<std::uint64_t>(options.tileX);
    const std::uint64_t tileY = static_cast<std::uint64_t>(options.tileY);
    const std::size_t tilesX =
        static_cast<std::size_t>((width + tileX - 1) / tileX);
    const std::size_t tilesY =
        static_cast<std::size_t>((height + tileY - 1) / tileY);
    const std::size_t tileCount = tilesX * tilesY;

    layout.tableOffset = out.position();
    layout.tableEntryOffsets.resize(tileCount);
    layout.chunkOffsets.resize(tileCount);
    layout.chunkHeaderOffsets.resize(tileCount);
    for (std::size_t i = 0; i < tileCount; ++i) {
        layout.tableEntryOffsets[i] = out.position();
        out.u64(0);
    }

    std::vector<std::uint64_t> tileSizes(tileCount, 0);
    std::size_t cursor = out.position();
    for (std::size_t ty = 0; ty < tilesY; ++ty) {
        for (std::size_t tx = 0; tx < tilesX; ++tx) {
            const std::size_t index = ty * tilesX + tx;
            const std::uint64_t originX = static_cast<std::uint64_t>(tx) * tileX;
            const std::uint64_t originY = static_cast<std::uint64_t>(ty) * tileY;
            const std::uint64_t tileWidth =
                std::min(tileX, width - originX);
            const std::uint64_t tileHeight =
                std::min(tileY, height - originY);
            std::uint64_t tileBytes = 0;
            for (const ChannelSpec& channel : options.channels) {
                tileBytes += channelBytesPerPixel(channel.pixelType) *
                             tileWidth * tileHeight;
            }
            tileSizes[index] = tileBytes;
            layout.chunkOffsets[index] = cursor;
            cursor += 20; // tx, ty, levelX, levelY, dataSize
            if (!options.emptyPayload) cursor += static_cast<std::size_t>(tileBytes);
        }
    }

    for (std::size_t i = 0; i < tileCount; ++i) {
        out.patchU64(layout.tableEntryOffsets[i], layout.chunkOffsets[i]);
    }

    for (std::size_t ty = 0; ty < tilesY; ++ty) {
        for (std::size_t tx = 0; tx < tilesX; ++tx) {
            const std::size_t index = ty * tilesX + tx;
            layout.chunkHeaderOffsets[index] = out.position();
            out.i32(static_cast<std::int32_t>(tx));
            out.i32(static_cast<std::int32_t>(ty));
            out.i32(0); // levelX
            out.i32(0); // levelY
            out.i32(options.emptyPayload
                        ? 0
                        : static_cast<std::int32_t>(tileSizes[index]));
            if (!options.emptyPayload) {
                std::vector<std::uint8_t> payload(
                    static_cast<std::size_t>(tileSizes[index]), 0);
                out.bytes.insert(out.bytes.end(), payload.begin(),
                                 payload.end());
            }
        }
    }

    result.bytes = out.take();
    result.parts.push_back(std::move(layout));
    return result;
}

struct MultiPartPartSpec {
    std::string name = "part";
    bool tiled = false;
    ScanlineSampleOptions scan;
    TileSampleOptions tile;
};

/// Build a valid multi-part EXR (MULTI_PART flag, extra header terminator,
/// per-part name/chunkCount, contiguous tables, part-prefixed chunks).
inline BuiltFile buildMultiPartSample(
    const std::vector<MultiPartPartSpec>& specs) {
    Writer out;
    out.magicVersion(2u | kFlagMultiPart);

    struct PreparedPart {
        std::vector<std::uint8_t> headerSection;
        PartLayout layout;
        std::size_t chunkCount = 0;
        std::vector<std::int32_t> coordA;
        std::vector<std::int32_t> coordB;
        std::vector<std::int32_t> coordC;
        std::vector<std::int32_t> coordD;
        std::vector<std::uint64_t> sizes;
        bool tiled = false;
    };
    std::vector<PreparedPart> prepared;

    for (std::size_t p = 0; p < specs.size(); ++p) {
        const MultiPartPartSpec& spec = specs[p];
        PreparedPart part;
        part.tiled = spec.tiled;

        Writer header;
        if (!spec.tiled) {
            const ScanlineSampleOptions& o = spec.scan;
            CommonHeaderOptions common;
            common.xMin = o.xMin;
            common.yMin = o.yMin;
            common.xMax = o.xMax;
            common.yMax = o.yMax;
            common.channels = o.channels;
            common.compression = o.compression;
            common.lineOrder = o.lineOrder;
            writeCommonAttributes(header, common);
            header.attribute("type", "string",
                             stringValue("scanlineimage"));
            part.chunkCount =
                static_cast<std::size_t>(span64(o.yMin, o.yMax));
            const std::uint64_t width =
                static_cast<std::uint64_t>(span64(o.xMin, o.xMax));
            for (std::size_t i = 0; i < part.chunkCount; ++i) {
                part.coordA.push_back(o.yMin + static_cast<std::int32_t>(i));
                std::uint64_t rowBytes = 0;
                for (const ChannelSpec& ch : o.channels) {
                    rowBytes += channelBytesPerPixel(ch.pixelType) * width;
                }
                part.sizes.push_back(o.emptyPayload ? 0 : rowBytes);
            }
        } else {
            const TileSampleOptions& o = spec.tile;
            CommonHeaderOptions common;
            common.xMin = o.xMin;
            common.yMin = o.yMin;
            common.xMax = o.xMax;
            common.yMax = o.yMax;
            common.channels = o.channels;
            common.compression = o.compression;
            common.lineOrder = 0;
            writeCommonAttributes(header, common);
            header.attribute("tiles", "tiledesc",
                             tileDescriptorValue(o.tileX, o.tileY,
                                                 o.levelMode,
                                                 o.roundingMode));
            header.attribute("type", "string", stringValue("tiledimage"));
            const std::uint64_t width =
                static_cast<std::uint64_t>(span64(o.xMin, o.xMax));
            const std::uint64_t height =
                static_cast<std::uint64_t>(span64(o.yMin, o.yMax));
            const std::uint64_t tx = static_cast<std::uint64_t>(o.tileX);
            const std::uint64_t ty = static_cast<std::uint64_t>(o.tileY);
            const std::size_t tilesX =
                static_cast<std::size_t>((width + tx - 1) / tx);
            const std::size_t tilesY =
                static_cast<std::size_t>((height + ty - 1) / ty);
            part.chunkCount = tilesX * tilesY;
            for (std::size_t tyIdx = 0; tyIdx < tilesY; ++tyIdx) {
                for (std::size_t txIdx = 0; txIdx < tilesX; ++txIdx) {
                    part.coordA.push_back(static_cast<std::int32_t>(txIdx));
                    part.coordB.push_back(static_cast<std::int32_t>(tyIdx));
                    part.coordC.push_back(0);
                    part.coordD.push_back(0);
                    const std::uint64_t originX =
                        static_cast<std::uint64_t>(txIdx) * tx;
                    const std::uint64_t originY =
                        static_cast<std::uint64_t>(tyIdx) * ty;
                    const std::uint64_t tileWidth =
                        std::min(tx, width - originX);
                    const std::uint64_t tileHeight =
                        std::min(ty, height - originY);
                    std::uint64_t tileBytes = 0;
                    for (const ChannelSpec& ch : o.channels) {
                        tileBytes += channelBytesPerPixel(ch.pixelType) *
                                     tileWidth * tileHeight;
                    }
                    part.sizes.push_back(o.emptyPayload ? 0 : tileBytes);
                }
            }
        }
        header.attribute("name", "string", stringValue(spec.name));
        header.attribute("chunkCount", "int",
                         intValue(static_cast<std::int32_t>(part.chunkCount)));
        header.endHeader();
        part.headerSection = header.take();
        out.bytes.insert(out.bytes.end(), part.headerSection.begin(),
                         part.headerSection.end());
        prepared.push_back(std::move(part));
    }

    out.u8(0); // end of header component

    for (PreparedPart& part : prepared) {
        part.layout.tableOffset = out.position();
        part.layout.tableEntryOffsets.resize(part.chunkCount);
        part.layout.chunkOffsets.resize(part.chunkCount);
        part.layout.chunkHeaderOffsets.resize(part.chunkCount);
        for (std::size_t i = 0; i < part.chunkCount; ++i) {
            part.layout.tableEntryOffsets[i] = out.position();
            out.u64(0);
        }
    }

    std::size_t cursor = out.position();
    for (PreparedPart& part : prepared) {
        for (std::size_t i = 0; i < part.chunkCount; ++i) {
            part.layout.chunkOffsets[i] = cursor;
            cursor += 4; // part number
            cursor += part.tiled ? 20 : 8;
            cursor += static_cast<std::size_t>(part.sizes[i]);
        }
    }

    for (PreparedPart& part : prepared) {
        for (std::size_t i = 0; i < part.chunkCount; ++i) {
            out.patchU64(part.layout.tableEntryOffsets[i],
                         part.layout.chunkOffsets[i]);
        }
    }

    for (std::size_t p = 0; p < prepared.size(); ++p) {
        PreparedPart& part = prepared[p];
        for (std::size_t i = 0; i < part.chunkCount; ++i) {
            part.layout.chunkHeaderOffsets[i] = out.position();
            out.i32(static_cast<std::int32_t>(p));
            if (part.tiled) {
                out.i32(part.coordA[i]);
                out.i32(part.coordB[i]);
                out.i32(part.coordC[i]);
                out.i32(part.coordD[i]);
            } else {
                out.i32(part.coordA[i]); // y
            }
            out.i32(static_cast<std::int32_t>(part.sizes[i]));
            if (part.sizes[i] != 0) {
                std::vector<std::uint8_t> payload(
                    static_cast<std::size_t>(part.sizes[i]), 0);
                out.bytes.insert(out.bytes.end(), payload.begin(),
                                 payload.end());
            }
        }
    }

    BuiltFile result;
    result.bytes = out.take();
    for (PreparedPart& part : prepared) {
        result.parts.push_back(std::move(part.layout));
    }
    return result;
}

inline void writeSampleFile(const std::string& directory,
                            const std::string& fileName,
                            const std::vector<std::uint8_t>& bytes) {
    std::filesystem::create_directories(directory);
    const std::string path = directory + "/" + fileName;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("cannot open " + path);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file) throw std::runtime_error("write failed: " + path);
}

} // namespace exrgen
