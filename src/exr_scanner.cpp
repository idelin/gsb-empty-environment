#include <openexr_guard/openexr_guard.hpp>

#include "exr_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>
#include <utility>

namespace openexr_guard {

using namespace detail;

namespace {

std::string hexU64(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::string decI64(std::int64_t value) { return std::to_string(value); }

/// Append a finding while enforcing a global cap so a hostile file cannot
/// inflate the report (and the pipeline's memory) with millions of notes.
class Sink {
public:
    Sink(Report& report, const Config& config)
        : report_(report), config_(config) {}

    void add(Severity severity, Code code, std::string message,
             std::uint64_t offset = 0, int partIndex = -1,
             int chunkIndex = -1) {
        if (report_.findings.size() >= kMaxFindings) {
            if (!report_.findingsTruncated) {
                report_.findingsTruncated = true;
                report_.findings.push_back(Finding{
                    Severity::Warning, Code::None,
                    "finding cap reached; further diagnostics suppressed",
                    0, -1, -1});
            }
            return;
        }
        Finding finding;
        finding.severity = severity;
        finding.code = code;
        finding.message = std::move(message);
        finding.offset = offset;
        finding.partIndex = partIndex;
        finding.chunkIndex = chunkIndex;
        report_.findings.push_back(std::move(finding));
    }

    const Config& config() const { return config_; }

private:
    Report& report_;
    const Config& config_;
};

const Attribute* findAttribute(const HeaderData& header,
                              const std::string& name) {
    for (const Attribute& attribute : header.attributes) {
        if (attribute.name == name) return &attribute;
    }
    return nullptr;
}

std::string stringAttributeValue(const Attribute& attribute) {
    std::string value(reinterpret_cast<const char*>(attribute.value.data()),
                     attribute.value.size());
    const std::size_t nul = value.find('\0');
    if (nul != std::string::npos) value.resize(nul);
    return value;
}

// ---------------------------------------------------------------------------
// Header attribute list parsing
// ---------------------------------------------------------------------------

/// Parse one header: a sequence of (name\0, type\0, int32 size, value)
/// attributes terminated by an empty name (single NUL byte).
/// Returns true when the terminator was reached.
bool parseHeader(const ByteReader& reader, std::size_t start,
                 const Config& config, Sink& sink, int partIndex,
                 HeaderData& header) {
    header.startOffset = start;
    std::size_t position = start;

    for (std::uint32_t count = 0;; ++count) {
        if (count >= config.maxAttributeCount) {
            sink.add(Severity::Error, Code::TooManyAttributes,
                     "header part " + std::to_string(partIndex) +
                         " contains more than " +
                         std::to_string(config.maxAttributeCount) +
                         " attributes",
                     position, partIndex);
            header.endOffset = position;
            return false;
        }

        std::string name;
        std::size_t afterName = 0;
        const std::size_t nameOffset = position;
        if (!reader.readCString(position, name, afterName)) {
            sink.add(Severity::Error, Code::AttributeNameNotTerminated,
                     "attribute name at offset " + std::to_string(position) +
                         " is not NUL-terminated within the file",
                     position, partIndex);
            header.endOffset = position;
            return false;
        }
        position = afterName;

        if (name.empty()) {
            // End of this header's attribute list.
            header.endOffset = afterName;
            return true;
        }

        std::string type;
        std::size_t afterType = 0;
        const std::size_t typeOffset = position;
        if (!reader.readCString(position, type, afterType)) {
            sink.add(Severity::Error, Code::AttributeTypeNotTerminated,
                     "type of attribute '" + name + "' at offset " +
                         std::to_string(typeOffset) +
                         " is not NUL-terminated within the file",
                     position, partIndex);
            header.endOffset = position;
            return false;
        }
        position = afterType;

        std::int32_t declaredSize = 0;
        const std::size_t sizeOffset = position;
        if (!reader.readI32(position, declaredSize)) {
            sink.add(Severity::Error, Code::AttributeLengthOutOfBounds,
                     "length field of attribute '" + name +
                         "' is truncated",
                     position, partIndex);
            header.endOffset = position;
            return false;
        }
        position += 4;

        if (declaredSize < 0) {
            sink.add(Severity::Error, Code::AttributeLengthNegative,
                     "attribute '" + name + "' declares negative length " +
                         std::to_string(declaredSize),
                     sizeOffset, partIndex);
            header.endOffset = position;
            return false;
        }

        const std::size_t valueOffset = position;
        std::vector<std::uint8_t> value;
        if (!reader.readBytes(position, static_cast<std::size_t>(declaredSize),
                              value)) {
            sink.add(Severity::Error, Code::AttributeLengthOutOfBounds,
                     "attribute '" + name + "' (type '" + type +
                     "') declares " + std::to_string(declaredSize) +
                     " value bytes at offset " + std::to_string(valueOffset) +
                     " but only " +
                     std::to_string(reader.size() - position) +
                     " bytes remain in the file",
                     valueOffset, partIndex);
            header.endOffset = position;
            return false;
        }
        position += static_cast<std::size_t>(declaredSize);

        for (const Attribute& existing : header.attributes) {
            if (existing.name == name) {
                sink.add(Severity::Error, Code::DuplicateAttribute,
                         "duplicate attribute '" + name +
                             "' in header part " +
                             std::to_string(partIndex) +
                             " (first at offset " +
                             std::to_string(existing.nameOffset) +
                             ", again at " + std::to_string(nameOffset) + ")",
                         nameOffset, partIndex);
                break;
            }
        }

        Attribute attribute;
        attribute.name = name;
        attribute.type = type;
        attribute.declaredSize = declaredSize;
        attribute.nameOffset = nameOffset;
        attribute.typeOffset = typeOffset;
        attribute.sizeOffset = sizeOffset;
        attribute.valueOffset = valueOffset;
        attribute.value = std::move(value);
        header.attributes.push_back(std::move(attribute));
    }
}

ChannelList parseChannelList(const Attribute& attribute, Sink& sink,
                             int partIndex) {
    ChannelList result;
    ByteReader reader(attribute.value.data(), attribute.value.size());
    std::size_t position = 0;
    std::set<std::string> seenNames;

    while (true) {
        std::string channelName;
        std::size_t afterName = 0;
        if (!reader.readCString(position, channelName, afterName)) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel list in part " + std::to_string(partIndex) +
                         " has an unterminated channel name",
                     attribute.valueOffset + position, partIndex);
            return result;
        }
        position = afterName;
        if (channelName.empty()) {
            if (position != attribute.value.size()) {
                sink.add(Severity::Warning, Code::InvalidChannelList,
                         "channel list in part " + std::to_string(partIndex) +
                             " has " +
                             std::to_string(attribute.value.size() - position) +
                             " trailing byte(s) after its terminator",
                         attribute.valueOffset + position, partIndex);
            }
            result.valid = true;
            return result;
        }

        std::int32_t pixelType = -1;
        if (!reader.readI32(position, pixelType)) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' has a truncated pixel type",
                     attribute.valueOffset + position, partIndex);
            return result;
        }
        position += 4;

        std::uint8_t pLinear = 0;
        if (!reader.readU8(position, pLinear)) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' has a truncated pLinear flag",
                     attribute.valueOffset + position, partIndex);
            return result;
        }
        position += 1;
        if (reader.size() - position < 3) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' has truncated reserved bytes",
                     attribute.valueOffset + position, partIndex);
            return result;
        }
        position += 3; // reserved

        std::int32_t xSampling = 0;
        std::int32_t ySampling = 0;
        if (!reader.readI32(position, xSampling) ||
            !reader.readI32(position + 4, ySampling)) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' has truncated sampling factors",
                     attribute.valueOffset + position, partIndex);
            return result;
        }
        position += 8;

        const std::uint64_t bpp = bytesPerPixelForType(pixelType);
        if (bpp == 0) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' uses unsupported pixel type " +
                         std::to_string(pixelType) +
                         " (expected 0=UINT,1=HALF,2=FLOAT)",
                     attribute.valueOffset, partIndex);
            return result;
        }
        if (xSampling < 1 || ySampling < 1) {
            sink.add(Severity::Error, Code::InvalidChannelList,
                     "channel '" + channelName +
                         "' has non-positive sampling factors (" +
                         std::to_string(xSampling) + "," +
                         std::to_string(ySampling) + ")",
                     attribute.valueOffset, partIndex);
            return result;
        }
        if (!seenNames.insert(channelName).second) {
            sink.add(Severity::Warning, Code::DuplicateChannel,
                     "duplicate channel name '" + channelName +
                         "' in part " + std::to_string(partIndex),
                     attribute.valueOffset, partIndex);
        }

        ChannelInfo channel;
        channel.name = channelName;
        channel.pixelType = pixelType;
        channel.bytesPerPixel = bpp;
        channel.xSampling = xSampling;
        channel.ySampling = ySampling;
        result.channels.push_back(channel);
    }
}

bool parseBox2i(const Attribute& attribute, Window& window) {
    if (attribute.declaredSize != 16 || attribute.value.size() != 16) {
        return false;
    }
    ByteReader reader(attribute.value.data(), attribute.value.size());
    return reader.readI32(0, window.xMin) &&
           reader.readI32(4, window.yMin) &&
           reader.readI32(8, window.xMax) &&
           reader.readI32(12, window.yMax);
}

bool parseTileDescriptor(const Attribute& attribute,
                         TileDescriptor& tile) {
    if (attribute.declaredSize != 10 || attribute.value.size() != 10) {
        return false;
    }
    ByteReader reader(attribute.value.data(), attribute.value.size());
    std::int32_t xSize = 0;
    std::int32_t ySize = 0;
    std::uint8_t mode = 0;
    std::uint8_t rounding = 0;
    if (!reader.readI32(0, xSize) || !reader.readI32(4, ySize) ||
        !reader.readU8(8, mode) || !reader.readU8(9, rounding)) {
        return false;
    }
    tile.xSize = xSize;
    tile.ySize = ySize;
    tile.levelMode = mode;
    tile.roundingMode = rounding;
    tile.valid = xSize > 0 && ySize > 0 && mode <= kLevelRipmap &&
                 rounding <= 1;
    return true;
}

// ---------------------------------------------------------------------------
// Per-part resolved state
// ---------------------------------------------------------------------------

struct LevelGeometry {
    int levelX = 0;
    int levelY = 0;
    std::uint64_t width = 0;
    std::uint64_t height = 0;
    std::uint64_t tilesX = 0;
    std::uint64_t tilesY = 0;
    std::uint64_t indexStart = 0;
};

struct PartState {
    PartInfo info;
    const HeaderData* header = nullptr;
    ChannelList channelList;
    TileDescriptor tile;
    PartKind kind = PartKind::Unknown;

    bool hasName = false;
    bool hasChunkCount = false;
    std::int32_t chunkCountAttribute = 0;

    std::vector<std::uint64_t> offsets;
    std::vector<LevelGeometry> levels;
};

int floorLog2(std::uint64_t value) {
    int result = -1;
    while (value != 0) {
        ++result;
        value >>= 1;
    }
    return result;
}

/// Enumerate tile levels in the canonical offset-table order used by the
/// format (one level; mipmap levels; ripmap level pairs).
bool buildLevelGeometry(PartState& part) {
    const std::uint64_t width = part.info.width;
    const std::uint64_t height = part.info.height;
    const std::uint64_t tileX = static_cast<std::uint64_t>(part.tile.xSize);
    const std::uint64_t tileY = static_cast<std::uint64_t>(part.tile.ySize);

    auto addLevel = [&](int lx, int ly, std::uint64_t lw,
                        std::uint64_t lh, std::uint64_t indexStart) -> bool {
        std::uint64_t nx = 0;
        std::uint64_t ny = 0;
        if (!ceilDivU64(lw, tileX, nx) || !ceilDivU64(lh, tileY, ny)) {
            return false;
        }
        LevelGeometry level;
        level.levelX = lx;
        level.levelY = ly;
        level.width = lw;
        level.height = lh;
        level.tilesX = nx;
        level.tilesY = ny;
        level.indexStart = indexStart;
        part.levels.push_back(level);
        std::uint64_t count = 0;
        if (!checkedMulU64(nx, ny, count)) return false;
        std::uint64_t nextStart = 0;
        if (!checkedMulU64(indexStart, 1, nextStart)) return false;
        nextStart = indexStart + count; // indexStart + count is bounded by chunk cap checks later
        return true;
    };

    std::uint64_t cursor = 0;
    if (part.tile.levelMode == kLevelOne) {
        if (!addLevel(0, 0, width, height, cursor)) return false;
    } else if (part.tile.levelMode == kLevelMipmap) {
        const int levels = floorLog2(std::max(width, height)) + 1;
        for (int level = 0; level < levels; ++level) {
            const std::uint64_t lw = levelDimension(width, level);
            const std::uint64_t lh = levelDimension(height, level);
            if (!addLevel(level, level, lw, lh, cursor)) return false;
            std::uint64_t nx = part.levels.back().tilesX;
            std::uint64_t ny = part.levels.back().tilesY;
            std::uint64_t count = 0;
            if (!checkedMulU64(nx, ny, count)) return false;
            cursor += count;
        }
    } else { // kLevelRipmap
        const int xLevels = floorLog2(width) + 1;
        const int yLevels = floorLog2(height) + 1;
        for (int ly = 0; ly < yLevels; ++ly) {
            for (int lx = 0; lx < xLevels; ++lx) {
                const std::uint64_t lw = levelDimension(width, lx);
                const std::uint64_t lh = levelDimension(height, ly);
                if (!addLevel(lx, ly, lw, lh, cursor)) return false;
                std::uint64_t nx = part.levels.back().tilesX;
                std::uint64_t ny = part.levels.back().tilesY;
                std::uint64_t count = 0;
                if (!checkedMulU64(nx, ny, count)) return false;
                cursor += count;
            }
        }
    }
    return true;
}

const LevelGeometry* findLevel(const PartState& part, int levelX,
                               int levelY) {
    for (const LevelGeometry& level : part.levels) {
        if (level.levelX == levelX && level.levelY == levelY) {
            return &level;
        }
    }
    return nullptr;
}

std::uint64_t deriveChunkCount(const PartState& part) {
    switch (part.kind) {
    case PartKind::Scanline:
    case PartKind::DeepScanline:
        return part.info.height;
    case PartKind::Tiled:
    case PartKind::DeepTile: {
        std::uint64_t total = 0;
        for (const LevelGeometry& level : part.levels) {
            std::uint64_t count = 0;
            if (!checkedMulU64(level.tilesX, level.tilesY, count)) {
                return 0;
            }
            if (total > std::numeric_limits<std::uint64_t>::max() - count) {
                return 0;
            }
            total += count;
        }
        return total;
    }
    case PartKind::Unknown:
        return 0;
    }
    return 0;
}

void resolvePart(PartState& part, const Config& config, Sink& sink,
                 bool multiFraming, std::uint32_t flags) {
    const HeaderData& header = *part.header;
    PartInfo& info = part.info;
    info.headerOffset = header.startOffset;
    info.headerEnd = header.endOffset;
    const bool flagTiled = (flags & kFlagTiled) != 0;
    const bool flagDeep = (flags & kFlagDeep) != 0;
    const bool flagLongNames = (flags & kFlagLongNames) != 0;

    // Attribute names longer than the legacy 31-char limit require the
    // LONG_NAMES flag.
    for (const Attribute& attribute : header.attributes) {
        if (attribute.name.size() > 31 && !flagLongNames) {
            sink.add(Severity::Warning, Code::LongAttributeNameWithoutFlag,
                     "part " + std::to_string(info.index) +
                         " attribute name '" + attribute.name +
                         "' is " + std::to_string(attribute.name.size()) +
                         " chars long but LONG_NAMES flag (0x400) is clear",
                     attribute.nameOffset, info.index);
        }
    }

    if (const Attribute* nameAttr = findAttribute(header, "name")) {
        part.hasName = true;
        info.name = stringAttributeValue(*nameAttr);
        if (info.name.empty()) {
            sink.add(Severity::Error, Code::MultiPartMissingRequiredAttribute,
                     "part " + std::to_string(info.index) +
                         " has an empty 'name' attribute",
                     nameAttr->valueOffset, info.index);
        }
    }

    if (const Attribute* countAttr = findAttribute(header, "chunkCount")) {
        part.hasChunkCount = true;
        if (countAttr->declaredSize != 4 || countAttr->value.size() != 4) {
            sink.add(Severity::Error, Code::AttributeValueSizeMismatch,
                     "part " + std::to_string(info.index) +
                         " 'chunkCount' must be a 4-byte int (declared " +
                         std::to_string(countAttr->declaredSize) + ")",
                     countAttr->valueOffset, info.index);
        } else {
            ByteReader valueReader(countAttr->value.data(),
                                  countAttr->value.size());
            valueReader.readI32(0, part.chunkCountAttribute);
            if (part.chunkCountAttribute < 0) {
                sink.add(Severity::Error, Code::ChunkCountAttributeInvalid,
                         "part " + std::to_string(info.index) +
                             " 'chunkCount' is negative: " +
                             std::to_string(part.chunkCountAttribute),
                         countAttr->valueOffset, info.index);
            }
            info.chunkCount = static_cast<std::uint64_t>(
                std::max<std::int32_t>(0, part.chunkCountAttribute));
        }
    }

    if (multiFraming) {
        if (!part.hasName) {
            sink.add(Severity::Error, Code::MultiPartMissingRequiredAttribute,
                     "multi-part header for part " +
                         std::to_string(info.index) +
                         " is missing required 'name' (string) attribute",
                     header.startOffset, info.index);
        }
        if (!part.hasChunkCount) {
            sink.add(Severity::Error, Code::MultiPartMissingRequiredAttribute,
                     "multi-part header for part " +
                         std::to_string(info.index) +
                         " is missing required 'chunkCount' (int) attribute",
                     header.startOffset, info.index);
        }
    }

    // Required image attributes.
    const Attribute* channelsAttr = findAttribute(header, "channels");
    const Attribute* compressionAttr = findAttribute(header, "compression");
    const Attribute* dataWindowAttr = findAttribute(header, "dataWindow");
    const Attribute* displayWindowAttr = findAttribute(header,
                                                       "displayWindow");

    if (!channelsAttr) {
        sink.add(Severity::Error, Code::MissingRequiredAttribute,
                 "part " + std::to_string(info.index) +
                     " missing required 'channels' attribute",
                 header.startOffset, info.index);
    }
    if (!compressionAttr) {
        sink.add(Severity::Error, Code::MissingRequiredAttribute,
                 "part " + std::to_string(info.index) +
                     " missing required 'compression' attribute",
                 header.startOffset, info.index);
    }
    if (!dataWindowAttr) {
        sink.add(Severity::Error, Code::MissingRequiredAttribute,
                 "part " + std::to_string(info.index) +
                     " missing required 'dataWindow' attribute",
                 header.startOffset, info.index);
    }
    if (!displayWindowAttr) {
        sink.add(Severity::Error, Code::MissingRequiredAttribute,
                 "part " + std::to_string(info.index) +
                     " missing required 'displayWindow' attribute",
                 header.startOffset, info.index);
    }

    if (channelsAttr) {
        part.channelList = parseChannelList(*channelsAttr, sink, info.index);
    }

    if (compressionAttr) {
        if (compressionAttr->declaredSize != 1 ||
            compressionAttr->value.size() != 1) {
            sink.add(Severity::Error, Code::AttributeValueSizeMismatch,
                     "part " + std::to_string(info.index) +
                         " 'compression' must be a 1-byte enum",
                     compressionAttr->valueOffset, info.index);
        } else {
            info.compression = compressionAttr->value[0];
            if (info.compression > 9) {
                sink.add(Severity::Warning, Code::UnknownCompression,
                         "part " + std::to_string(info.index) +
                             " uses unknown compression code " +
                             std::to_string(info.compression),
                         compressionAttr->valueOffset, info.index);
            }
        }
    }

    if (dataWindowAttr) {
        if (!parseBox2i(*dataWindowAttr, info.dataWindow)) {
            sink.add(Severity::Error, Code::AttributeValueSizeMismatch,
                     "part " + std::to_string(info.index) +
                         " 'dataWindow' must be a 16-byte box2i",
                     dataWindowAttr->valueOffset, info.index);
        }
    }
    if (displayWindowAttr) {
        if (!parseBox2i(*displayWindowAttr, info.displayWindow)) {
            sink.add(Severity::Error, Code::AttributeValueSizeMismatch,
                     "part " + std::to_string(info.index) +
                         " 'displayWindow' must be a 16-byte box2i",
                     displayWindowAttr->valueOffset, info.index);
        }
    }

    if (const Attribute* lineOrderAttr = findAttribute(header, "lineOrder")) {
        if (lineOrderAttr->declaredSize == 1 &&
            lineOrderAttr->value.size() == 1) {
            info.lineOrder = lineOrderAttr->value[0];
            if (info.lineOrder > 1) {
                sink.add(Severity::Warning, Code::InvalidLineOrder,
                         "part " + std::to_string(info.index) +
                             " has invalid lineOrder value " +
                             std::to_string(info.lineOrder),
                         lineOrderAttr->valueOffset, info.index);
                info.lineOrder = 0;
            }
        }
    }

    if (const Attribute* tilesAttr = findAttribute(header, "tiles")) {
        if (!parseTileDescriptor(*tilesAttr, part.tile)) {
            sink.add(Severity::Error, Code::InvalidTileDescriptor,
                     "part " + std::to_string(info.index) +
                         " 'tiles' attribute is malformed (expected 10-byte "
                         "tiledesc with positive x/y sizes and valid mode)",
                     tilesAttr->valueOffset, info.index);
        }
        info.tileSizeX = part.tile.xSize;
        info.tileSizeY = part.tile.ySize;
        info.levelMode = part.tile.levelMode;
        info.tiled = part.tile.valid;
    }

    if (const Attribute* typeAttr = findAttribute(header, "type")) {
        info.type = stringAttributeValue(*typeAttr);
    }

    // Geometry validation for both windows.
    auto validateWindow = [&](const char* label, const Window& window) {
        std::uint64_t spanX = 0;
        std::uint64_t spanY = 0;
        if (!windowSpan(window.xMin, window.xMax, spanX)) {
            sink.add(Severity::Error, Code::WindowReversed,
                     std::string("part ") + std::to_string(info.index) + " " +
                         label + " xMin=" + decI64(window.xMin) +
                         " > xMax=" + decI64(window.xMax),
                     header.startOffset, info.index);
            return false;
        }
        if (!windowSpan(window.yMin, window.yMax, spanY)) {
            sink.add(Severity::Error, Code::WindowReversed,
                     std::string("part ") + std::to_string(info.index) + " " +
                         label + " yMin=" + decI64(window.yMin) +
                         " > yMax=" + decI64(window.yMax),
                     header.startOffset, info.index);
            return false;
        }
        std::uint64_t area = 0;
        if (!checkedMulU64(spanX, spanY, area)) {
            sink.add(Severity::Error, Code::PixelAreaOverflow,
                     std::string("part ") + std::to_string(info.index) + " " +
                         label + " pixel area overflows uint64 (" +
                         std::to_string(spanX) + " * " +
                         std::to_string(spanY) + ")",
                     header.startOffset, info.index);
            info.pixelAreaOverflow = true;
            return false;
        }
        return true;
    };

    const bool dataOk = validateWindow("dataWindow", info.dataWindow);
    validateWindow("displayWindow", info.displayWindow);

    if (dataOk) {
        std::uint64_t width = 0;
        std::uint64_t height = 0;
        windowSpan(info.dataWindow.xMin, info.dataWindow.xMax, width);
        windowSpan(info.dataWindow.yMin, info.dataWindow.yMax, height);
        info.width = width;
        info.height = height;
        std::uint64_t area = 0;
        if (checkedMulU64(width, height, area)) {
            info.pixelCount = area;
            if (area > config.maxPixelCount) {
                sink.add(Severity::Error, Code::PixelAreaLimitExceeded,
                         "part " + std::to_string(info.index) +
                             " dataWindow covers " + std::to_string(area) +
                             " pixels, exceeding limit " +
                             std::to_string(config.maxPixelCount),
                         header.startOffset, info.index);
            }
        } else {
            info.pixelAreaOverflow = true;
        }

        const Window& d = info.dataWindow;
        const Window& v = info.displayWindow;
        if (d.xMin < v.xMin || d.yMin < v.yMin || d.xMax > v.xMax ||
            d.yMax > v.yMax) {
            sink.add(Severity::Warning, Code::DataWindowOutsideDisplay,
                     "part " + std::to_string(info.index) +
                         " dataWindow [" + decI64(d.xMin) + "," +
                         decI64(d.yMin) + ")-(" + decI64(d.xMax) + "," +
                         decI64(d.yMax) + "] extends outside displayWindow [" +
                         decI64(v.xMin) + "," + decI64(v.yMin) + ")-(" +
                         decI64(v.xMax) + "," + decI64(v.yMax) + "]",
                     header.startOffset, info.index);
        }
    }

    // Infer / validate part kind.
    if (info.type == "scanlineimage") {
        part.kind = PartKind::Scanline;
    } else if (info.type == "tiledimage") {
        part.kind = PartKind::Tiled;
    } else if (info.type == "deepscanline") {
        part.kind = PartKind::DeepScanline;
        info.deep = true;
    } else if (info.type == "deeptile") {
        part.kind = PartKind::DeepTile;
        info.deep = true;
    } else if (part.tile.valid || flagTiled) {
        part.kind = flagDeep ? PartKind::DeepTile : PartKind::Tiled;
        info.tiled = part.tile.valid;
        info.deep = flagDeep;
    } else {
        part.kind = flagDeep ? PartKind::DeepScanline : PartKind::Scanline;
        info.deep = flagDeep;
    }
    if (part.kind == PartKind::Tiled || part.kind == PartKind::DeepTile) {
        info.tiled = true;
        if (!part.tile.valid) {
            sink.add(Severity::Error, Code::MissingRequiredAttribute,
                     "part " + std::to_string(info.index) +
                         " is tiled but has no valid 'tiles' descriptor",
                     header.startOffset, info.index);
        } else if (dataOk && !buildLevelGeometry(part)) {
            sink.add(Severity::Error, Code::ChunkCountOverflow,
                     "part " + std::to_string(info.index) +
                         " tiled level/tile count overflows",
                     header.startOffset, info.index);
        }
    }
}

// ---------------------------------------------------------------------------
// Chunk header inspection
// ---------------------------------------------------------------------------

struct ChunkHeader {
    std::int32_t partField = -1;
    std::int32_t y = 0;
    std::int32_t tileX = 0;
    std::int32_t tileY = 0;
    std::int32_t levelX = 0;
    std::int32_t levelY = 0;
    std::int32_t dataSize = 0;
    std::size_t prefixLength = 0;
    bool isTile = false;
};

bool readChunkHeader(const ByteReader& reader, std::uint64_t offset,
                    bool hasPartField, PartKind kind, Sink& sink,
                    int partIndex, int chunkIndex, ChunkHeader& chunk) {
    const std::size_t position = static_cast<std::size_t>(offset);
    chunk.isTile = kind == PartKind::Tiled || kind == PartKind::DeepTile;
    std::size_t needed = hasPartField ? 4 : 0;
    needed += chunk.isTile ? 20 : 8; // four coord ints + size, or y + size

    if (position > reader.size() || reader.size() - position < needed) {
        sink.add(Severity::Error, Code::ChunkHeaderTruncated,
                 "chunk " + std::to_string(chunkIndex) + " of part " +
                     std::to_string(partIndex) + " at offset " +
                     hexU64(offset) + " has a truncated header (need " +
                     std::to_string(needed) + " bytes)",
                 offset, partIndex, chunkIndex);
        return false;
    }

    std::size_t cursor = position;
    if (hasPartField) {
        reader.readI32(cursor, chunk.partField);
        cursor += 4;
    }
    if (chunk.isTile) {
        reader.readI32(cursor, chunk.tileX);     cursor += 4;
        reader.readI32(cursor, chunk.tileY);     cursor += 4;
        reader.readI32(cursor, chunk.levelX);     cursor += 4;
        reader.readI32(cursor, chunk.levelY);     cursor += 4;
        reader.readI32(cursor, chunk.dataSize);  cursor += 4;
    } else {
        reader.readI32(cursor, chunk.y);          cursor += 4;
        reader.readI32(cursor, chunk.dataSize);   cursor += 4;
    }
    chunk.prefixLength = needed;
    return true;
}

/// Conservative upper bound on the uncompressed byte footprint of one chunk,
/// derived purely from header geometry and channel layout. Never under-counts.
std::uint64_t chunkUncompressedBound(const PartState& part,
                                     const ChunkHeader& chunk) {
    if (part.channelList.channels.empty()) return 0;
    std::uint64_t bound = 0;

    if (!chunk.isTile) {
        for (const ChannelInfo& channel : part.channelList.channels) {
            std::uint64_t samplesX = 0;
            if (!ceilDivU64(part.info.width,
                            static_cast<std::uint64_t>(channel.xSampling),
                            samplesX)) {
                return std::numeric_limits<std::uint64_t>::max();
            }
            std::uint64_t bytes = 0;
            if (!checkedMulU64(channel.bytesPerPixel, samplesX, bytes)) {
                return std::numeric_limits<std::uint64_t>::max();
            }
            if (bound > std::numeric_limits<std::uint64_t>::max() - bytes) {
                return std::numeric_limits<std::uint64_t>::max();
            }
            bound += bytes;
        }
        return bound;
    }

    const LevelGeometry* level = findLevel(part, chunk.levelX, chunk.levelY);
    std::uint64_t levelWidth = level ? level->width
                                    : levelDimension(part.info.width,
                                                     chunk.levelX < 0 ? 0
                                                                     : chunk.levelX);
    std::uint64_t levelHeight = level ? level->height
                                      : levelDimension(part.info.height,
                                                       chunk.levelY < 0 ? 0
                                                                        : chunk.levelY);
    const std::uint64_t tileWidthDesc =
        static_cast<std::uint64_t>(part.tile.xSize > 0 ? part.tile.xSize : 1);
    const std::uint64_t tileHeightDesc =
        static_cast<std::uint64_t>(part.tile.ySize > 0 ? part.tile.ySize : 1);
    const std::uint64_t originX =
        chunk.tileX > 0 ? static_cast<std::uint64_t>(chunk.tileX) *
                              tileWidthDesc
                        : 0;
    const std::uint64_t originY =
        chunk.tileY > 0 ? static_cast<std::uint64_t>(chunk.tileY) *
                              tileHeightDesc
                        : 0;
    const std::uint64_t tileWidth =
        originX < levelWidth ? std::min(tileWidthDesc, levelWidth - originX)
                             : 0;
    const std::uint64_t tileHeight =
        originY < levelHeight ? std::min(tileHeightDesc, levelHeight - originY)
                              : 0;

    for (const ChannelInfo& channel : part.channelList.channels) {
        std::uint64_t samplesX = 0;
        std::uint64_t samplesY = 0;
        if (!ceilDivU64(tileWidth,
                        static_cast<std::uint64_t>(channel.xSampling),
                        samplesX) ||
            !ceilDivU64(tileHeight,
                        static_cast<std::uint64_t>(channel.ySampling),
                        samplesY)) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        std::uint64_t samples = 0;
        std::uint64_t bytes = 0;
        if (!checkedMulU64(samplesX, samplesY, samples) ||
            !checkedMulU64(channel.bytesPerPixel, samples, bytes)) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        if (bound > std::numeric_limits<std::uint64_t>::max() - bytes) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        bound += bytes;
    }
    return bound;
}

void validateChunkCoordinates(const PartState& part, std::uint64_t tableIndex,
                             std::uint64_t offset, const ChunkHeader& chunk,
                             Sink& sink) {
    const int partIndex = part.info.index;
    const int chunkIndex = static_cast<int>(tableIndex);

    if (!chunk.isTile) {
        const std::int64_t yMin = part.info.dataWindow.yMin;
        const std::int64_t yMax = part.info.dataWindow.yMax;
        if (chunk.y < yMin || chunk.y > yMax) {
            sink.add(Severity::Warning, Code::ScanlineCoordinateOutOfRange,
                     "part " + std::to_string(partIndex) + " scanline chunk " +
                         std::to_string(chunkIndex) + " at offset " +
                         hexU64(offset) + " has y=" +
                         std::to_string(chunk.y) + " outside dataWindow y [" +
                         std::to_string(yMin) + "," +
                         std::to_string(yMax) + "]",
                     offset, partIndex, chunkIndex);
        }
        // The offset table is indexed by y - yMin in the canonical layout.
        const std::int64_t expectedY =
            yMin + static_cast<std::int64_t>(tableIndex);
        if (chunk.y != expectedY) {
            sink.add(Severity::Warning,
                     Code::ScanlineCoordinateSequenceMismatch,
                     "part " + std::to_string(partIndex) + " table entry " +
                         std::to_string(chunkIndex) + " expects chunk y=" +
                         std::to_string(expectedY) + " but header says y=" +
                         std::to_string(chunk.y),
                     offset, partIndex, chunkIndex);
        }
        return;
    }

    if (chunk.tileX < 0 || chunk.tileY < 0 || chunk.levelX < 0 ||
        chunk.levelY < 0) {
        sink.add(Severity::Warning, Code::TileCoordinateOutOfRange,
                 "part " + std::to_string(partIndex) + " tile chunk " +
                     std::to_string(chunkIndex) + " at offset " +
                     hexU64(offset) + " has negative coordinates (" +
                     std::to_string(chunk.tileX) + "," +
                     std::to_string(chunk.tileY) + "," +
                     std::to_string(chunk.levelX) + "," +
                     std::to_string(chunk.levelY) + ")",
                 offset, partIndex, chunkIndex);
        return;
    }

    const LevelGeometry* level = findLevel(part, chunk.levelX, chunk.levelY);
    if (level == nullptr) {
        sink.add(Severity::Warning, Code::TileCoordinateOutOfRange,
                 "part " + std::to_string(partIndex) + " tile chunk " +
                     std::to_string(chunkIndex) + " references level (" +
                     std::to_string(chunk.levelX) + "," +
                     std::to_string(chunk.levelY) +
                     ") which is not defined by the tile descriptor mode " +
                     std::to_string(part.tile.levelMode),
                 offset, partIndex, chunkIndex);
        return;
    }

    if (static_cast<std::uint64_t>(chunk.tileX) >= level->tilesX ||
        static_cast<std::uint64_t>(chunk.tileY) >= level->tilesY) {
        sink.add(Severity::Warning, Code::TileCoordinateOutOfRange,
                 "part " + std::to_string(partIndex) + " tile chunk " +
                     std::to_string(chunkIndex) + " coordinates (tx=" +
                     std::to_string(chunk.tileX) + ",ty=" +
                     std::to_string(chunk.tileY) + ") out of range for " +
                     "level (" + std::to_string(chunk.levelX) + "," +
                     std::to_string(chunk.levelY) + ") grid " +
                     std::to_string(level->tilesX) + "x" +
                     std::to_string(level->tilesY),
                 offset, partIndex, chunkIndex);
    }

    // Exact canonical index mapping is only enforced for the common
    // one-level layout (index = ty * tilesX + tx).
    if (part.tile.levelMode == kLevelOne && part.levels.size() == 1 &&
        level->tilesX > 0) {
        const std::uint64_t expectedTx = tableIndex % level->tilesX;
        const std::uint64_t expectedTy = tableIndex / level->tilesX;
        if (static_cast<std::uint64_t>(chunk.tileX) != expectedTx ||
            static_cast<std::uint64_t>(chunk.tileY) != expectedTy) {
            sink.add(Severity::Warning,
                     Code::TileCoordinateSequenceMismatch,
                     "part " + std::to_string(partIndex) + " table entry " +
                         std::to_string(chunkIndex) +
                         " expects tile (tx=" + std::to_string(expectedTx) +
                         ",ty=" + std::to_string(expectedTy) +
                         ") but header says (tx=" +
                         std::to_string(chunk.tileX) + ",ty=" +
                         std::to_string(chunk.tileY) + ")",
                     offset, partIndex, chunkIndex);
        }
    }
}

struct ChunkInterval {
    std::uint64_t start;
    std::uint64_t end;
    int partIndex;
    int chunkIndex;
};

} // namespace

// ---------------------------------------------------------------------------
// Main entry point
// ---------------------------------------------------------------------------

Report scanBytes(const std::uint8_t* data, std::size_t size,
                 const Config& config) {
    Report report;
    report.fileSize = size;
    Sink sink(report, config);
    ByteReader reader(data, size);

    if (size > config.maxFileSize) {
        sink.add(Severity::Error, Code::FileTooLarge,
                 "input size " + std::to_string(size) + " exceeds limit " +
                     std::to_string(config.maxFileSize),
                 0);
    }

    if (size < 4) {
        sink.add(Severity::Error, Code::FileTooShort,
                 "file is empty or shorter than the 4-byte magic number", 0);
        return report;
    }
    if (std::memcmp(data, kMagicBytes, sizeof(kMagicBytes)) != 0) {
        std::string actual;
        char hex[16];
        for (int i = 0; i < 4; ++i) {
            std::snprintf(hex, sizeof(hex), "%02X ", data[i]);
            actual += hex;
        }
        sink.add(Severity::Error, Code::MagicMismatch,
                 "bad OpenEXR magic: found " + actual +
                     "expected 76 2F 31 01 (little-endian 0x01312F76)",
                 0);
        return report;
    }
    report.magicValid = true;

    if (size < 8) {
        sink.add(Severity::Error, Code::FileTooShort,
                 "magic number is valid but the 4-byte version field is "
                 "truncated",
                 4);
        return report;
    }

    std::uint32_t versionField = 0;
    reader.readU32(4, versionField);
    report.versionField = versionField;
    report.versionNumber = versionField & kVersionNumberMask;
    report.flags = versionField & ~kVersionNumberMask;

    if (report.versionNumber != kCurrentFormatVersion) {
        sink.add(Severity::Error, Code::UnsupportedFileVersion,
                 "OpenEXR format version number is " +
                     std::to_string(report.versionNumber) +
                     " but this detector supports version " +
                     std::to_string(kCurrentFormatVersion),
                 4);
    }

    const std::uint32_t unknownFlags = report.flags & ~kKnownFlags;
    if (unknownFlags != 0) {
        sink.add(config.rejectUnknownVersionFlags ? Severity::Error
                                                 : Severity::Warning,
                 Code::UnknownVersionFlag,
                 "version field contains reserved/unknown flag bits " +
                     hexU64(unknownFlags) + " (known mask 0x" +
                     std::to_string(kKnownFlags) + ")",
                 4);
    }

    const bool flagMulti = (report.flags & kFlagMultiPart) != 0;
    const bool flagDeep = (report.flags & kFlagDeep) != 0;
    const bool flagTiled = (report.flags & kFlagTiled) != 0;
    const bool flagNonImage = (report.flags & kFlagNonImage) != 0;

    // Parse the first (and, for single-part files, only) header.
    HeaderData firstHeader;
    if (!parseHeader(reader, 8, config, sink, 0, firstHeader)) {
        return report; // diagnostic already emitted
    }
    if (firstHeader.attributes.empty() && firstHeader.endOffset == 8) {
        sink.add(Severity::Error, Code::MissingRequiredAttribute,
                 "header at offset 8 is immediately terminated (empty "
                 "attribute list)",
                 8);
        return report;
    }

    std::vector<HeaderData> headers;
    std::size_t sectionEnd = firstHeader.endOffset;
    bool multiFraming = false;

    if (flagMulti) {
        headers.push_back(std::move(firstHeader));
        std::size_t position = headers[0].endOffset;
        bool framingComplete = false;

        while (!framingComplete) {
            if (position >= size) {
                sink.add(Severity::Error,
                         Code::MultiPartHeaderTerminatorMissing,
                         "MULTI_PART flag set but the header component is "
                         "truncated before its extra end-of-header NUL",
                         position, static_cast<int>(headers.size()));
                break;
            }
            if (data[position] == 0) {
                ++position; // consume the extra header-component terminator
                sectionEnd = position;
                multiFraming = true;
                framingComplete = true;
                break;
            }
            if (headers.size() >= config.maxPartCount) {
                sink.add(Severity::Error, Code::VersionFlagConflict,
                         "MULTI_PART flag set but header section exceeds "
                         "maxPartCount=" +
                             std::to_string(config.maxPartCount),
                         position);
                break;
            }
            HeaderData nextHeader;
            const int partIndex = static_cast<int>(headers.size());
            if (!parseHeader(reader, position, config, sink, partIndex,
                             nextHeader)) {
                break;
            }
            headers.push_back(std::move(nextHeader));
            position = headers.back().endOffset;
        }

        // A terminated header list is accepted as a real multi-part section
        // only when it has at least two headers and every candidate header
        // carries a non-empty 'name' marker. Otherwise the bytes following
        // the first header are likely an offset table / chunk data being
        // misread as headers (the "single-part layout with MULTI_PART flag"
        // attack). Report the flag/structure conflict and re-analyze the
        // first header as a single-part file.
        bool validMultiSection = multiFraming && headers.size() >= 2;
        if (validMultiSection) {
            for (const HeaderData& candidate : headers) {
                const Attribute* nameAttribute =
                    findAttribute(candidate, "name");
                if (nameAttribute == nullptr ||
                    stringAttributeValue(*nameAttribute).empty()) {
                    validMultiSection = false;
                    break;
                }
            }
        }

        if (validMultiSection) {
            if (flagTiled) {
                sink.add(Severity::Warning, Code::VersionFlagConflict,
                         "TILED flag (0x200) is set together with MULTI_PART "
                         "(0x1000); tiling is normally declared per part via "
                         "the 'tiles'/'type' attributes",
                         4);
            }
        } else {
            sink.add(Severity::Error, Code::VersionFlagConflict,
                     std::string("version field declares MULTI_PART "
                                 "(0x1000) but the header section is not a "
                                 "valid multi-part list") +
                         (multiFraming
                              ? " (terminator found but one or more part "
                                "headers lack a non-empty 'name' attribute)"
                              : " (truncated or malformed header list "
                                "before the extra terminator)") +
                         "; re-analyzing the first header as a single-part "
                         "file",
                     4);
            headers.resize(1);
            sectionEnd = headers[0].endOffset;
            multiFraming = false;
        }
    } else {
        headers.push_back(std::move(firstHeader));

        // Reverse conflict: a flag-clear file that nonetheless carries the
        // multipart-only 'name'/'chunkCount' markers and framing.
        const bool hasMultiMarkers =
            findAttribute(headers[0], "chunkCount") != nullptr ||
            findAttribute(headers[0], "name") != nullptr;
        if (hasMultiMarkers) {
            std::size_t position = headers[0].endOffset;
            std::vector<HeaderData> extraHeaders;
            bool detected = false;
            while (true) {
                if (position >= size) break;
                if (data[position] == 0) {
                    ++position;
                    sectionEnd = position;
                    multiFraming = true;
                    detected = true;
                    break;
                }
                if (headers.size() + extraHeaders.size() >=
                    config.maxPartCount) {
                    break;
                }
                HeaderData nextHeader;
                const int partIndex =
                    static_cast<int>(headers.size() + extraHeaders.size());
                if (!parseHeader(reader, position, config, sink, partIndex,
                                 nextHeader)) {
                    break;
                }
                extraHeaders.push_back(std::move(nextHeader));
                position = extraHeaders.back().endOffset;
            }
            if (detected) {
                sink.add(Severity::Error, Code::VersionFlagConflict,
                         "multi-part header framing and per-part 'name'/"
                         "'chunkCount' attributes detected but the "
                         "MULTI_PART flag (0x1000) is clear",
                         4);
                for (HeaderData& header : extraHeaders) {
                    headers.push_back(std::move(header));
                }
            } else {
                sink.add(Severity::Warning, Code::VersionFlagConflict,
                         "header contains multipart-only 'name'/'chunkCount' "
                         "attributes but MULTI_PART flag is clear and no "
                         "multi-part terminator was found",
                         headers[0].endOffset);
            }
        } else if (sectionEnd < size && data[sectionEnd] == 0) {
            sink.add(Severity::Warning, Code::VersionFlagConflict,
                     "an extra NUL byte immediately follows the single-part "
                     "header; this resembles multi-part header framing with "
                     "the MULTI_PART flag missing",
                     sectionEnd);
        }
    }

    // Resolve every part's attributes and geometry.
    std::vector<PartState> parts;
    parts.reserve(headers.size());
    for (std::size_t i = 0; i < headers.size(); ++i) {
        PartState part;
        part.info.index = static_cast<int>(i);
        part.header = &headers[i];
        resolvePart(part, config, sink, multiFraming, report.flags);
        parts.push_back(std::move(part));
    }

    // Cross-part flag/structure consistency.
    if (flagDeep) {
        bool anyDeep = false;
        for (const PartState& part : parts) {
            if (part.kind == PartKind::DeepScanline ||
                part.kind == PartKind::DeepTile) {
                anyDeep = true;
            }
        }
        if (!anyDeep) {
            sink.add(Severity::Error, Code::DeepFlagWithoutDeepPart,
                     "DEEP_DATA flag (0x2000) is set but no part has type "
                     "'deepscanline' or 'deeptile'",
                     4);
        }
    } else {
        for (const PartState& part : parts) {
            if (part.kind == PartKind::DeepScanline ||
                part.kind == PartKind::DeepTile) {
                sink.add(Severity::Error, Code::DeepPartWithoutDeepFlag,
                         "part " + std::to_string(part.info.index) +
                             " declares deep type '" + part.info.type +
                             "' but DEEP_DATA flag (0x2000) is clear",
                         4, part.info.index);
            }
        }
    }

    if (flagTiled && !flagMulti && parts.size() == 1) {
        const PartState& part = parts.front();
        if (part.kind == PartKind::Scanline ||
            part.kind == PartKind::DeepScanline) {
            sink.add(Severity::Error, Code::VersionFlagConflict,
                     "TILED flag (0x200) is set but the single part is a "
                     "scanline image (no valid 'tiles' descriptor)",
                     4);
        }
    }
    if (!flagTiled && !flagMulti && parts.size() == 1) {
        const PartState& part = parts.front();
        if (part.kind == PartKind::Tiled || part.kind == PartKind::DeepTile) {
            sink.add(Severity::Error, Code::VersionFlagConflict,
                     "the single part is tiled ('tiles' descriptor/type "
                     "present) but the TILED flag (0x200) is clear",
                     4);
        }
    }
    if (flagNonImage) {
        bool anyChunkCount = false;
        for (const PartState& part : parts) {
            if (part.hasChunkCount) anyChunkCount = true;
        }
        if (!anyChunkCount) {
            sink.add(Severity::Error,
                     Code::MultiPartMissingRequiredAttribute,
                     "NON_IMAGE flag (0x800) is set but no part carries the "
                     "required 'chunkCount' attribute",
                     4);
        }
    }

    // Duplicate part names in multi-part files.
    if (multiFraming || flagMulti) {
        std::set<std::string> partNames;
        for (const PartState& part : parts) {
            if (part.info.name.empty()) continue;
            if (!partNames.insert(part.info.name).second) {
                sink.add(Severity::Error, Code::PartNameDuplicate,
                         "duplicate multi-part name '" + part.info.name +
                             "' (part " +
                             std::to_string(part.info.index) + ")",
                         part.info.headerOffset, part.info.index);
            }
        }
    }

    // -----------------------------------------------------------------------
    // Chunk offset tables (one contiguous table per part, in part order).
    // -----------------------------------------------------------------------
    std::size_t tablePosition = sectionEnd;
    auto flushParts = [&]() {
        report.parts.clear();
        report.parts.reserve(parts.size());
        for (PartState& part : parts) {
            report.parts.push_back(std::move(part.info));
        }
    };
    for (PartState& part : parts) {
        std::uint64_t count = 0;
        if (part.hasChunkCount) {
            count = part.info.chunkCount; // negative already diagnosed
        } else {
            count = deriveChunkCount(part);
            part.info.chunkCount = count;
        }

        if (count > config.maxChunkCount) {
            sink.add(Severity::Error, Code::ChunkCountLimitExceeded,
                     "part " + std::to_string(part.info.index) +
                         " offset table has " + std::to_string(count) +
                         " entries, exceeding maxChunkCount=" +
                         std::to_string(config.maxChunkCount),
                     tablePosition, part.info.index);
            flushParts();
            return report;
        }

        std::uint64_t tableBytes = 0;
        if (!checkedMulU64(count, 8, tableBytes)) {
            sink.add(Severity::Error, Code::ChunkCountOverflow,
                     "part " + std::to_string(part.info.index) +
                         " offset table size overflows (count=" +
                         std::to_string(count) + ")",
                     tablePosition, part.info.index);
            flushParts();
            return report;
        }

        part.info.tableOffset = tablePosition;
        if (tablePosition > size || size - tablePosition < tableBytes) {
            sink.add(Severity::Error, Code::OffsetTableTruncated,
                     "part " + std::to_string(part.info.index) +
                         " chunk offset table at offset " +
                         std::to_string(tablePosition) + " needs " +
                         std::to_string(tableBytes) + " bytes (" +
                         std::to_string(count) + " entries) but the file "
                         "ends at " + std::to_string(size),
                     tablePosition, part.info.index);
            flushParts();
            return report;
        }

        part.offsets.resize(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            reader.readU64(tablePosition + static_cast<std::size_t>(i) * 8,
                            part.offsets[static_cast<std::size_t>(i)]);
        }
        tablePosition += static_cast<std::size_t>(tableBytes);
    }
    report.tablesParsed = true;
    const std::uint64_t tablesEnd = static_cast<std::uint64_t>(tablePosition);

    // -----------------------------------------------------------------------
    // Validate every offset and chunk header; collect in-bounds intervals.
    // -----------------------------------------------------------------------
    std::vector<ChunkInterval> intervals;
    intervals.reserve(
        static_cast<std::size_t>(std::min<std::uint64_t>(
            config.maxChunkCount, 1'000'000)));

    for (const PartState& part : parts) {
        const bool hasPartField = multiFraming;
        for (std::uint64_t i = 0; i < part.offsets.size(); ++i) {
            const std::uint64_t offset = part.offsets[static_cast<size_t>(i)];
            const int chunkIndex = static_cast<int>(i);
            const int partIndex = part.info.index;

            if (i > 0) {
                const std::uint64_t previous =
                    part.offsets[static_cast<size_t>(i - 1)];
                if (offset == previous) {
                    sink.add(Severity::Error, Code::OffsetEntryDuplicate,
                             "part " + std::to_string(partIndex) +
                                 " offset table entries " +
                                 std::to_string(chunkIndex - 1) + " and " +
                                 std::to_string(chunkIndex) +
                                 " both point to " + hexU64(offset),
                             offset, partIndex, chunkIndex);
                } else if (offset < previous) {
                    // DECREASING_Y scanline files may store rows in reverse
                    // physical order while the table is y-indexed ascending.
                    const bool reverseLineOrder =
                        part.kind == PartKind::Scanline &&
                        part.info.lineOrder == 1;
                    sink.add(reverseLineOrder ? Severity::Warning
                                              : Severity::Error,
                             Code::OffsetTableReversed,
                             "part " + std::to_string(partIndex) +
                                 " offset table is not monotonic at entry " +
                                 std::to_string(chunkIndex) + ": " +
                                 hexU64(previous) + " -> " + hexU64(offset) +
                                 (reverseLineOrder
                                      ? " (allowed for DECREASING_Y layout)"
                                      : " (offsets must increase with chunk "
                                        "index)"),
                             offset, partIndex, chunkIndex);
                }
            }

            if (offset >= size) {
                sink.add(Severity::Error, Code::OffsetOutOfBounds,
                         "part " + std::to_string(partIndex) +
                             " chunk " + std::to_string(chunkIndex) +
                             " offset " + hexU64(offset) +
                             " is beyond end of file (" +
                             std::to_string(size) + " bytes)",
                         offset, partIndex, chunkIndex);
                continue;
            }
            if (offset < tablesEnd) {
                sink.add(Severity::Error, Code::OffsetPointsBeforeTables,
                         "part " + std::to_string(partIndex) +
                             " chunk " + std::to_string(chunkIndex) +
                             " offset " + hexU64(offset) +
                             " points into the header/offset-table region "
                             "(tables end at " + hexU64(tablesEnd) + ")",
                         offset, partIndex, chunkIndex);
            }

            if (!config.enableChunkChecks) continue;

            ChunkHeader chunk;
            if (!readChunkHeader(reader, offset, hasPartField, part.kind,
                                 sink, partIndex, chunkIndex, chunk)) {
                continue;
            }

            if (hasPartField && chunk.partField != partIndex) {
                sink.add(Severity::Error, Code::ChunkPartIndexMismatch,
                         "chunk at offset " + hexU64(offset) +
                             " declares part number " +
                             std::to_string(chunk.partField) +
                             " but its offset table belongs to part " +
                             std::to_string(partIndex),
                         offset, partIndex, chunkIndex);
            }

            validateChunkCoordinates(part, i, offset, chunk, sink);

            if (chunk.dataSize < 0) {
                sink.add(Severity::Error, Code::ChunkSizeNegative,
                         "part " + std::to_string(partIndex) + " chunk " +
                             std::to_string(chunkIndex) + " at offset " +
                             hexU64(offset) + " declares negative data size " +
                             std::to_string(chunk.dataSize),
                         offset, partIndex, chunkIndex);
                continue;
            }

            const std::uint64_t chunkEnd =
                offset + chunk.prefixLength +
                static_cast<std::uint64_t>(chunk.dataSize);
            if (chunkEnd > size) {
                sink.add(Severity::Error, Code::ChunkDataOutOfBounds,
                         "part " + std::to_string(partIndex) + " chunk " +
                             std::to_string(chunkIndex) + " range [" +
                             hexU64(offset) + "," + hexU64(chunkEnd) +
                             ") exceeds file size " + std::to_string(size) +
                             " (declared dataSize=" +
                             std::to_string(chunk.dataSize) + ")",
                         offset, partIndex, chunkIndex);
                continue;
            }

            intervals.push_back(
                ChunkInterval{offset, chunkEnd, partIndex, chunkIndex});

            const std::uint64_t bound = chunkUncompressedBound(part, chunk);
            if (bound > config.maxChunkUncompressedBytes) {
                sink.add(Severity::Warning,
                         Code::ChunkDecompressedSizeTooLarge,
                         "part " + std::to_string(partIndex) + " chunk " +
                             std::to_string(chunkIndex) +
                             " geometry implies up to " + std::to_string(bound) +
                             " uncompressed bytes, exceeding per-chunk limit " +
                             std::to_string(config.maxChunkUncompressedBytes) +
                             " (decompression amplification risk)",
                         offset, partIndex, chunkIndex);
            }
            if (part.info.compression == 0 &&
                static_cast<std::uint64_t>(chunk.dataSize) > bound) {
                sink.add(Severity::Warning,
                         Code::ChunkDeclaredSizeInconsistent,
                         "part " + std::to_string(partIndex) + " raw chunk " +
                             std::to_string(chunkIndex) + " declares " +
                             std::to_string(chunk.dataSize) +
                             " payload bytes but geometry allows at most " +
                             std::to_string(bound),
                         offset, partIndex, chunkIndex);
            }
        }
    }

    // -----------------------------------------------------------------------
    // Overlap detection over all in-bounds chunk intervals (all parts).
    // -----------------------------------------------------------------------
    std::sort(intervals.begin(), intervals.end(),
              [](const ChunkInterval& a, const ChunkInterval& b) {
                  if (a.start != b.start) return a.start < b.start;
                  return a.end < b.end;
              });

    std::uint64_t maxEnd = 0;
    const ChunkInterval* owner = nullptr;
    for (const ChunkInterval& interval : intervals) {
        if (owner != nullptr && interval.start < maxEnd) {
            sink.add(Severity::Error, Code::ChunkRangeOverlap,
                     "chunk data ranges overlap: part " +
                         std::to_string(owner->partIndex) + "#" +
                         std::to_string(owner->chunkIndex) + " [" +
                         hexU64(owner->start) + "," + hexU64(owner->end) +
                         ") vs part " +
                         std::to_string(interval.partIndex) + "#" +
                         std::to_string(interval.chunkIndex) + " [" +
                         hexU64(interval.start) + "," +
                         hexU64(interval.end) + ") - overlapping offset "
                         "tables can drive out-of-bounds heap access",
                     interval.start, interval.partIndex,
                     interval.chunkIndex);
        }
        if (interval.end > maxEnd) {
            maxEnd = interval.end;
            owner = &interval;
        }
    }

    flushParts();
    return report;
}

} // namespace openexr_guard
