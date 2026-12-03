#include "sfnt_guard.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kChecksumMagic = 0xB1B0AFBAu;
constexpr std::uint32_t kHeadTag = 0x68656164u;
constexpr std::uint32_t kMaxpTag = 0x6D617870u;
constexpr std::uint32_t kLocaTag = 0x6C6F6361u;
constexpr std::uint32_t kGlyfTag = 0x676C7966u;
constexpr std::uint32_t kCff2Tag = 0x43464632u;

struct Failure {
    std::string test;
    std::string message;
};

std::vector<Failure> failures;

void check(bool condition, const std::string& test, const std::string& message) {
    if (!condition) {
        failures.push_back(Failure{test, message});
    }
}

void put_u16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value >> 8);
    bytes[offset + 1u] = static_cast<std::uint8_t>(value);
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value >> 24);
    bytes[offset + 1u] = static_cast<std::uint8_t>(value >> 16);
    bytes[offset + 2u] = static_cast<std::uint8_t>(value >> 8);
    bytes[offset + 3u] = static_cast<std::uint8_t>(value);
}

std::size_t align4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3u);
}

std::uint32_t checksum(const Bytes& bytes, std::size_t begin, std::size_t length,
                       std::size_t zeroBegin = 0, std::size_t zeroLength = 0) {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < length; i += 4u) {
        std::uint32_t word = 0;
        for (std::size_t j = 0; j < 4u; ++j) {
            std::uint8_t byte = 0;
            const std::size_t at = begin + i + j;
            if (i + j < length) {
                const bool zeroed =
                    zeroLength != 0u && at >= zeroBegin &&
                    at - zeroBegin < zeroLength;
                if (!zeroed) {
                    byte = bytes[at];
                }
            }
            word = (word << 8) | static_cast<std::uint32_t>(byte);
        }
        sum += word;
    }
    return sum;
}

struct TableSpec {
    std::uint32_t tag = 0;
    Bytes data;
};

struct BuiltFont {
    Bytes bytes;
    std::vector<std::uint32_t> tags;
    std::vector<std::size_t> offsets;
};

std::uint32_t highest_power_of_two(std::uint32_t value) {
    std::uint32_t power = 1;
    while (power <= value / 2u) {
        power *= 2u;
    }
    return power;
}

std::size_t find_table_offset(const BuiltFont& font, std::uint32_t tag) {
    for (std::size_t i = 0; i < font.tags.size(); ++i) {
        if (font.tags[i] == tag) {
            return font.offsets[i];
        }
    }
    return static_cast<std::size_t>(-1);
}

BuiltFont build_font(std::uint32_t version, std::vector<TableSpec> tables) {
    std::sort(tables.begin(), tables.end(),
              [](const TableSpec& lhs, const TableSpec& rhs) {
                  return lhs.tag < rhs.tag;
              });
    for (TableSpec& table : tables) {
        if (table.tag == kHeadTag && table.data.size() >= 12u) {
            put_u32(table.data, 8u, 0u);
        }
    }

    BuiltFont result;
    result.tags.reserve(tables.size());
    result.offsets.reserve(tables.size());
    const std::size_t headerSize = 12u + tables.size() * 16u;
    std::size_t cursor = align4(headerSize);
    for (const TableSpec& table : tables) {
        result.tags.push_back(table.tag);
        result.offsets.push_back(cursor);
        cursor = align4(cursor + table.data.size());
    }
    result.bytes.assign(cursor, 0u);
    put_u32(result.bytes, 0u, version);
    put_u16(result.bytes, 4u, static_cast<std::uint16_t>(tables.size()));
    const std::uint32_t power =
        highest_power_of_two(static_cast<std::uint32_t>(tables.size()));
    const std::uint16_t searchRange =
        static_cast<std::uint16_t>(power * 16u);
    std::uint16_t selector = 0;
    for (std::uint32_t n = power; n > 1u; n /= 2u) {
        ++selector;
    }
    put_u16(result.bytes, 6u, searchRange);
    put_u16(result.bytes, 8u, selector);
    put_u16(result.bytes, 10u,
            static_cast<std::uint16_t>(
                static_cast<std::uint32_t>(tables.size()) * 16u - searchRange));

    for (std::size_t i = 0; i < tables.size(); ++i) {
        const TableSpec& table = tables[i];
        const std::size_t directoryAt = 12u + i * 16u;
        put_u32(result.bytes, directoryAt, table.tag);
        std::copy(table.data.begin(), table.data.end(),
                  result.bytes.begin() +
                      static_cast<std::ptrdiff_t>(result.offsets[i]));
        const std::size_t zeroBegin =
            table.tag == kHeadTag && table.data.size() >= 12u
                ? result.offsets[i] + 8u
                : 0u;
        const std::size_t zeroLength =
            table.tag == kHeadTag && table.data.size() >= 12u ? 4u : 0u;
        const std::uint32_t tableChecksum =
            checksum(result.bytes, result.offsets[i], table.data.size(),
                     zeroBegin, zeroLength);
        put_u32(result.bytes, directoryAt + 4u, tableChecksum);
        put_u32(result.bytes, directoryAt + 8u,
                static_cast<std::uint32_t>(result.offsets[i]));
        put_u32(result.bytes, directoryAt + 12u,
                static_cast<std::uint32_t>(table.data.size()));
    }

    const std::size_t headOffset = find_table_offset(result, kHeadTag);
    if (headOffset != static_cast<std::size_t>(-1) &&
        headOffset + 12u <= result.bytes.size()) {
        const std::uint32_t sum = checksum(result.bytes, 0u,
                                           result.bytes.size(), headOffset + 8u,
                                           4u);
        put_u32(result.bytes, headOffset + 8u, kChecksumMagic - sum);
    }
    return result;
}

Bytes make_head(std::int16_t indexToLocFormat) {
    Bytes head(54, 0u);
    put_u32(head, 0u, 0x00010000u);
    put_u32(head, 8u, 0u);
    put_u32(head, 12u, 0x5F0F3CF5u);
    put_u16(head, 18u, 1000u);
    put_u16(head, 50u, static_cast<std::uint16_t>(indexToLocFormat));
    return head;
}

Bytes make_maxp(std::uint16_t numGlyphs, std::uint16_t componentDepth,
                bool trueType = true) {
    Bytes maxp(trueType ? 32u : 6u, 0u);
    put_u32(maxp, 0u, trueType ? 0x00010000u : 0x00005000u);
    put_u16(maxp, 4u, numGlyphs);
    if (trueType) {
        put_u16(maxp, 30u, componentDepth);
    }
    return maxp;
}

Bytes make_simple_glyph() {
    Bytes glyph(10, 0u);
    put_u16(glyph, 0u, 0u);
    return glyph;
}

Bytes make_composite_glyph(std::uint16_t component) {
    Bytes glyph(14, 0u);
    put_u16(glyph, 0u, 0xFFFFu);
    put_u16(glyph, 10u, 0x0000u);
    put_u16(glyph, 12u, component);
    return glyph;
}

Bytes make_short_loca(const std::vector<std::uint32_t>& physicalOffsets) {
    Bytes loca(physicalOffsets.size() * 2u, 0u);
    for (std::size_t i = 0; i < physicalOffsets.size(); ++i) {
        put_u16(loca, i * 2u, static_cast<std::uint16_t>(physicalOffsets[i] / 2u));
    }
    return loca;
}

BuiltFont make_valid_true_type() {
    Bytes glyf;
    const Bytes glyph = make_simple_glyph();
    glyf.insert(glyf.end(), glyph.begin(), glyph.end());
    glyf.insert(glyf.end(), glyph.begin(), glyph.end());
    const Bytes loca = make_short_loca({0u, 10u, 20u});
    return build_font(0x00010000u,
                      {
                          TableSpec{kHeadTag, make_head(0)},
                          TableSpec{kMaxpTag, make_maxp(2u, 2u)},
                          TableSpec{kLocaTag, loca},
                          TableSpec{kGlyfTag, glyf},
                      });
}

Bytes make_cff2_index(const std::vector<Bytes>& items) {
    Bytes index;
    index.resize(4u, 0u);
    put_u32(index, 0u, static_cast<std::uint32_t>(items.size()));
    if (items.empty()) {
        return index;
    }
    std::vector<std::uint32_t> offsets;
    offsets.push_back(1u);
    for (const Bytes& item : items) {
        offsets.push_back(offsets.back() +
                          static_cast<std::uint32_t>(item.size()));
    }
    std::uint8_t offSize = 1u;
    while (offSize < 4u &&
           offsets.back() >= (1u << (offSize * 8u))) {
        ++offSize;
    }
    index.push_back(offSize);
    for (std::uint32_t offset : offsets) {
        for (int shift = (static_cast<int>(offSize) - 1) * 8; shift >= 0;
             shift -= 8) {
            index.push_back(
                static_cast<std::uint8_t>(offset >> static_cast<std::uint32_t>(shift)));
        }
    }
    for (const Bytes& item : items) {
        index.insert(index.end(), item.begin(), item.end());
    }
    return index;
}

BuiltFont make_valid_cff2(const Bytes& charString) {
    const Bytes charStrings = make_cff2_index({charString});
    Bytes cff2;
    cff2.insert(cff2.end(), {2u, 0u, 5u, 0u, 6u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 15u, 17u});
    cff2.insert(cff2.end(), {0u, 0u, 0u, 0u});
    cff2.insert(cff2.end(), charStrings.begin(), charStrings.end());

    return build_font(0x4F54544Fu,
                      {
                          TableSpec{kHeadTag, make_head(0)},
                          TableSpec{kMaxpTag, make_maxp(1u, 0u, false)},
                          TableSpec{kCff2Tag, cff2},
                      });
}

BuiltFont make_cff2_maxstack_font(const Bytes& charString) {
    const Bytes charStrings = make_cff2_index({charString});
    Bytes cff2;
    cff2.insert(cff2.end(), {2u, 0u, 5u, 0u, 12u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 21u, 17u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 2u, 1u, 25u});
    cff2.insert(cff2.end(), {0u, 0u, 0u, 0u});
    cff2.insert(cff2.end(), charStrings.begin(), charStrings.end());

    return build_font(0x4F54544Fu,
                      {
                          TableSpec{kHeadTag, make_head(0)},
                          TableSpec{kMaxpTag, make_maxp(1u, 0u, false)},
                          TableSpec{kCff2Tag, cff2},
                      });
}

BuiltFont make_cff2_fdselect_font() {
    const Bytes path = {139u, 139u, 21u};
    const Bytes charStrings = make_cff2_index({path, path});
    const Bytes fdArray = make_cff2_index({{}, {}});
    const Bytes fdSelect = {3u, 0u, 1u, 0u, 0u, 0u, 0u, 2u};

    Bytes cff2;
    cff2.insert(cff2.end(), {2u, 0u, 5u, 0u, 20u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 29u, 17u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 43u, 12u, 36u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 51u, 12u, 37u});
    cff2.insert(cff2.end(), {0u, 0u, 0u, 0u});
    cff2.insert(cff2.end(), charStrings.begin(), charStrings.end());
    cff2.insert(cff2.end(), fdArray.begin(), fdArray.end());
    cff2.insert(cff2.end(), fdSelect.begin(), fdSelect.end());

    return build_font(0x4F54544Fu,
                      {
                          TableSpec{kHeadTag, make_head(0)},
                          TableSpec{kMaxpTag, make_maxp(2u, 0u, false)},
                          TableSpec{kCff2Tag, cff2},
                      });
}

BuiltFont make_cff2_local_subr_font(const Bytes& charString, const Bytes& localSubr);

BuiltFont make_cff2_cycle_font() {
    return make_cff2_local_subr_font({32u, 10u}, {32u, 10u});
}

BuiltFont make_cff2_local_subr_font(const Bytes& charString, const Bytes& localSubr) {
    const Bytes charStrings = make_cff2_index({charString});
    const Bytes localSubrs = make_cff2_index({localSubr});

    Bytes cff2;
    cff2.insert(cff2.end(), {2u, 0u, 5u, 0u, 13u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 22u, 17u, 29u, 0u, 0u, 0u,
                             31u, 12u, 36u});
    cff2.insert(cff2.end(), {0u, 0u, 0u, 0u});
    cff2.insert(cff2.end(), charStrings.begin(), charStrings.end());
    cff2.insert(cff2.end(), {0u, 0u, 0u, 1u, 1u, 1u, 12u, 29u, 0u, 0u,
                             0u, 6u, 29u, 0u, 0u, 0u, 49u, 18u});
    cff2.insert(cff2.end(), {29u, 0u, 0u, 0u, 6u, 19u});
    cff2.insert(cff2.end(), localSubrs.begin(), localSubrs.end());

    return build_font(0x4F54544Fu,
                      {
                          TableSpec{kHeadTag, make_head(0)},
                          TableSpec{kMaxpTag, make_maxp(1u, 0u, false)},
                          TableSpec{kCff2Tag, cff2},
                      });
}

bool has_code(const SfntAnalysisResult& result, SfntIssueCode code) {
    for (const SfntIssue& issue : result) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

void print_result(const std::string& test, const SfntAnalysisResult& result) {
    for (const SfntIssue& issue : result) {
        std::cerr << test << ": " << issue_code_name(issue.code) << " at "
                  << issue.offset << " [" << table_tag_string(issue.tableTag)
                  << "] " << issue.message << "\n";
    }
}

void test_valid_true_type() {
    const BuiltFont font = make_valid_true_type();
    const auto result = analyze_sfnt(font.bytes);
    check(result.empty(), "valid TrueType", "valid font produced issues");
    if (!result.empty()) {
        print_result("valid TrueType", result);
    }
}

void test_valid_cff2() {
    const BuiltFont font = make_valid_cff2({139u, 139u, 21u});
    const auto result = analyze_sfnt(font.bytes);
    check(result.empty(), "valid CFF2", "valid font produced issues");
    if (!result.empty()) {
        print_result("valid CFF2", result);
    }
}

void test_overlapping_tables() {
    BuiltFont font = make_valid_true_type();
    const std::size_t headAt = find_table_offset(font, kHeadTag);
    const std::size_t maxpAt = find_table_offset(font, kMaxpTag);
    for (std::size_t i = 0; i < font.tags.size(); ++i) {
        if (font.tags[i] == kMaxpTag) {
            put_u32(font.bytes, 12u + i * 16u + 8u,
                    static_cast<std::uint32_t>(headAt));
        }
    }
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::OverlappingTables), "table overlap",
          "overlap not reported");
    (void)maxpAt;
}

void test_checksum_mismatch() {
    BuiltFont font = make_valid_true_type();
    const std::size_t glyfAt = find_table_offset(font, kGlyfTag);
    font.bytes[glyfAt + 4u] ^= 0x01u;
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::TableChecksumMismatch),
          "checksum mismatch", "table checksum mismatch not reported");
}

void test_loca_not_monotonic() {
    const Bytes glyf(10u, 0u);
    const Bytes loca = make_short_loca({0u, 14u, 10u});
    const BuiltFont font = build_font(
        0x00010000u,
        {
            TableSpec{kHeadTag, make_head(0)},
            TableSpec{kMaxpTag, make_maxp(2u, 2u)},
            TableSpec{kLocaTag, loca},
            TableSpec{kGlyfTag, glyf},
        });
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::LocaOffsetNotMonotonic),
          "loca monotonicity", "non-monotonic loca not reported");
}

void test_composite_cycle() {
    Bytes glyf;
    const Bytes a = make_composite_glyph(1u);
    const Bytes b = make_composite_glyph(0u);
    glyf.insert(glyf.end(), a.begin(), a.end());
    glyf.insert(glyf.end(), b.begin(), b.end());
    const Bytes loca = make_short_loca({0u, 14u, 28u});
    const BuiltFont font = build_font(
        0x00010000u,
        {
            TableSpec{kHeadTag, make_head(0)},
            TableSpec{kMaxpTag, make_maxp(2u, 4u)},
            TableSpec{kLocaTag, loca},
            TableSpec{kGlyfTag, glyf},
        });
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::ComponentCycle),
          "composite cycle", "composite glyph cycle not reported");
}

void test_cff2_stack_overflow() {
    Bytes charString(300u, 139u);
    const BuiltFont font = make_valid_cff2(charString);
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::CharStringStackOverflow),
          "CFF2 stack overflow", "stack overflow not reported");
}

void test_cff2_subroutine_cycle() {
    const BuiltFont font = make_cff2_cycle_font();
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::SubroutineCallCycle),
          "CFF2 subroutine cycle", "subroutine call cycle not reported");
    if (!has_code(result, SfntIssueCode::SubroutineCallCycle)) {
        print_result("CFF2 subroutine cycle", result);
    }
}

void test_valid_cff2_local_subroutine() {
    const BuiltFont font =
        make_cff2_local_subr_font({32u, 10u}, {139u, 139u, 21u});
    const auto result = analyze_sfnt(font.bytes);
    check(result.empty(), "valid CFF2 local subr",
          "valid local subroutine font produced issues");
    if (!result.empty()) {
        print_result("valid CFF2 local subr", result);
    }
}

void test_cff2_maxstack() {
    Bytes charString(200u, 139u);
    charString.push_back(6u);  // hlineto consumes the full operand set
    const BuiltFont font = make_cff2_maxstack_font(charString);
    const auto result = analyze_sfnt(font.bytes);
    check(result.empty(), "CFF2 maxstack", "valid maxstack font produced issues");
    if (!result.empty()) {
        print_result("CFF2 maxstack", result);
    }
}

void test_cff2_fdselect() {
    const BuiltFont font = make_cff2_fdselect_font();
    const auto result = analyze_sfnt(font.bytes);
    check(result.empty(), "CFF2 FDSelect", "valid FDSelect font produced issues");
    if (!result.empty()) {
        print_result("CFF2 FDSelect", result);
    }
}

void test_cff2_stack_underflow() {
    const BuiltFont font = make_valid_cff2({21u});
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::CharStringStackUnderflow),
          "CFF2 stack underflow", "stack underflow not reported");
}

void test_component_depth_exceeded() {
    Bytes glyf;
    const Bytes a = make_composite_glyph(1u);
    const Bytes b = make_composite_glyph(2u);
    const Bytes c = make_simple_glyph();
    glyf.insert(glyf.end(), a.begin(), a.end());
    glyf.insert(glyf.end(), b.begin(), b.end());
    glyf.insert(glyf.end(), c.begin(), c.end());
    const Bytes loca = make_short_loca({0u, 14u, 28u, 38u});
    const BuiltFont font = build_font(
        0x00010000u,
        {
            TableSpec{kHeadTag, make_head(0)},
            TableSpec{kMaxpTag, make_maxp(3u, 1u)},
            TableSpec{kLocaTag, loca},
            TableSpec{kGlyfTag, glyf},
        });
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::ComponentDepthExceeded),
          "component depth", "component depth violation not reported");
}

void test_cff2_bad_index() {
    BuiltFont font = make_valid_cff2({139u, 139u, 21u});
    const std::size_t cff2At = find_table_offset(font, kCff2Tag);
    font.bytes[cff2At + 19u] = 0u;  // CharStrings INDEX offSize
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::MalformedCff2Index),
          "CFF2 INDEX", "invalid INDEX offSize not reported");
}

void test_bad_search_parameters() {
    BuiltFont font = make_valid_true_type();
    put_u16(font.bytes, 6u, 0xFFFFu);
    const auto result = analyze_sfnt(font.bytes);
    check(has_code(result, SfntIssueCode::InvalidSearchParameters),
          "search parameters", "bad searchRange not reported");
}

void test_mutation_smoke() {
    const std::vector<BuiltFont> corpus = {
        make_valid_true_type(),
        make_valid_cff2({139u, 139u, 21u}),
        make_cff2_cycle_font(),
    };
    SfntGuardConfig config;
    config.maxIssues = 16u;
    for (const BuiltFont& font : corpus) {
        for (std::size_t length = 0; length <= font.bytes.size(); ++length) {
            Bytes prefix(font.bytes.begin(),
                         font.bytes.begin() +
                             static_cast<std::ptrdiff_t>(length));
            (void)analyze_sfnt(prefix, config);
        }
        for (std::size_t at = 0; at < font.bytes.size(); at += 3u) {
            Bytes mutated = font.bytes;
            mutated[at] ^= 0x5Au;
            (void)analyze_sfnt(mutated, config);
        }
    }
}

}  // namespace

int main() {
    test_valid_true_type();
    test_valid_cff2();
    test_overlapping_tables();
    test_checksum_mismatch();
    test_loca_not_monotonic();
    test_composite_cycle();
    test_cff2_stack_overflow();
    test_cff2_subroutine_cycle();
    test_valid_cff2_local_subroutine();
    test_cff2_maxstack();
    test_cff2_fdselect();
    test_cff2_stack_underflow();
    test_component_depth_exceeded();
    test_cff2_bad_index();
    test_bad_search_parameters();
    test_mutation_smoke();

    if (failures.empty()) {
        std::cout << "all sfntguard tests passed\n";
        return EXIT_SUCCESS;
    }
    for (const Failure& failure : failures) {
        std::cerr << "FAIL [" << failure.test << "] " << failure.message << "\n";
    }
    return EXIT_FAILURE;
}
