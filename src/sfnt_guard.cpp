#include "sfntguard/sfnt_guard.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace sfntguard {
namespace {

constexpr std::uint32_t kTagHead = 0x68656164u;     // 'head'
constexpr std::uint32_t kTagMaxp = 0x6D617870u;     // 'maxp'
constexpr std::uint32_t kTagLoca = 0x6C6F6361u;     // 'loca'
constexpr std::uint32_t kTagGlyf = 0x676C7966u;     // 'glyf'
constexpr std::uint32_t kTagCff2 = 0x43464632u;     // 'CFF2'
constexpr std::uint32_t kTagCff1 = 0x43464620u;     // 'CFF '
constexpr std::uint32_t kSfntTrueType = 0x00010000u;
constexpr std::uint32_t kSfntOtto = 0x4F54544Fu;     // 'OTTO'
constexpr std::uint32_t kSfntTrue = 0x74727565u;     // 'true'
constexpr std::uint32_t kChecksumMagic = 0xB1B0AFBAu;

struct TableRecord {
    std::uint32_t tag = 0;
    std::uint32_t checksum = 0;
    std::size_t offset = 0;
    std::uint32_t length = 0;
};

struct ByteRange {
    std::size_t begin = 0;
    std::size_t end = 0;

    std::size_t size() const { return end - begin; }
};

class Context {
public:
    Context(const std::uint8_t* bytes, std::size_t byteCount, const SfntGuardConfig& settings)
        : data(bytes), size(byteCount), config(settings) {}

    const std::uint8_t* data;
    std::size_t size;
    SfntGuardConfig config;
    SfntAnalysisResult issues;

    bool has_range(std::size_t offset, std::size_t length) const {
        return offset <= size && length <= size - offset;
    }

    std::uint8_t u8(std::size_t offset) const { return data[offset]; }

    std::uint16_t u16(std::size_t offset) const {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[offset]) << 8) |
            static_cast<std::uint16_t>(data[offset + 1]));
    }

    std::uint32_t u32(std::size_t offset) const {
        return (static_cast<std::uint32_t>(data[offset]) << 24) |
               (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 8) |
               static_cast<std::uint32_t>(data[offset + 3]);
    }

    std::int16_t s16(std::size_t offset) const {
        return static_cast<std::int16_t>(u16(offset));
    }

    std::int32_t s32(std::size_t offset) const {
        return static_cast<std::int32_t>(u32(offset));
    }

    void issue(SfntIssueCode code, std::size_t offset, std::uint32_t tag,
               std::string message, SfntIssueSeverity severity = SfntIssueSeverity::Error) {
        const std::size_t effectiveLimit =
            config.maxIssues == 0 ? 1u : config.maxIssues;
        if (issues.size() >= effectiveLimit) {
            if (!limit_issue_added_) {
                SfntIssue limitIssue;
                limitIssue.code = SfntIssueCode::TooManyIssues;
                limitIssue.severity = SfntIssueSeverity::Warning;
                limitIssue.offset = offset;
                limitIssue.tableTag = tag;
                limitIssue.message = "additional issues were suppressed by maxIssues";
                issues.push_back(std::move(limitIssue));
                limit_issue_added_ = true;
            }
            return;
        }
        SfntIssue issue;
        issue.code = code;
        issue.severity = severity;
        issue.offset = static_cast<std::uint64_t>(offset);
        issue.tableTag = tag;
        issue.message = std::move(message);
        issues.push_back(std::move(issue));
    }

private:
    bool limit_issue_added_ = false;
};

std::uint32_t checksum_range(const Context& context, std::size_t offset, std::size_t length,
                             std::size_t zeroBegin = 0, std::size_t zeroLength = 0) {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < length; i += 4) {
        std::uint32_t word = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            const std::size_t at = offset + i + j;
            std::uint8_t byte = 0;
            if (i + j < length) {
                const bool zeroed =
                    zeroLength != 0 && at >= zeroBegin && at - zeroBegin < zeroLength;
                if (!zeroed) {
                    byte = context.data[at];
                }
            }
            word = (word << 8) | static_cast<std::uint32_t>(byte);
        }
        sum += word;
    }
    return sum;
}

const TableRecord* find_table(const std::vector<TableRecord>& tables, std::uint32_t tag) {
    for (const TableRecord& table : tables) {
        if (table.tag == tag) {
            return &table;
        }
    }
    return nullptr;
}

std::uint32_t highest_power_of_two(std::uint32_t value) {
    std::uint32_t power = 1;
    while (power <= value / 2) {
        power *= 2;
    }
    return power;
}

void report_missing_table(Context& context, std::uint32_t tag, const char* reason) {
    context.issue(SfntIssueCode::MissingRequiredTable, 0, tag,
                  std::string("required table '") + table_tag_string(tag) +
                      "' is missing for " + reason);
}

void audit_directory(Context& context, std::vector<TableRecord>& tables,
                     std::uint32_t version, bool& structurally_sound) {
    if (context.size < 12) {
        context.issue(SfntIssueCode::TruncatedSfntHeader, 0, 0,
                      "input is too short for a 12-byte SFNT offset table");
        return;
    }

    if (version != kSfntTrueType && version != kSfntOtto && version != kSfntTrue) {
        context.issue(SfntIssueCode::UnsupportedSfntVersion, 0, 0,
                      "sfntVersion is not 0x00010000, OTTO, or true");
    }

    const std::uint16_t numTables = context.u16(4);
    const std::uint16_t searchRange = context.u16(6);
    const std::uint16_t entrySelector = context.u16(8);
    const std::uint16_t rangeShift = context.u16(10);

    if (numTables == 0 || numTables > context.config.maxTables) {
        context.issue(SfntIssueCode::InvalidNumTables, 4, 0,
                      "numTables is zero or above the configured host limit");
    }

    if (numTables != 0) {
        const std::uint32_t power = highest_power_of_two(numTables);
        const std::uint32_t expectedSearchRange = power * 16u;
        std::uint32_t selector = 0;
        for (std::uint32_t n = power; n > 1; n /= 2) {
            ++selector;
        }
        const std::uint32_t directoryBytes = static_cast<std::uint32_t>(numTables) * 16u;
        const std::uint32_t expectedRangeShift = directoryBytes - expectedSearchRange;
        if (expectedSearchRange > 0xFFFFu || expectedRangeShift > 0xFFFFu ||
            searchRange != expectedSearchRange || entrySelector != selector ||
            rangeShift != expectedRangeShift) {
            context.issue(SfntIssueCode::InvalidSearchParameters, 6, 0,
                          "searchRange/entrySelector/rangeShift are inconsistent with numTables");
        }
    }

    const std::size_t directoryLength = static_cast<std::size_t>(numTables) * 16u;
    if (!context.has_range(12, directoryLength)) {
        context.issue(SfntIssueCode::TruncatedTableDirectory, 12, 0,
                      "SFNT table directory extends beyond the input");
        structurally_sound = false;
        return;
    }

    tables.clear();
    tables.reserve(numTables);
    for (std::uint16_t i = 0; i < numTables; ++i) {
        const std::size_t at = 12 + static_cast<std::size_t>(i) * 16u;
        TableRecord record;
        record.tag = context.u32(at);
        record.checksum = context.u32(at + 4);
        record.offset = static_cast<std::size_t>(context.u32(at + 8));
        record.length = context.u32(at + 12);
        tables.push_back(record);
    }

    for (std::size_t i = 0; i < tables.size(); ++i) {
        if ((tables[i].offset & 3u) != 0) {
            context.issue(SfntIssueCode::TableOffsetMisaligned, tables[i].offset, tables[i].tag,
                          "table offset is not 4-byte aligned");
            structurally_sound = false;
        }
        if (!context.has_range(tables[i].offset, tables[i].length)) {
            context.issue(SfntIssueCode::TableOutOfBounds, tables[i].offset, tables[i].tag,
                          "table range overflows or extends beyond the input");
            structurally_sound = false;
        }
        if (i > 0 && tables[i - 1].tag >= tables[i].tag) {
            const bool duplicate = tables[i - 1].tag == tables[i].tag;
            context.issue(duplicate ? SfntIssueCode::DuplicateTableTag
                                    : SfntIssueCode::UnsortedTableTags,
                          tables[i].offset, tables[i].tag,
                          duplicate ? "table tag is duplicated"
                                    : "table directory tags are not strictly ascending");
            structurally_sound = false;
        }
    }

    std::vector<std::size_t> occupied;
    occupied.reserve(tables.size());
    for (std::size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].length != 0 && context.has_range(tables[i].offset, tables[i].length)) {
            occupied.push_back(i);
        }
    }
    std::sort(occupied.begin(), occupied.end(), [&tables](std::size_t lhs, std::size_t rhs) {
        if (tables[lhs].offset != tables[rhs].offset) {
            return tables[lhs].offset < tables[rhs].offset;
        }
        return tables[lhs].length < tables[rhs].length;
    });
    for (std::size_t i = 1; i < occupied.size(); ++i) {
        const TableRecord& previous = tables[occupied[i - 1]];
        const TableRecord& current = tables[occupied[i]];
        if (previous.offset + previous.length > current.offset) {
            context.issue(SfntIssueCode::OverlappingTables, current.offset, current.tag,
                          "table '" + table_tag_string(previous.tag) + "' overlaps table '" +
                              table_tag_string(current.tag) + "'");
            structurally_sound = false;
        }
    }

    if (context.config.verifyTableChecksums) {
        for (const TableRecord& table : tables) {
            if (!context.has_range(table.offset, table.length)) {
                continue;
            }
            const std::size_t zeroBegin =
                table.tag == kTagHead && table.length >= 12 ? table.offset + 8 : 0;
            const std::size_t zeroLength =
                table.tag == kTagHead && table.length >= 12 ? 4 : 0;
            const std::uint32_t actual =
                checksum_range(context, table.offset, table.length, zeroBegin, zeroLength);
            if (actual != table.checksum) {
                context.issue(SfntIssueCode::TableChecksumMismatch, table.offset, table.tag,
                              "table checksum mismatch: stored 0x" +
                                  std::to_string(table.checksum) + ", computed 0x" +
                                  std::to_string(actual));
            }
        }
    }

    const TableRecord* head = find_table(tables, kTagHead);
    if (head != nullptr && context.has_range(head->offset, head->length)) {
        if (head->length < 12) {
            context.issue(SfntIssueCode::MalformedHead, head->offset, kTagHead,
                          "head table is shorter than checksumAdjustment");
        } else if (context.config.verifyFontChecksum) {
            const std::size_t adjustmentAt = head->offset + 8;
            const std::uint32_t storedAdjustment = context.u32(adjustmentAt);
            const std::uint32_t sumWithoutAdjustment =
                checksum_range(context, 0, context.size, adjustmentAt, 4);
            const std::uint32_t expectedAdjustment =
                kChecksumMagic - sumWithoutAdjustment;
            if (storedAdjustment != expectedAdjustment) {
                context.issue(SfntIssueCode::ChecksumAdjustmentMismatch, adjustmentAt, kTagHead,
                              "head.checksumAdjustment does not match the whole-font checksum");
            }
            const std::uint32_t wholeFontChecksum = checksum_range(context, 0, context.size);
            if (wholeFontChecksum != kChecksumMagic) {
                context.issue(SfntIssueCode::FontChecksumMismatch, 0, kTagHead,
                              "whole-font checksum does not equal 0xB1B0AFBA");
            }
        }
    }
}

}  // namespace

std::string table_tag_string(std::uint32_t tag) {
    std::string result(4, '?');
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t byte = static_cast<std::uint8_t>(tag >> (24 - i * 8));
        result[static_cast<std::size_t>(i)] =
            std::isprint(static_cast<unsigned char>(byte)) ? static_cast<char>(byte) : '?';
    }
    return result;
}

namespace {

void audit_true_type(Context& context, const std::vector<TableRecord>& tables) {
    const TableRecord* head = find_table(tables, kTagHead);
    const TableRecord* maxp = find_table(tables, kTagMaxp);
    const TableRecord* loca = find_table(tables, kTagLoca);
    const TableRecord* glyf = find_table(tables, kTagGlyf);

    if (head == nullptr || maxp == nullptr || loca == nullptr || glyf == nullptr) {
        return;
    }
    if (!context.has_range(head->offset, head->length) ||
        !context.has_range(maxp->offset, maxp->length) ||
        !context.has_range(loca->offset, loca->length) ||
        !context.has_range(glyf->offset, glyf->length)) {
        return;
    }
    if (head->length < 52 || maxp->length < 6) {
        context.issue(SfntIssueCode::MalformedHead, head->offset, kTagHead,
                      "head table is too short to contain indexToLocFormat");
        return;
    }

    const std::int16_t indexToLocFormat = context.s16(head->offset + 50);
    if (indexToLocFormat != 0 && indexToLocFormat != 1) {
        context.issue(SfntIssueCode::MalformedHead, head->offset + 50, kTagHead,
                      "head.indexToLocFormat must be 0 or 1");
        return;
    }

    const std::uint16_t numGlyphs = context.u16(maxp->offset + 4);
    if (numGlyphs == 0) {
        context.issue(SfntIssueCode::MalformedMaxp, maxp->offset + 4, kTagMaxp,
                      "maxp.numGlyphs is zero");
        return;
    }

    bool haveDeclaredDepth = false;
    std::uint32_t declaredDepth = 0;
    if (maxp->length >= 32) {
        declaredDepth = context.u16(maxp->offset + 30);
        haveDeclaredDepth = true;
    } else {
        context.issue(SfntIssueCode::MalformedMaxp, maxp->offset, kTagMaxp,
                      "TrueType maxp table does not contain maxComponentDepth");
    }

    const std::size_t entrySize = indexToLocFormat == 0 ? 2u : 4u;
    const std::uint64_t expectedLocaBytes =
        (static_cast<std::uint64_t>(numGlyphs) + 1u) * entrySize;
    if (expectedLocaBytes > std::numeric_limits<std::size_t>::max()) {
        context.issue(SfntIssueCode::MalformedLoca, loca->offset, kTagLoca,
                      "loca length arithmetic overflows");
        return;
    }
    if (static_cast<std::size_t>(expectedLocaBytes) != loca->length) {
        context.issue(SfntIssueCode::MalformedLoca, loca->offset, kTagLoca,
                      "loca table length does not equal (numGlyphs + 1) * entrySize");
        if (loca->length < expectedLocaBytes) {
            return;
        }
    }

    std::vector<std::uint32_t> offsets;
    offsets.reserve(static_cast<std::size_t>(numGlyphs) + 1u);
    for (std::uint32_t i = 0; i <= static_cast<std::uint32_t>(numGlyphs); ++i) {
        const std::size_t at = loca->offset + static_cast<std::size_t>(i) * entrySize;
        const std::uint32_t value =
            indexToLocFormat == 0 ? static_cast<std::uint32_t>(context.u16(at)) * 2u
                                  : context.u32(at);
        offsets.push_back(value);
    }

    bool locaConsistent = true;
    for (std::uint32_t i = 0; i < numGlyphs; ++i) {
        if (offsets[i] > offsets[i + 1]) {
            context.issue(SfntIssueCode::LocaOffsetNotMonotonic,
                          loca->offset + static_cast<std::size_t>(i + 1) * entrySize,
                          kTagLoca,
                          "loca offset for glyph " + std::to_string(i + 1) +
                              " is smaller than the previous offset");
            locaConsistent = false;
        }
        if (offsets[i] > glyf->length || offsets[i + 1] > glyf->length) {
            context.issue(SfntIssueCode::LocaOffsetOutOfBounds,
                          loca->offset + static_cast<std::size_t>(i + 1) * entrySize,
                          kTagLoca,
                          "loca offset exceeds the length of the glyf table");
            locaConsistent = false;
        }
    }
    if (!locaConsistent) {
        return;
    }

    std::vector<std::vector<std::uint32_t>> edges(numGlyphs);
    std::vector<bool> composite(numGlyphs, false);

    for (std::uint32_t glyph = 0; glyph < numGlyphs; ++glyph) {
        const std::uint32_t start = offsets[glyph];
        const std::uint32_t end = offsets[glyph + 1];
        if (start == end) {
            continue;
        }
        if (start > end || end > glyf->length) {
            locaConsistent = false;
            continue;
        }
        if (end - start < 10u) {
            context.issue(SfntIssueCode::GlyphHeaderOutOfBounds,
                          glyf->offset + start, kTagGlyf,
                          "glyph " + std::to_string(glyph) +
                              " is too short for a 10-byte glyph header");
            continue;
        }

        const std::size_t glyphBase = glyf->offset + start;
        const std::size_t glyphEnd = glyf->offset + end;
        const std::int16_t numberOfContours = context.s16(glyphBase);
        if (numberOfContours >= 0) {
            continue;
        }
        composite[glyph] = true;

        std::size_t cursor = glyphBase + 10u;
        std::uint16_t lastFlags = 0;
        bool moreComponents = true;
        while (moreComponents) {
            if (cursor > glyphEnd || glyphEnd - cursor < 4u) {
                context.issue(SfntIssueCode::MalformedGlyf, cursor, kTagGlyf,
                              "composite glyph " + std::to_string(glyph) +
                                  " has a truncated component record");
                break;
            }
            lastFlags = context.u16(cursor);
            const std::uint16_t componentGlyph = context.u16(cursor + 2);
            cursor += 4u;

            if (componentGlyph >= numGlyphs) {
                context.issue(SfntIssueCode::InvalidComponentIndex, cursor - 2u, kTagGlyf,
                              "composite glyph " + std::to_string(glyph) +
                                  " references glyph " + std::to_string(componentGlyph) +
                                  " outside maxp.numGlyphs");
            } else {
                edges[glyph].push_back(componentGlyph);
            }

            if ((lastFlags & 0x0001u) != 0) {
                cursor += 4u;
            } else {
                cursor += 2u;
            }
            if ((lastFlags & 0x0008u) != 0) {
                cursor += 2u;
            }
            if ((lastFlags & 0x0040u) != 0) {
                cursor += 4u;
            }
            if ((lastFlags & 0x0080u) != 0) {
                cursor += 8u;
            }
            if (cursor > glyphEnd) {
                context.issue(SfntIssueCode::MalformedGlyf, cursor, kTagGlyf,
                              "composite glyph " + std::to_string(glyph) +
                                  " component arguments exceed the glyph bounds");
                break;
            }
            moreComponents = (lastFlags & 0x0020u) != 0;
        }

        if ((lastFlags & 0x0100u) != 0) {
            if (cursor > glyphEnd || glyphEnd - cursor < 2u) {
                context.issue(SfntIssueCode::MalformedGlyf, cursor, kTagGlyf,
                              "composite glyph " + std::to_string(glyph) +
                                  " is missing its instruction length");
            } else {
                const std::uint16_t instructionLength = context.u16(cursor);
                cursor += 2u;
                if (instructionLength > glyphEnd - cursor) {
                    context.issue(SfntIssueCode::MalformedGlyf, cursor, kTagGlyf,
                                  "composite glyph " + std::to_string(glyph) +
                                      " instructions exceed the glyph bounds");
                }
            }
        }
    }

    std::vector<std::uint8_t> color(numGlyphs, 0);
    std::vector<std::uint32_t> height(numGlyphs, 0);
    struct Frame {
        std::uint32_t glyph;
        std::size_t nextEdge;
        std::uint32_t bestHeight;
    };

    std::vector<Frame> stack;
    stack.reserve(numGlyphs);
    bool anyComposite = false;
    for (const bool value : composite) {
        anyComposite = anyComposite || value;
    }

    for (std::uint32_t root = 0; root < numGlyphs; ++root) {
        if (color[root] != 0) {
            continue;
        }
        color[root] = 1;
        stack.push_back(Frame{root, 0, 0});
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.nextEdge < edges[frame.glyph].size()) {
                const std::uint32_t child = edges[frame.glyph][frame.nextEdge++];
                if (color[child] == 1) {
                    context.issue(SfntIssueCode::ComponentCycle, glyf->offset,
                                  kTagGlyf,
                                  "composite glyph cycle detected at glyph " +
                                      std::to_string(frame.glyph) + " -> " +
                                      std::to_string(child));
                } else if (color[child] == 0) {
                    color[child] = 1;
                    stack.push_back(Frame{child, 0, 0});
                } else {
                    frame.bestHeight =
                        std::max(frame.bestHeight, height[child] + 1u);
                }
                continue;
            }

            height[frame.glyph] = frame.bestHeight;
            color[frame.glyph] = 2;
            const std::uint32_t completedHeight = frame.bestHeight;
            stack.pop_back();
            if (!stack.empty()) {
                stack.back().bestHeight =
                    std::max(stack.back().bestHeight, completedHeight + 1u);
            }
        }
    }

    if (anyComposite) {
        std::uint32_t maximumDepth = 0;
        for (const std::uint32_t value : height) {
            maximumDepth = std::max(maximumDepth, value);
        }

        std::uint32_t allowedDepth =
            static_cast<std::uint32_t>(context.config.maxGlyphComponentDepth);
        if (haveDeclaredDepth) {
            allowedDepth = std::min(allowedDepth, declaredDepth);
        }
        if (maximumDepth > allowedDepth) {
            context.issue(SfntIssueCode::ComponentDepthExceeded, glyf->offset, kTagGlyf,
                          "composite component depth " + std::to_string(maximumDepth) +
                              " exceeds allowed depth " + std::to_string(allowedDepth));
        }
    }
}

struct CffIndex {
    bool valid = false;
    bool present = false;
    std::size_t next = 0;
    std::vector<ByteRange> items;
    std::size_t dataBegin = 0;
    std::size_t dataEnd = 0;
};

void read_variable_offset(const Context& context, std::size_t at, std::uint8_t width,
                          std::uint32_t& value) {
    value = 0;
    for (std::uint8_t i = 0; i < width; ++i) {
        value = (value << 8) | static_cast<std::uint32_t>(context.u8(at + i));
    }
}

bool parse_cff2_index(Context& context, std::size_t position, std::size_t limit,
                      const char* name, CffIndex& result) {
    result = CffIndex{};
    if (position > limit || limit - position < 4u) {
        context.issue(SfntIssueCode::MalformedCff2Index, position, kTagCff2,
                      std::string(name) + " INDEX header is truncated");
        return false;
    }

    const std::uint32_t count = context.u32(position);
    result.present = true;
    if (count > context.config.maxCffIndexEntries) {
        context.issue(SfntIssueCode::MalformedCff2Index, position, kTagCff2,
                      std::string(name) + " INDEX count exceeds the configured host limit");
        return false;
    }
    if (count == 0) {
        result.valid = true;
        result.next = position + 4u;
        result.dataBegin = result.dataEnd = result.next;
        return true;
    }

    if (limit - position < 5u) {
        context.issue(SfntIssueCode::MalformedCff2Index, position + 4u, kTagCff2,
                      std::string(name) + " INDEX is missing offSize");
        return false;
    }
    const std::uint8_t offSize = context.u8(position + 4u);
    if (offSize < 1u || offSize > 4u) {
        context.issue(SfntIssueCode::MalformedCff2Index, position + 4u, kTagCff2,
                      std::string(name) + " INDEX offSize must be in the range 1..4");
        return false;
    }

    const std::uint64_t offsetCount = static_cast<std::uint64_t>(count) + 1u;
    const std::uint64_t offsetBytes = offsetCount * offSize;
    const std::uint64_t available = static_cast<std::uint64_t>(limit - (position + 5u));
    if (offsetBytes > available) {
        context.issue(SfntIssueCode::MalformedCff2Index, position + 5u, kTagCff2,
                      std::string(name) + " INDEX offset array is truncated");
        return false;
    }

    const std::size_t offsetsAt = position + 5u;
    const std::size_t dataBegin =
        offsetsAt + static_cast<std::size_t>(offsetBytes);
    std::uint32_t previous = 0;
    bool first = true;
    for (std::uint64_t i = 0; i < offsetCount; ++i) {
        std::uint32_t offset = 0;
        read_variable_offset(context,
                             offsetsAt + static_cast<std::size_t>(i) * offSize,
                             offSize, offset);
        if (first) {
            if (offset != 1u) {
                context.issue(SfntIssueCode::MalformedCff2Index, offsetsAt, kTagCff2,
                              std::string(name) +
                                  " INDEX first offset must be 1");
                return false;
            }
            first = false;
        } else if (offset < previous) {
            context.issue(SfntIssueCode::MalformedCff2Index,
                          offsetsAt + static_cast<std::size_t>(i) * offSize,
                          kTagCff2,
                          std::string(name) +
                              " INDEX offsets must be monotonically increasing");
            return false;
        }
        previous = offset;
    }

    if (previous == 0u) {
        return false;
    }
    const std::uint64_t dataBytes = static_cast<std::uint64_t>(previous) - 1u;
    if (dataBytes > static_cast<std::uint64_t>(limit - dataBegin)) {
        context.issue(SfntIssueCode::MalformedCff2Index, dataBegin, kTagCff2,
                      std::string(name) + " INDEX data extends beyond its container");
        return false;
    }

    result.items.reserve(static_cast<std::size_t>(count));
    std::uint64_t itemOffset = 1;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t nextOffset = 0;
        read_variable_offset(
            context, offsetsAt + static_cast<std::size_t>(i + 1u) * offSize,
            offSize, nextOffset);
        const std::size_t begin =
            dataBegin + static_cast<std::size_t>(itemOffset - 1u);
        const std::size_t end =
            dataBegin + static_cast<std::size_t>(nextOffset - 1u);
        result.items.push_back(ByteRange{begin, end});
        itemOffset = nextOffset;
    }

    result.valid = true;
    result.dataBegin = dataBegin;
    result.dataEnd = dataBegin + static_cast<std::size_t>(dataBytes);
    result.next = result.dataEnd;
    return true;
}

struct DictEntry {
    std::uint16_t opcode = 0;
    std::size_t offset = 0;
    std::vector<double> operands;
};

bool read_dict_number(const Context& context, std::size_t& cursor, std::size_t end,
                      double& value) {
    if (cursor >= end) {
        return false;
    }
    const std::uint8_t b0 = context.u8(cursor++);
    if (b0 >= 32u && b0 <= 246u) {
        value = static_cast<double>(static_cast<int>(b0) - 139);
        return true;
    }
    if (b0 >= 247u && b0 <= 250u) {
        if (cursor >= end) {
            return false;
        }
        const std::uint8_t b1 = context.u8(cursor++);
        value = static_cast<double>((static_cast<int>(b0) - 247) * 256 +
                                    static_cast<int>(b1) + 108);
        return true;
    }
    if (b0 >= 251u && b0 <= 254u) {
        if (cursor >= end) {
            return false;
        }
        const std::uint8_t b1 = context.u8(cursor++);
        value = static_cast<double>(-(static_cast<int>(b0) - 251) * 256 -
                                    static_cast<int>(b1) - 108);
        return true;
    }
    if (b0 == 28u) {
        if (end - cursor < 2u) {
            return false;
        }
        value = static_cast<double>(context.s16(cursor));
        cursor += 2u;
        return true;
    }
    if (b0 == 29u) {
        if (end - cursor < 4u) {
            return false;
        }
        value = static_cast<double>(context.s32(cursor));
        cursor += 4u;
        return true;
    }
    if (b0 == 30u) {
        bool ended = false;
        std::size_t consumedNibbles = 0;
        while (cursor < end && !ended) {
            const std::uint8_t packed = context.u8(cursor++);
            for (int shift = 4; shift >= 0; shift -= 4) {
                const std::uint8_t nibble =
                    static_cast<std::uint8_t>((packed >> shift) & 0x0Fu);
                ++consumedNibbles;
                if (nibble == 0x0Fu) {
                    ended = true;
                    break;
                }
                if (consumedNibbles > 64u) {
                    return false;
                }
            }
        }
        value = 0.0;
        return ended;
    }
    if (b0 == 255u) {
        if (end - cursor < 4u) {
            return false;
        }
        const std::uint32_t raw = context.u32(cursor);
        cursor += 4u;
        value = static_cast<double>(static_cast<std::int32_t>(raw));
        return true;
    }
    return false;
}

bool parse_cff2_dict(Context& context, std::size_t begin, std::size_t end,
                     SfntIssueCode malformedCode, const char* name,
                     std::vector<DictEntry>& entries) {
    entries.clear();
    std::vector<double> operands;
    std::size_t cursor = begin;
    while (cursor < end) {
        const std::uint8_t b0 = context.u8(cursor);
        if (b0 >= 32u || b0 == 28u || b0 == 29u || b0 == 30u || b0 == 255u) {
            double operand = 0.0;
            if (!read_dict_number(context, cursor, end, operand)) {
                context.issue(malformedCode, cursor, kTagCff2,
                              std::string(name) + " DICT number is truncated or malformed");
                return false;
            }
            operands.push_back(operand);
            if (operands.size() > 513u) {
                context.issue(malformedCode, cursor, kTagCff2,
                              std::string(name) + " DICT operand stack is too deep");
                return false;
            }
            continue;
        }

        std::uint16_t opcode = b0;
        const std::size_t operatorAt = cursor;
        ++cursor;
        if (b0 == 12u) {
            if (cursor >= end) {
                context.issue(malformedCode, operatorAt, kTagCff2,
                              std::string(name) + " DICT escaped operator is truncated");
                return false;
            }
            opcode = static_cast<std::uint16_t>(0x0C00u | context.u8(cursor++));
        } else if (b0 > 25u) {
            context.issue(malformedCode, operatorAt, kTagCff2,
                          std::string(name) + " DICT contains a reserved operator");
            return false;
        }

        DictEntry entry;
        entry.opcode = opcode;
        entry.offset = operatorAt;
        entry.operands = operands;
        entries.push_back(std::move(entry));
        operands.clear();
    }
    return true;
}

const DictEntry* find_last_dict_entry(const std::vector<DictEntry>& entries,
                                      std::uint16_t opcode) {
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (it->opcode == opcode) {
            return &*it;
        }
    }
    return nullptr;
}

bool dict_operand_integer(const DictEntry& entry, std::size_t fromEnd,
                          std::int64_t& value) {
    if (fromEnd == 0 || entry.operands.size() < fromEnd) {
        return false;
    }
    const double operand = entry.operands[entry.operands.size() - fromEnd];
    if (!std::isfinite(operand) ||
        operand < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
        operand > static_cast<double>(std::numeric_limits<std::int64_t>::max()) ||
        std::floor(operand) != operand) {
        return false;
    }
    value = static_cast<std::int64_t>(operand);
    return true;
}

struct Cff2Data {
    std::size_t tableBegin = 0;
    std::size_t tableLimit = 0;
    std::size_t stackLimit = 193;
    CffIndex charStrings;
    CffIndex globalSubrs;
    std::vector<CffIndex> localSubrs;
    std::vector<std::uint32_t> glyphFd;
};

bool parse_private_dict(Context& context, std::size_t privateOffset,
                        std::size_t privateSize, Cff2Data& data, CffIndex& localSubrs) {
    localSubrs = CffIndex{};
    if (privateSize == 0) {
        localSubrs.valid = true;
        return true;
    }
    if (privateOffset > data.tableLimit ||
        privateSize > data.tableLimit - privateOffset) {
        context.issue(SfntIssueCode::MalformedCff2Header, privateOffset, kTagCff2,
                      "Private DICT extends beyond the CFF2 table");
        return false;
    }

    std::vector<DictEntry> entries;
    if (!parse_cff2_dict(context, privateOffset, privateOffset + privateSize,
                         SfntIssueCode::MalformedCff2Header, "Private", entries)) {
        return false;
    }

    const DictEntry* subrs = find_last_dict_entry(entries, 19u);
    if (subrs == nullptr) {
        localSubrs.valid = true;
        return true;
    }
    std::int64_t relativeOffset = 0;
    if (!dict_operand_integer(*subrs, 1, relativeOffset) || relativeOffset < 0) {
        context.issue(SfntIssueCode::MalformedCff2Header, subrs->offset, kTagCff2,
                      "Private Subrs offset is not a valid integer");
        return false;
    }
    const std::uint64_t absolute =
        static_cast<std::uint64_t>(privateOffset) +
        static_cast<std::uint64_t>(relativeOffset);
    if (absolute > data.tableLimit) {
        context.issue(SfntIssueCode::MalformedCff2Header,
                      static_cast<std::size_t>(absolute), kTagCff2,
                      "Private Subrs offset extends beyond the CFF2 table");
        return false;
    }
    return parse_cff2_index(context, static_cast<std::size_t>(absolute),
                            data.tableLimit, "Local Subrs", localSubrs);
}

void parse_fd_select(Context& context, const Cff2Data& data, std::size_t offset,
                     std::size_t glyphCount, std::size_t fdCount,
                     std::vector<std::uint32_t>& mapping, bool& okay) {
    okay = false;
    mapping.assign(glyphCount, 0);
    if (glyphCount == 0) {
        okay = true;
        return;
    }
    if (offset >= data.tableLimit) {
        context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                      "FDSelect offset is outside the CFF2 table");
        return;
    }

    const std::uint8_t format = context.u8(offset);
    if (format == 0) {
        if (data.tableLimit - offset < 1u + glyphCount) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                          "FDSelect format 0 is truncated");
            return;
        }
        for (std::size_t glyph = 0; glyph < glyphCount; ++glyph) {
            const std::uint32_t fd = context.u8(offset + 1u + glyph);
            if (fd >= fdCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, offset + 1u + glyph,
                              kTagCff2,
                              "FDSelect references a Font DICT outside FDArray");
                return;
            }
            mapping[glyph] = fd;
        }
        okay = true;
        return;
    }

    if (format == 3) {
        if (data.tableLimit - offset < 3u) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                          "FDSelect format 3 is truncated");
            return;
        }
        const std::uint16_t rangeCount = context.u16(offset + 1u);
        if (rangeCount > glyphCount) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset + 1u, kTagCff2,
                          "FDSelect format 3 has more ranges than glyphs");
            return;
        }
        const std::uint64_t needed =
            5u + static_cast<std::uint64_t>(rangeCount) * 3u;
        if (needed > data.tableLimit - offset) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                          "FDSelect format 3 ranges extend beyond the CFF2 table");
            return;
        }
        std::size_t cursor = offset + 3u;
        std::uint32_t previousFirst = 0;
        for (std::uint16_t range = 0; range < rangeCount; ++range) {
            const std::uint32_t first = context.u16(cursor);
            const std::uint32_t fd = context.u8(cursor + 2u);
            cursor += 3u;
            if ((range == 0 && first != 0u) ||
                (range != 0 && first <= previousFirst) || first >= glyphCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor - 3u, kTagCff2,
                              "FDSelect format 3 has an invalid range start");
                return;
            }
            const std::uint32_t next = context.u16(cursor);
            if (next <= first || next > glyphCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor, kTagCff2,
                              "FDSelect format 3 range end is invalid");
                return;
            }
            if (fd >= fdCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor - 1u, kTagCff2,
                              "FDSelect references a Font DICT outside FDArray");
                return;
            }
            for (std::uint32_t glyph = first; glyph < next; ++glyph) {
                mapping[glyph] = fd;
            }
            previousFirst = first;
        }
        const std::uint32_t sentinel = context.u16(cursor);
        if (sentinel != glyphCount) {
            context.issue(SfntIssueCode::MalformedFdSelect, cursor, kTagCff2,
                          "FDSelect format 3 sentinel does not equal numGlyphs");
            return;
        }
        okay = true;
        return;
    }

    if (format == 4) {
        if (data.tableLimit - offset < 5u) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                          "FDSelect format 4 is truncated");
            return;
        }
        const std::uint32_t rangeCount = context.u32(offset + 1u);
        if (rangeCount > glyphCount) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset + 1u, kTagCff2,
                          "FDSelect format 4 has more ranges than glyphs");
            return;
        }
        const std::uint64_t needed =
            9u + static_cast<std::uint64_t>(rangeCount) * 6u;
        if (needed > data.tableLimit - offset) {
            context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                          "FDSelect format 4 ranges extend beyond the CFF2 table");
            return;
        }
        std::size_t cursor = offset + 5u;
        std::uint32_t previousFirst = 0;
        for (std::uint32_t range = 0; range < rangeCount; ++range) {
            const std::uint32_t first = context.u32(cursor);
            const std::uint32_t fd = context.u16(cursor + 4u);
            if ((range == 0 && first != 0u) ||
                (range != 0 && first <= previousFirst) || first >= glyphCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor, kTagCff2,
                              "FDSelect format 4 has an invalid range start");
                return;
            }
            if (fd >= fdCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor + 4u, kTagCff2,
                              "FDSelect references a Font DICT outside FDArray");
                return;
            }
            const std::uint32_t next = context.u32(cursor + 6u);
            if (next <= first || next > glyphCount) {
                context.issue(SfntIssueCode::MalformedFdSelect, cursor + 6u, kTagCff2,
                              "FDSelect format 4 range end is invalid");
                return;
            }
            for (std::uint32_t glyph = first; glyph < next; ++glyph) {
                mapping[glyph] = fd;
            }
            previousFirst = first;
            cursor += 6u;
        }
        const std::uint32_t sentinel = context.u32(cursor);
        if (sentinel != glyphCount) {
            context.issue(SfntIssueCode::MalformedFdSelect, cursor, kTagCff2,
                          "FDSelect format 4 sentinel does not equal numGlyphs");
            return;
        }
        okay = true;
        return;
    }

    context.issue(SfntIssueCode::MalformedFdSelect, offset, kTagCff2,
                  "FDSelect format must be 0, 3, or 4");
}

struct CffValue {
    bool known = false;
    std::int64_t integer = 0;
};

struct CffCallKey {
    bool global = false;
    std::uint32_t index = 0;
};

struct CffExecState {
    CffExecState(Context& analysisContext, const Cff2Data& cffData)
        : context(analysisContext), cff(cffData) {}

    Context& context;
    const Cff2Data& cff;
    std::uint32_t glyph = 0;
    std::vector<CffValue> stack;
    std::vector<CffCallKey> activeCalls;
    std::size_t operations = 0;
    std::uint32_t hintCount = 0;
    bool fatal = false;
};

bool cff_execute(CffExecState& state, ByteRange range, std::size_t depth);

void audit_cff2(Context& context, const TableRecord& cffTable,
                const TableRecord* maxp) {
    Cff2Data data;
    data.tableBegin = cffTable.offset;
    data.tableLimit = cffTable.offset + static_cast<std::size_t>(cffTable.length);
    if (!context.has_range(cffTable.offset, cffTable.length) ||
        cffTable.length < 5u) {
        context.issue(SfntIssueCode::MalformedCff2Header, cffTable.offset, kTagCff2,
                      "CFF2 table is too short for its 5-byte header");
        return;
    }

    if (context.u8(data.tableBegin) != 2u) {
        context.issue(SfntIssueCode::MalformedCff2Header, data.tableBegin, kTagCff2,
                      "CFF2 major version must be 2");
        return;
    }
    const std::uint8_t headerSize = context.u8(data.tableBegin + 2u);
    const std::uint16_t topDictLength = context.u16(data.tableBegin + 3u);
    if (headerSize < 5u ||
        static_cast<std::size_t>(headerSize) > cffTable.length) {
        context.issue(SfntIssueCode::MalformedCff2Header, data.tableBegin + 2u, kTagCff2,
                      "CFF2 headerSize is outside the CFF2 table");
        return;
    }
    const std::size_t topBegin = data.tableBegin + headerSize;
    const std::uint64_t topEndWide =
        static_cast<std::uint64_t>(topBegin) + topDictLength;
    if (topEndWide > data.tableLimit) {
        context.issue(SfntIssueCode::MalformedCff2Header, topBegin, kTagCff2,
                      "CFF2 Top DICT extends beyond the CFF2 table");
        return;
    }
    const std::size_t topEnd = static_cast<std::size_t>(topEndWide);

    std::vector<DictEntry> topEntries;
    if (!parse_cff2_dict(context, topBegin, topEnd,
                         SfntIssueCode::MalformedCff2Header, "Top", topEntries)) {
        return;
    }

    const DictEntry* charStringsEntry = find_last_dict_entry(topEntries, 17u);
    std::int64_t charStringsOffset = 0;
    if (charStringsEntry == nullptr ||
        !dict_operand_integer(*charStringsEntry, 1, charStringsOffset) ||
        charStringsOffset <= 0) {
        context.issue(SfntIssueCode::MissingCharStrings, topBegin, kTagCff2,
                      "CFF2 Top DICT does not contain a valid CharStrings offset");
        return;
    }
    const std::uint64_t charStringsAbsolute =
        static_cast<std::uint64_t>(data.tableBegin) +
        static_cast<std::uint64_t>(charStringsOffset);
    if (charStringsAbsolute > data.tableLimit) {
        context.issue(SfntIssueCode::MissingCharStrings, static_cast<std::size_t>(
                                                            charStringsAbsolute),
                      kTagCff2, "CFF2 CharStrings offset is outside the table");
        return;
    }
    if (!parse_cff2_index(context, static_cast<std::size_t>(charStringsAbsolute),
                          data.tableLimit, "CharStrings", data.charStrings)) {
        return;
    }
    if (data.charStrings.items.empty()) {
        context.issue(SfntIssueCode::MissingCharStrings, charStringsAbsolute, kTagCff2,
                      "CFF2 CharStrings INDEX contains no glyph programs");
        return;
    }

    parse_cff2_index(context, topEnd, data.tableLimit, "Global Subrs",
                     data.globalSubrs);

    std::size_t requestedStack = 193u;
    const DictEntry* maxStackEntry = find_last_dict_entry(topEntries, 25u);
    if (maxStackEntry != nullptr) {
        std::int64_t declaredStack = 0;
        if (!dict_operand_integer(*maxStackEntry, 1, declaredStack) ||
            declaredStack < 193 || declaredStack > 513) {
            context.issue(SfntIssueCode::MalformedCff2Header, maxStackEntry->offset,
                          kTagCff2, "CFF2 maxstack must be an integer in the range 193..513");
        } else {
            requestedStack = static_cast<std::size_t>(declaredStack);
        }
    }
    data.stackLimit = std::min(context.config.maxCffStackDepth, requestedStack);

    std::size_t glyphCount = data.charStrings.items.size();
    if (maxp != nullptr) {
        if (!context.has_range(maxp->offset, maxp->length) ||
            maxp->length < 6u) {
            context.issue(SfntIssueCode::MalformedMaxp, maxp->offset, kTagMaxp,
                          "maxp table is too short to contain numGlyphs");
        } else {
            glyphCount = context.u16(maxp->offset + 4u);
            if (glyphCount == 0u) {
                context.issue(SfntIssueCode::MalformedMaxp, maxp->offset + 4u,
                              kTagMaxp, "maxp.numGlyphs is zero");
            }
            if (glyphCount != data.charStrings.items.size()) {
                context.issue(SfntIssueCode::CharStringsCountMismatch,
                              charStringsAbsolute, kTagCff2,
                              "CFF2 CharStrings count does not equal maxp.numGlyphs");
            }
        }
    }
    if (glyphCount == 0u) {
        glyphCount = data.charStrings.items.size();
    }

    const DictEntry* fdArrayEntry = find_last_dict_entry(topEntries, 0x0C24u);
    const DictEntry* fdSelectEntry = find_last_dict_entry(topEntries, 0x0C25u);
    std::size_t fdCount = 1u;
    data.localSubrs.resize(1u);
    data.localSubrs[0].valid = true;

    if (fdArrayEntry != nullptr) {
        std::int64_t fdArrayOffset = 0;
        CffIndex fdArray;
        if (!dict_operand_integer(*fdArrayEntry, 1, fdArrayOffset) ||
            fdArrayOffset <= 0 ||
            static_cast<std::uint64_t>(data.tableBegin) +
                    static_cast<std::uint64_t>(fdArrayOffset) >
                data.tableLimit) {
            context.issue(SfntIssueCode::MalformedCff2Header, fdArrayEntry->offset,
                          kTagCff2, "CFF2 FDArray offset is invalid");
        } else {
            parse_cff2_index(
                context,
                data.tableBegin + static_cast<std::size_t>(fdArrayOffset),
                data.tableLimit, "FDArray", fdArray);
        }

        if (fdArray.valid) {
            fdCount = fdArray.items.size();
            if (fdCount == 0u) {
                context.issue(SfntIssueCode::MalformedCff2Header,
                              data.tableBegin + static_cast<std::size_t>(
                                                    fdArrayOffset),
                              kTagCff2, "CFF2 FDArray INDEX is empty");
                fdCount = 1u;
                data.localSubrs.assign(1u, CffIndex{});
                data.localSubrs[0].valid = true;
            }
            data.localSubrs.clear();
            data.localSubrs.resize(fdCount);
            for (std::size_t fd = 0; fd < fdArray.items.size(); ++fd) {
                std::vector<DictEntry> fontDict;
                if (!parse_cff2_dict(context, fdArray.items[fd].begin,
                                     fdArray.items[fd].end,
                                     SfntIssueCode::MalformedCff2Header, "Font",
                                     fontDict)) {
                    continue;
                }
                const DictEntry* privateEntry =
                    find_last_dict_entry(fontDict, 18u);
                if (privateEntry == nullptr) {
                    data.localSubrs[fd].valid = true;
                    continue;
                }
                std::int64_t privateSize = 0;
                std::int64_t privateOffset = 0;
                if (!dict_operand_integer(*privateEntry, 2, privateSize) ||
                    !dict_operand_integer(*privateEntry, 1, privateOffset) ||
                    privateSize < 0 || privateOffset < 0 ||
                    static_cast<std::uint64_t>(data.tableBegin) +
                            static_cast<std::uint64_t>(privateOffset) >
                        data.tableLimit) {
                    context.issue(SfntIssueCode::MalformedCff2Header,
                                  privateEntry->offset, kTagCff2,
                                  "Font DICT Private size/offset is invalid");
                    continue;
                }
                parse_private_dict(
                    context,
                    data.tableBegin + static_cast<std::size_t>(privateOffset),
                    static_cast<std::size_t>(privateSize), data,
                    data.localSubrs[fd]);
            }
        }
    } else {
        const DictEntry* privateEntry = find_last_dict_entry(topEntries, 18u);
        if (privateEntry != nullptr) {
            std::int64_t privateSize = 0;
            std::int64_t privateOffset = 0;
            if (!dict_operand_integer(*privateEntry, 2, privateSize) ||
                !dict_operand_integer(*privateEntry, 1, privateOffset) ||
                privateSize < 0 || privateOffset < 0 ||
                static_cast<std::uint64_t>(data.tableBegin) +
                        static_cast<std::uint64_t>(privateOffset) >
                    data.tableLimit) {
                context.issue(SfntIssueCode::MalformedCff2Header,
                              privateEntry->offset, kTagCff2,
                              "Top DICT Private size/offset is invalid");
            } else {
                parse_private_dict(
                    context,
                    data.tableBegin + static_cast<std::size_t>(privateOffset),
                    static_cast<std::size_t>(privateSize), data,
                    data.localSubrs[0]);
            }
        }
    }

    data.glyphFd.assign(glyphCount, 0u);
    if (fdSelectEntry != nullptr) {
        std::int64_t fdSelectOffset = 0;
        if (!dict_operand_integer(*fdSelectEntry, 1, fdSelectOffset) ||
            fdSelectOffset < 0 ||
            static_cast<std::uint64_t>(data.tableBegin) +
                    static_cast<std::uint64_t>(fdSelectOffset) >=
                data.tableLimit) {
            context.issue(SfntIssueCode::MalformedCff2Header, fdSelectEntry->offset,
                          kTagCff2, "CFF2 FDSelect offset is invalid");
        } else {
            std::vector<std::uint32_t> mapping;
            bool okay = false;
            parse_fd_select(
                context, data,
                data.tableBegin + static_cast<std::size_t>(fdSelectOffset),
                glyphCount, fdCount, mapping, okay);
            if (okay) {
                data.glyphFd = std::move(mapping);
            }
        }
    } else if (fdCount > 1u) {
        context.issue(SfntIssueCode::MalformedFdSelect, topBegin, kTagCff2,
                      "FDArray has multiple Font DICTs but FDSelect is absent");
    }
    if (data.glyphFd.size() < data.charStrings.items.size()) {
        data.glyphFd.resize(data.charStrings.items.size(), 0u);
    }

    for (std::size_t glyph = 0; glyph < data.charStrings.items.size(); ++glyph) {
        CffExecState state{context, data};
        state.glyph = static_cast<std::uint32_t>(glyph);
        cff_execute(state, data.charStrings.items[glyph], 0u);
    }
}

std::size_t subr_bias(std::size_t count) {
    if (count < 124u) {
        return 107u;
    }
    if (count < 339u) {
        return 113u;
    }
    return 32768u;
}

bool cff_push(CffExecState& state, CffValue value, std::size_t offset) {
    if (state.stack.size() >= state.cff.stackLimit) {
        state.context.issue(SfntIssueCode::CharStringStackOverflow, offset, kTagCff2,
                            "glyph " + std::to_string(state.glyph) +
                                " exceeds the CFF2 operand stack limit");
        state.fatal = true;
        return false;
    }
    state.stack.push_back(value);
    return true;
}

bool cff_require(CffExecState& state, std::size_t count, std::size_t offset,
                 const char* operatorName) {
    if (state.stack.size() < count) {
        state.context.issue(SfntIssueCode::CharStringStackUnderflow, offset, kTagCff2,
                            "glyph " + std::to_string(state.glyph) + " operator " +
                                operatorName + " underflows the CFF2 operand stack");
        state.fatal = true;
        return false;
    }
    return true;
}

void cff_consume(CffExecState& state, std::size_t count) {
    if (count >= state.stack.size()) {
        state.stack.clear();
    } else {
        state.stack.resize(state.stack.size() - count);
    }
}

bool cff_consume_all(CffExecState& state, std::size_t minimum, std::size_t offset,
                     const char* operatorName) {
    if (!cff_require(state, minimum, offset, operatorName)) {
        return false;
    }
    state.stack.clear();
    return true;
}

bool cff_pop_integer(CffExecState& state, std::size_t offset, const char* operatorName,
                     std::int64_t& value) {
    if (!cff_require(state, 1, offset, operatorName)) {
        return false;
    }
    CffValue top = state.stack.back();
    state.stack.pop_back();
    if (!top.known) {
        state.context.issue(SfntIssueCode::UnresolvedSubroutineIndex, offset, kTagCff2,
                            "glyph " + std::to_string(state.glyph) + " has a non-literal " +
                                operatorName + " operand");
        state.fatal = true;
        return false;
    }
    value = top.integer;
    return true;
}

bool cff_call_subroutine(CffExecState& state, bool global, std::int64_t operand,
                         std::size_t offset, std::size_t depth);

bool cff_execute(CffExecState& state, ByteRange range, std::size_t depth) {
    std::size_t cursor = range.begin;
    while (cursor < range.end && !state.fatal) {
        if (++state.operations > state.context.config.maxCffOperations) {
            state.context.issue(SfntIssueCode::CharStringOperationLimit, cursor, kTagCff2,
                                "glyph " + std::to_string(state.glyph) +
                                    " exceeds the configured CharString operation limit");
            state.fatal = true;
            return false;
        }

        const std::uint8_t b0 = state.context.u8(cursor);
        if (b0 >= 32u && b0 <= 246u) {
            CffValue value;
            value.known = true;
            value.integer = static_cast<std::int64_t>(b0) - 139;
            if (!cff_push(state, value, cursor)) {
                return false;
            }
            ++cursor;
            continue;
        }
        if (b0 >= 247u && b0 <= 250u) {
            if (range.end - cursor < 2u) {
                state.context.issue(SfntIssueCode::MalformedCharString, cursor, kTagCff2,
                                    "truncated two-byte CFF2 CharString integer");
                state.fatal = true;
                return false;
            }
            CffValue value;
            value.known = true;
            value.integer =
                (static_cast<std::int64_t>(b0) - 247) * 256 +
                static_cast<std::int64_t>(state.context.u8(cursor + 1u)) + 108;
            if (!cff_push(state, value, cursor)) {
                return false;
            }
            cursor += 2u;
            continue;
        }
        if (b0 >= 251u && b0 <= 254u) {
            if (range.end - cursor < 2u) {
                state.context.issue(SfntIssueCode::MalformedCharString, cursor, kTagCff2,
                                    "truncated two-byte CFF2 CharString integer");
                state.fatal = true;
                return false;
            }
            CffValue value;
            value.known = true;
            value.integer =
                -(static_cast<std::int64_t>(b0) - 251) * 256 -
                static_cast<std::int64_t>(state.context.u8(cursor + 1u)) - 108;
            if (!cff_push(state, value, cursor)) {
                return false;
            }
            cursor += 2u;
            continue;
        }
        if (b0 == 28u) {
            if (range.end - cursor < 3u) {
                state.context.issue(SfntIssueCode::MalformedCharString, cursor, kTagCff2,
                                    "truncated three-byte CFF2 CharString integer");
                state.fatal = true;
                return false;
            }
            CffValue value;
            value.known = true;
            value.integer = state.context.s16(cursor + 1u);
            if (!cff_push(state, value, cursor)) {
                return false;
            }
            cursor += 3u;
            continue;
        }
        if (b0 == 255u) {
            if (range.end - cursor < 5u) {
                state.context.issue(SfntIssueCode::MalformedCharString, cursor, kTagCff2,
                                    "truncated five-byte CFF2 CharString number");
                state.fatal = true;
                return false;
            }
            CffValue value;
            value.known = false;
            if (!cff_push(state, value, cursor)) {
                return false;
            }
            cursor += 5u;
            continue;
        }

        const std::size_t operatorAt = cursor;
        ++cursor;
        if (b0 == 12u) {
            if (cursor >= range.end) {
                state.context.issue(SfntIssueCode::MalformedCharString, operatorAt, kTagCff2,
                                    "truncated CFF2 escaped CharString operator");
                state.fatal = true;
                return false;
            }
            const std::uint8_t escaped = state.context.u8(cursor++);
            switch (escaped) {
                case 0u:  // dotsection
                    break;
                case 3u:  // and
                case 4u:  // or
                case 10u: // add
                case 11u: // sub
                case 12u: // div
                case 15u: // eq
                case 24u: // mul
                    if (!cff_require(state, 2, operatorAt, "escaped binary operator")) {
                        return false;
                    }
                    cff_consume(state, 2);
                    cff_push(state, CffValue{}, operatorAt);
                    break;
                case 5u:  // not
                case 9u:  // abs
                case 14u: // neg
                case 26u: // sqrt
                    if (!cff_require(state, 1, operatorAt, "escaped unary operator")) {
                        return false;
                    }
                    cff_consume(state, 1);
                    cff_push(state, CffValue{}, operatorAt);
                    break;
                case 18u: // drop
                    if (!cff_require(state, 1, operatorAt, "drop")) {
                        return false;
                    }
                    cff_consume(state, 1);
                    break;
                case 20u: // put
                    if (!cff_require(state, 2, operatorAt, "put")) {
                        return false;
                    }
                    cff_consume(state, 2);
                    break;
                case 21u: // get
                    if (!cff_require(state, 1, operatorAt, "get")) {
                        return false;
                    }
                    cff_consume(state, 1);
                    cff_push(state, CffValue{}, operatorAt);
                    break;
                case 22u: // ifelse
                    if (!cff_require(state, 4, operatorAt, "ifelse")) {
                        return false;
                    }
                    cff_consume(state, 4);
                    cff_push(state, CffValue{}, operatorAt);
                    break;
                case 23u: // random
                    cff_push(state, CffValue{}, operatorAt);
                    break;
                case 27u: // dup
                    if (!cff_require(state, 1, operatorAt, "dup")) {
                        return false;
                    }
                    cff_push(state, state.stack.back(), operatorAt);
                    break;
                case 28u: // exch
                    if (!cff_require(state, 2, operatorAt, "exch")) {
                        return false;
                    }
                    std::swap(state.stack[state.stack.size() - 1u],
                              state.stack[state.stack.size() - 2u]);
                    break;
                case 29u: // index
                    if (!cff_require(state, 1, operatorAt, "index")) {
                        return false;
                    }
                    cff_consume(state, 1);
                    if (!state.stack.empty()) {
                        cff_push(state, state.stack.back(), operatorAt);
                    }
                    break;
                case 30u: // roll
                    if (!cff_require(state, 2, operatorAt, "roll")) {
                        return false;
                    }
                    cff_consume(state, 2);
                    break;
                case 34u: // hflex
                    if (!cff_require(state, 7, operatorAt, "hflex")) {
                        return false;
                    }
                    cff_consume(state, 7);
                    break;
                case 35u: // flex
                    if (!cff_require(state, 13, operatorAt, "flex")) {
                        return false;
                    }
                    cff_consume(state, 13);
                    break;
                case 36u: // hflex1
                    if (!cff_require(state, 9, operatorAt, "hflex1")) {
                        return false;
                    }
                    cff_consume(state, 9);
                    break;
                case 37u: // flex1
                    if (!cff_require(state, 11, operatorAt, "flex1")) {
                        return false;
                    }
                    cff_consume(state, 11);
                    break;
                default:
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "unknown CFF2 escaped CharString operator");
                    state.fatal = true;
                    return false;
            }
            continue;
        }

        switch (b0) {
            case 1u:   // hstem
            case 3u:   // vstem
            case 18u:  // hstemhm
            case 23u: { // vstemhm
                if (!cff_require(state, 2, operatorAt, "stem")) {
                    return false;
                }
                if ((state.stack.size() & 1u) != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2, "CFF2 stem hints require operand pairs");
                    state.fatal = true;
                    return false;
                }
                state.hintCount += static_cast<std::uint32_t>(state.stack.size() / 2u);
                cff_consume_all(state, 0, operatorAt, "stem");
                break;
            }
            case 4u:  // vmoveto
                if (!cff_require(state, 1, operatorAt, "vmoveto")) {
                    return false;
                }
                cff_consume(state, 1);
                break;
            case 5u:  // rlineto
                if (!cff_require(state, 2, operatorAt, "rlineto")) {
                    return false;
                }
                if ((state.stack.size() & 1u) != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2, "CFF2 rlineto requires coordinate pairs");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 2, operatorAt, "rlineto");
                break;
            case 6u:  // hlineto
            case 7u:  // vlineto
                cff_consume_all(state, 1, operatorAt, "h/vlineto");
                break;
            case 8u:  // rrcurveto
                if (!cff_require(state, 6, operatorAt, "rrcurveto")) {
                    return false;
                }
                if (state.stack.size() % 6u != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 rrcurveto requires groups of six operands");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 6, operatorAt, "rrcurveto");
                break;
            case 10u: { // callsubr
                std::int64_t subroutine = 0;
                if (!cff_pop_integer(state, operatorAt, "callsubr", subroutine)) {
                    return false;
                }
                if (!cff_call_subroutine(state, false, subroutine, operatorAt, depth)) {
                    if (state.fatal) {
                        return false;
                    }
                }
                break;
            }
            case 11u:  // retained Type 2 return; CFF2 subroutines end implicitly
                return true;
            case 14u:  // retained Type 2 endchar; CFF2 uses the end of data
                return true;
            case 15u: { // vsindex
                if (!cff_require(state, 1, operatorAt, "vsindex")) {
                    return false;
                }
                cff_consume(state, 1);
                break;
            }
            case 16u: { // blend
                if (!cff_require(state, 2, operatorAt, "blend")) {
                    return false;
                }
                const CffValue& countValue = state.stack.back();
                if (!countValue.known || countValue.integer <= 0) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 blend requires a known positive value count");
                    state.fatal = true;
                    return false;
                }
                const std::size_t valueCount =
                    static_cast<std::size_t>(countValue.integer);
                const std::size_t operandCount = state.stack.size() - 1u;
                if (operandCount % valueCount != 0u ||
                    operandCount / valueCount < 1u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 blend operand count is inconsistent");
                    state.fatal = true;
                    return false;
                }
                state.stack.clear();
                for (std::size_t i = 0; i < valueCount; ++i) {
                    if (!cff_push(state, CffValue{}, operatorAt)) {
                        return false;
                    }
                }
                break;
            }
            case 19u:  // hintmask
            case 20u: { // cntrmask
                if ((state.stack.size() & 1u) != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "implicit CFF2 stem operands must be pairs");
                    state.fatal = true;
                    return false;
                }
                state.hintCount += static_cast<std::uint32_t>(state.stack.size() / 2u);
                state.stack.clear();
                const std::size_t maskBytes =
                    (static_cast<std::size_t>(state.hintCount) + 7u) / 8u;
                if (maskBytes > range.end - cursor) {
                    state.context.issue(SfntIssueCode::MalformedCharString, cursor, kTagCff2,
                                        "CFF2 hintmask exceeds the CharString bounds");
                    state.fatal = true;
                    return false;
                }
                cursor += maskBytes;
                break;
            }
            case 21u:  // rmoveto
                if (!cff_require(state, 2, operatorAt, "rmoveto")) {
                    return false;
                }
                cff_consume(state, 2);
                break;
            case 22u:  // hmoveto
                if (!cff_require(state, 1, operatorAt, "hmoveto")) {
                    return false;
                }
                cff_consume(state, 1);
                break;
            case 24u:  // rcurveline
                if (!cff_require(state, 8, operatorAt, "rcurveline")) {
                    return false;
                }
                if ((state.stack.size() - 2u) % 6u != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 rcurveline operand count is invalid");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 8, operatorAt, "rcurveline");
                break;
            case 25u:  // rlinecurve
                if (!cff_require(state, 8, operatorAt, "rlinecurve")) {
                    return false;
                }
                if ((state.stack.size() - 6u) % 2u != 0u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 rlinecurve operand count is invalid");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 8, operatorAt, "rlinecurve");
                break;
            case 26u:  // vvcurveto
                if (!cff_require(state, 4, operatorAt, "vvcurveto")) {
                    return false;
                }
                if (state.stack.size() % 4u != 0u && state.stack.size() % 4u != 1u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 vvcurveto operand count is invalid");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 4, operatorAt, "vvcurveto");
                break;
            case 27u:  // hhcurveto
                if (!cff_require(state, 4, operatorAt, "hhcurveto")) {
                    return false;
                }
                if (state.stack.size() % 4u != 0u && state.stack.size() % 4u != 1u) {
                    state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                        kTagCff2,
                                        "CFF2 hhcurveto operand count is invalid");
                    state.fatal = true;
                    return false;
                }
                cff_consume_all(state, 4, operatorAt, "hhcurveto");
                break;
            case 29u: { // callgsubr
                std::int64_t subroutine = 0;
                if (!cff_pop_integer(state, operatorAt, "callgsubr", subroutine)) {
                    return false;
                }
                if (!cff_call_subroutine(state, true, subroutine, operatorAt, depth)) {
                    if (state.fatal) {
                        return false;
                    }
                }
                break;
            }
            case 30u:  // vhcurveto
            case 31u:  // hvcurveto
                cff_consume_all(state, 4, operatorAt, "vh/hvcurveto");
                break;
            default:
                state.context.issue(SfntIssueCode::MalformedCharString, operatorAt,
                                    kTagCff2, "reserved or unknown CFF2 CharString operator");
                state.fatal = true;
                return false;
        }
    }
    return !state.fatal;
}

bool cff_call_subroutine(CffExecState& state, bool global, std::int64_t operand,
                         std::size_t offset, std::size_t depth) {
    const CffIndex* selected = nullptr;
    if (global) {
        selected = &state.cff.globalSubrs;
    } else {
        std::uint32_t fd = 0;
        if (state.glyph < state.cff.glyphFd.size()) {
            fd = state.cff.glyphFd[state.glyph];
        }
        if (fd >= state.cff.localSubrs.size()) {
            state.context.issue(SfntIssueCode::InvalidSubroutineIndex, offset, kTagCff2,
                                "glyph " + std::to_string(state.glyph) +
                                    " has no matching Local Subr INDEX");
            state.fatal = true;
            return false;
        }
        selected = &state.cff.localSubrs[fd];
    }

    const std::size_t count = selected->valid ? selected->items.size() : 0u;
    const std::int64_t target = operand + static_cast<std::int64_t>(subr_bias(count));
    if (count == 0u || target < 0 || static_cast<std::size_t>(target) >= count) {
        state.context.issue(SfntIssueCode::InvalidSubroutineIndex, offset, kTagCff2,
                            std::string(global ? "callgsubr" : "callsubr") +
                                " index is outside the subroutine INDEX");
        state.fatal = true;
        return false;
    }
    const std::uint32_t targetIndex = static_cast<std::uint32_t>(target);
    for (const CffCallKey& key : state.activeCalls) {
        if (key.global == global && key.index == targetIndex) {
            state.context.issue(SfntIssueCode::SubroutineCallCycle, offset, kTagCff2,
                                "CFF2 subroutine call cycle detected");
            state.fatal = true;
            return false;
        }
    }
    if (depth + 1u > state.context.config.maxCffCallDepth) {
        state.context.issue(SfntIssueCode::SubroutineDepthExceeded, offset, kTagCff2,
                            "CFF2 subroutine call depth exceeds the host limit");
        state.fatal = true;
        return false;
    }
    state.activeCalls.push_back(CffCallKey{global, targetIndex});
    const bool result = cff_execute(state, selected->items[targetIndex], depth + 1u);
    state.activeCalls.pop_back();
    return result;
}

}  // namespace

bool has_errors(const SfntAnalysisResult& result) {
    for (const SfntIssue& issue : result) {
        if (issue.severity == SfntIssueSeverity::Error) {
            return true;
        }
    }
    return false;
}

const char* issue_code_name(SfntIssueCode code) {
    switch (code) {
        case SfntIssueCode::InputTooLarge:
            return "InputTooLarge";
        case SfntIssueCode::TruncatedSfntHeader:
            return "TruncatedSfntHeader";
        case SfntIssueCode::UnsupportedSfntVersion:
            return "UnsupportedSfntVersion";
        case SfntIssueCode::InvalidNumTables:
            return "InvalidNumTables";
        case SfntIssueCode::InvalidSearchParameters:
            return "InvalidSearchParameters";
        case SfntIssueCode::TruncatedTableDirectory:
            return "TruncatedTableDirectory";
        case SfntIssueCode::UnsortedTableTags:
            return "UnsortedTableTags";
        case SfntIssueCode::DuplicateTableTag:
            return "DuplicateTableTag";
        case SfntIssueCode::MissingRequiredTable:
            return "MissingRequiredTable";
        case SfntIssueCode::TableOffsetMisaligned:
            return "TableOffsetMisaligned";
        case SfntIssueCode::TableOutOfBounds:
            return "TableOutOfBounds";
        case SfntIssueCode::OverlappingTables:
            return "OverlappingTables";
        case SfntIssueCode::TableChecksumMismatch:
            return "TableChecksumMismatch";
        case SfntIssueCode::FontChecksumMismatch:
            return "FontChecksumMismatch";
        case SfntIssueCode::ChecksumAdjustmentMismatch:
            return "ChecksumAdjustmentMismatch";
        case SfntIssueCode::MalformedHead:
            return "MalformedHead";
        case SfntIssueCode::MalformedMaxp:
            return "MalformedMaxp";
        case SfntIssueCode::MalformedLoca:
            return "MalformedLoca";
        case SfntIssueCode::LocaOffsetNotMonotonic:
            return "LocaOffsetNotMonotonic";
        case SfntIssueCode::LocaOffsetOutOfBounds:
            return "LocaOffsetOutOfBounds";
        case SfntIssueCode::MalformedGlyf:
            return "MalformedGlyf";
        case SfntIssueCode::GlyphHeaderOutOfBounds:
            return "GlyphHeaderOutOfBounds";
        case SfntIssueCode::InvalidComponentIndex:
            return "InvalidComponentIndex";
        case SfntIssueCode::ComponentCycle:
            return "ComponentCycle";
        case SfntIssueCode::ComponentDepthExceeded:
            return "ComponentDepthExceeded";
        case SfntIssueCode::MalformedCff2Header:
            return "MalformedCff2Header";
        case SfntIssueCode::MalformedCff2Index:
            return "MalformedCff2Index";
        case SfntIssueCode::MissingCharStrings:
            return "MissingCharStrings";
        case SfntIssueCode::CharStringsCountMismatch:
            return "CharStringsCountMismatch";
        case SfntIssueCode::MalformedFdSelect:
            return "MalformedFdSelect";
        case SfntIssueCode::MalformedCharString:
            return "MalformedCharString";
        case SfntIssueCode::CharStringStackOverflow:
            return "CharStringStackOverflow";
        case SfntIssueCode::CharStringStackUnderflow:
            return "CharStringStackUnderflow";
        case SfntIssueCode::InvalidSubroutineIndex:
            return "InvalidSubroutineIndex";
        case SfntIssueCode::UnresolvedSubroutineIndex:
            return "UnresolvedSubroutineIndex";
        case SfntIssueCode::SubroutineCallCycle:
            return "SubroutineCallCycle";
        case SfntIssueCode::SubroutineDepthExceeded:
            return "SubroutineDepthExceeded";
        case SfntIssueCode::CharStringOperationLimit:
            return "CharStringOperationLimit";
        case SfntIssueCode::TooManyIssues:
            return "TooManyIssues";
    }
    return "UnknownIssue";
}

SfntAnalysisResult analyze_sfnt(const std::uint8_t* data, std::size_t size,
                                const SfntGuardConfig& config) {
    Context context(data, size, config);
    if (data == nullptr && size != 0) {
        context.issue(SfntIssueCode::TruncatedSfntHeader, 0, 0,
                      "font data pointer is null");
        return context.issues;
    }
    if (size > config.maxFileSize) {
        context.issue(SfntIssueCode::InputTooLarge, 0, 0,
                      "font input exceeds the configured size limit");
        return context.issues;
    }
    if (size < 12) {
        context.issue(SfntIssueCode::TruncatedSfntHeader, 0, 0,
                      "input is too short for a 12-byte SFNT offset table");
        return context.issues;
    }

    const std::uint32_t version = context.u32(0);
    std::vector<TableRecord> tables;
    bool structurallySound = true;
    audit_directory(context, tables, version, structurallySound);
    if (tables.empty()) {
        return context.issues;
    }

    const TableRecord* head = find_table(tables, kTagHead);
    const TableRecord* maxp = find_table(tables, kTagMaxp);
    const TableRecord* loca = find_table(tables, kTagLoca);
    const TableRecord* glyf = find_table(tables, kTagGlyf);
    const TableRecord* cff2 = find_table(tables, kTagCff2);
    const TableRecord* cff1 = find_table(tables, kTagCff1);

    if (config.requireRequiredTables) {
        if (head == nullptr) {
            report_missing_table(context, kTagHead, "all OpenType fonts");
        }
        if (maxp == nullptr) {
            report_missing_table(context, kTagMaxp, "all OpenType fonts");
        }
        if (version == kSfntOtto) {
            if (cff2 == nullptr && cff1 == nullptr) {
                context.issue(SfntIssueCode::MissingRequiredTable, 0, kTagCff2,
                              "OTTO font has neither CFF nor CFF2 outline data");
            }
        } else {
            if (glyf == nullptr) {
                report_missing_table(context, kTagGlyf, "TrueType outline data");
            }
            if (loca == nullptr) {
                report_missing_table(context, kTagLoca, "TrueType outline data");
            }
        }
    }

    if (loca != nullptr && glyf != nullptr) {
        audit_true_type(context, tables);
    }
    if (cff2 != nullptr) {
        audit_cff2(context, *cff2, maxp);
    }

    (void)structurallySound;
    return context.issues;
}

SfntAnalysisResult analyze_sfnt(const std::vector<std::uint8_t>& font,
                                const SfntGuardConfig& config) {
    return analyze_sfnt(font.data(), font.size(), config);
}

}  // namespace sfntguard
