#include "icc_validator.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

void check_error(const icc::ValidationResult& result, icc::ErrorCode expected,
                 const char* expected_name, int line) {
    ++g_checks;
    if (result.error.code != expected) {
        ++g_failures;
        std::cerr << "FAIL line " << line << ": expected " << expected_name
                  << ", got " << icc::to_string(result.error.code) << " ("
                  << result.error.message << ")\n";
    }
}

#define CHECK_ERROR(result, expected) \
    check_error((result), (expected), #expected, __LINE__)

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(a)) << 24U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 16U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 8U) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(d));
}

constexpr std::uint32_t kXyz = fourcc('X', 'Y', 'Z', ' ');
constexpr std::uint32_t kMft1 = fourcc('m', 'f', 't', '1');
constexpr std::uint32_t kMft2 = fourcc('m', 'f', 't', '2');
constexpr std::uint32_t kMab = fourcc('m', 'A', 'B', ' ');
constexpr std::uint32_t kCurv = fourcc('c', 'u', 'r', 'v');
constexpr std::uint32_t kPara = fourcc('p', 'a', 'r', 'a');
constexpr std::uint32_t kMluc = fourcc('m', 'l', 'u', 'c');

std::size_t align4(std::size_t value) {
    return (value + 3U) & ~static_cast<std::size_t>(3U);
}

void write_u8(std::vector<std::uint8_t>& data, std::size_t offset,
              std::uint8_t value) {
    data.at(offset) = value;
}

void write_u16(std::vector<std::uint8_t>& data, std::size_t offset,
               std::uint16_t value) {
    data.at(offset) = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data.at(offset + 1U) = static_cast<std::uint8_t>(value & 0xFFU);
}

void write_u32(std::vector<std::uint8_t>& data, std::size_t offset,
               std::uint32_t value) {
    data.at(offset) = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    data.at(offset + 1U) = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data.at(offset + 2U) = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data.at(offset + 3U) = static_cast<std::uint8_t>(value & 0xFFU);
}

struct TagSpec {
    std::uint32_t signature = 0;
    std::vector<std::uint8_t> data;
};

struct ExplicitTag {
    std::uint32_t signature = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t type = 0;
};

void initialize_header(std::vector<std::uint8_t>& profile,
                       std::uint32_t version) {
    write_u32(profile, 0, static_cast<std::uint32_t>(profile.size()));
    write_u32(profile, 8, version);
    write_u32(profile, 12, fourcc('m', 'n', 't', 'r'));
    write_u32(profile, 16, fourcc('R', 'G', 'B', ' '));
    write_u32(profile, 20, kXyz);
    write_u32(profile, 36, fourcc('a', 'c', 's', 'p'));
}

std::vector<std::uint8_t> make_profile(
    std::uint32_t version, const std::vector<TagSpec>& tags) {
    const std::size_t table_end = 132U + tags.size() * 12U;
    std::size_t cursor = align4(table_end);
    std::vector<std::uint32_t> offsets;
    offsets.reserve(tags.size());
    for (const TagSpec& tag : tags) {
        cursor = align4(cursor);
        offsets.push_back(static_cast<std::uint32_t>(cursor));
        cursor += tag.data.size();
    }

    std::vector<std::uint8_t> profile(cursor, 0);
    initialize_header(profile, version);
    write_u32(profile, 128, static_cast<std::uint32_t>(tags.size()));

    for (std::size_t index = 0; index < tags.size(); ++index) {
        const std::size_t entry = 132U + index * 12U;
        write_u32(profile, entry, tags[index].signature);
        write_u32(profile, entry + 4U, offsets[index]);
        write_u32(profile, entry + 8U,
                  static_cast<std::uint32_t>(tags[index].data.size()));
        std::copy(tags[index].data.begin(), tags[index].data.end(),
                  profile.begin() +
                      static_cast<std::ptrdiff_t>(offsets[index]));
    }
    return profile;
}

std::vector<std::uint8_t> make_explicit_profile(
    std::uint32_t version, const std::vector<ExplicitTag>& tags,
    std::size_t profile_size) {
    std::vector<std::uint8_t> profile(profile_size, 0);
    initialize_header(profile, version);
    const std::size_t table_end = 132U + tags.size() * 12U;
    write_u32(profile, 128, static_cast<std::uint32_t>(tags.size()));
    for (std::size_t index = 0; index < tags.size(); ++index) {
        const std::size_t entry = 132U + index * 12U;
        if (entry + 12U <= profile.size()) {
            write_u32(profile, entry, tags[index].signature);
            write_u32(profile, entry + 4U, tags[index].offset);
            write_u32(profile, entry + 8U, tags[index].size);
        }
        if (static_cast<std::size_t>(tags[index].offset) >= table_end &&
            static_cast<std::size_t>(tags[index].offset) + 4U <=
                profile.size()) {
            write_u32(profile, tags[index].offset, tags[index].type);
        }
    }
    return profile;
}

std::vector<std::uint8_t> make_curv(std::uint32_t count) {
    const std::size_t size =
        count == 0U ? 12U : (count == 1U ? 14U : 12U + count * 2U);
    std::vector<std::uint8_t> data(size, 0);
    write_u32(data, 0, kCurv);
    write_u32(data, 8, count);
    return data;
}

std::vector<std::uint8_t> make_para(std::uint16_t function_type) {
    std::size_t parameter_count = 0;
    switch (function_type) {
        case 0:
            parameter_count = 1;
            break;
        case 1:
            parameter_count = 3;
            break;
        case 2:
            parameter_count = 4;
            break;
        case 3:
            parameter_count = 5;
            break;
        case 4:
            parameter_count = 7;
            break;
        default:
            parameter_count = 7;
            break;
    }
    std::vector<std::uint8_t> data(12U + parameter_count * 4U, 0);
    write_u32(data, 0, kPara);
    write_u16(data, 8, function_type);
    return data;
}

std::vector<std::uint8_t> make_mluc(const std::vector<std::uint8_t>& text) {
    std::vector<std::uint8_t> data(28U + text.size(), 0);
    write_u32(data, 0, kMluc);
    write_u32(data, 8, 1);
    write_u32(data, 12, 12);
    write_u16(data, 16, 0x656EU);  // 'en'
    write_u16(data, 18, 0x5553U);  // 'US'
    write_u32(data, 20, static_cast<std::uint32_t>(text.size()));
    write_u32(data, 24, 28);
    std::copy(text.begin(), text.end(),
              data.begin() + static_cast<std::ptrdiff_t>(28U));
    return data;
}

std::vector<std::uint8_t> make_mft(std::uint32_t input_channels,
                                   std::uint32_t output_channels,
                                   std::uint32_t grid_points,
                                   std::uint32_t precision,
                                   bool include_clut) {
    const std::uint64_t table_bytes = 256U * precision;
    std::uint64_t total = 48U;
    total += input_channels * table_bytes;
    if (include_clut) {
        std::uint64_t product = 1U;
        for (std::uint32_t dimension = 0; dimension < input_channels;
             ++dimension) {
            product *= grid_points;
        }
        total += output_channels * product * precision;
    }
    total += output_channels * table_bytes;

    std::vector<std::uint8_t> data(static_cast<std::size_t>(total), 0);
    write_u32(data, 0, precision == 1U ? kMft1 : kMft2);
    write_u8(data, 8, static_cast<std::uint8_t>(input_channels));
    write_u8(data, 9, static_cast<std::uint8_t>(output_channels));
    if (precision == 1U) {
        write_u8(data, 10, static_cast<std::uint8_t>(grid_points));
    } else {
        write_u16(data, 10, static_cast<std::uint16_t>(grid_points));
    }
    return data;
}

std::vector<std::uint8_t> make_valid_mab(std::uint32_t type) {
    std::vector<std::uint8_t> data(220U, 0);
    write_u32(data, 0, type);
    write_u8(data, 8, 3);
    write_u8(data, 9, 3);
    write_u32(data, 12, 32);   // B curves
    write_u32(data, 16, 68);   // matrix
    write_u32(data, 20, 116);  // M curves
    write_u32(data, 24, 152);  // CLUT
    write_u32(data, 28, 184);  // A curves

    const std::vector<std::size_t> curve_offsets{
        32, 44, 56, 116, 128, 140, 184, 196, 208};
    for (const std::size_t offset : curve_offsets) {
        write_u32(data, offset, kCurv);
        write_u32(data, offset + 8U, 0);
    }

    write_u8(data, 152, 2);
    write_u8(data, 153, 2);
    write_u8(data, 154, 2);
    write_u8(data, 155, 1);
    return data;
}

std::vector<std::uint8_t> make_mab_with_overlap() {
    std::vector<std::uint8_t> data(80U, 0);
    write_u32(data, 0, kMab);
    write_u8(data, 8, 1);
    write_u8(data, 9, 1);
    write_u32(data, 12, 32);  // B curve starts here
    write_u32(data, 16, 32);  // matrix deliberately starts here too
    write_u32(data, 32, kCurv);
    write_u32(data, 40, 0);
    return data;
}

std::vector<std::uint8_t> make_mab_clut_bomb() {
    std::vector<std::uint8_t> data(60U, 0);
    write_u32(data, 0, kMab);
    write_u8(data, 8, 15);
    write_u8(data, 9, 3);
    write_u32(data, 24, 32);
    for (std::size_t index = 0; index < 15U; ++index) {
        write_u8(data, 32U + index, 255);
    }
    write_u8(data, 47, 1);
    return data;
}

void test_valid_profiles() {
    const auto v2 = make_profile(
        0x02100000U,
        {{fourcc('r', 'T', 'R', 'C'), make_curv(0)},
         {fourcc('A', '2', 'B', '0'), make_mft(1, 1, 2, 1, true)}});
    CHECK(icc::validate_profile(v2).ok());

    const auto v4 = make_profile(
        0x04300000U,
        {{fourcc('A', '2', 'B', '0'), make_valid_mab(kMab)},
         {fourcc('d', 'e', 's', 'c'),
          make_mluc({0x00U, 0x41U, 0x00U, 0x42U})}});
    CHECK(icc::validate_profile(v4).ok());

    const auto v4_b_to_a = make_profile(
        0x04300000U,
        {{fourcc('B', '2', 'A', '0'), make_valid_mab(fourcc('m', 'B', 'A', ' '))}});
    CHECK(icc::validate_profile(v4_b_to_a).ok());

    const auto v2_lut16 = make_profile(
        0x02100000U,
        {{fourcc('A', '2', 'B', '0'), make_mft(2, 2, 3, 2, true)}});
    CHECK(icc::validate_profile(v2_lut16).ok());

    icc::ProfileValidator wrapped;
    CHECK(wrapped.validate(v4).ok());
}

void test_header_rejections() {
    const auto base = make_profile(
        0x02100000U,
        {{fourcc('r', 'T', 'R', 'C'), make_curv(0)}});

    CHECK_ERROR(icc::validate_profile(nullptr, 0),
                icc::ErrorCode::NullInput);
    CHECK_ERROR(icc::validate_profile(base.data(), 100U),
                icc::ErrorCode::ProfileTooSmall);

    auto tail_smuggling = base;
    tail_smuggling.push_back(0xA5U);
    CHECK_ERROR(icc::validate_profile(tail_smuggling),
                icc::ErrorCode::ProfileSizeMismatch);

    auto truncated = base;
    truncated.resize(base.size() - 1U);
    write_u32(truncated, 0, static_cast<std::uint32_t>(truncated.size()));
    CHECK_ERROR(icc::validate_profile(truncated),
                icc::ErrorCode::TagOutOfBounds);

    auto bad_magic = base;
    write_u32(bad_magic, 36, fourcc('a', 'c', 's', 'x'));
    CHECK_ERROR(icc::validate_profile(bad_magic),
                icc::ErrorCode::BadMagic);

    auto bad_version = base;
    write_u32(bad_version, 8, 0x03000000U);
    CHECK_ERROR(icc::validate_profile(bad_version),
                icc::ErrorCode::UnsupportedVersion);

    auto bad_class = base;
    write_u32(bad_class, 12, fourcc('b', 'a', 'd', ' '));
    CHECK_ERROR(icc::validate_profile(bad_class),
                icc::ErrorCode::InvalidDeviceClass);

    auto bad_space = base;
    write_u32(bad_space, 16, fourcc('b', 'a', 'd', ' '));
    CHECK_ERROR(icc::validate_profile(bad_space),
                icc::ErrorCode::InvalidColorSpace);

    auto bad_pcs = base;
    write_u32(bad_pcs, 20, fourcc('C', 'M', 'Y', 'K'));
    CHECK_ERROR(icc::validate_profile(bad_pcs),
                icc::ErrorCode::InvalidPcs);

    auto bad_count = base;
    write_u32(bad_count, 128, 0x00FFFFFFU);
    CHECK_ERROR(icc::validate_profile(bad_count),
                icc::ErrorCode::TagTableOutOfBounds);
}

void test_tag_table_rejections() {
    constexpr std::uint32_t version = 0x02100000U;

    const auto duplicate = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 156, 16, kXyz},
         {fourcc('A', 'A', 'A', 'A'), 172, 16, kXyz}},
        192);
    CHECK_ERROR(icc::validate_profile(duplicate),
                icc::ErrorCode::DuplicateTagSignature);

    const auto partial = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 156, 20, kXyz},
         {fourcc('B', 'B', 'B', 'B'), 164, 20, kXyz}},
        200);
    CHECK_ERROR(icc::validate_profile(partial),
                icc::ErrorCode::PartialTagOverlap);

    const auto contained = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 156, 32, kXyz},
         {fourcc('B', 'B', 'B', 'B'), 164, 16, kXyz}},
        200);
    CHECK_ERROR(icc::validate_profile(contained),
                icc::ErrorCode::PartialTagOverlap);

    const auto exact_share = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 156, 20, kXyz},
         {fourcc('B', 'B', 'B', 'B'), 156, 20, kXyz}},
        176);
    CHECK(icc::validate_profile(exact_share).ok());

    const auto back_reference = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 128, 16, kXyz}},
        192);
    CHECK_ERROR(icc::validate_profile(back_reference),
                icc::ErrorCode::TagOffsetBeforeTagTable);

    const auto unaligned = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 158, 16, kXyz}},
        192);
    CHECK_ERROR(icc::validate_profile(unaligned),
                icc::ErrorCode::TagOffsetUnaligned);

    const auto range_overflow = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 0xFFFFFFF8U, 16, kXyz}},
        192);
    CHECK_ERROR(icc::validate_profile(range_overflow),
                icc::ErrorCode::TagRangeOverflow);

    const auto out_of_bounds = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 196, 16, kXyz}},
        200);
    CHECK_ERROR(icc::validate_profile(out_of_bounds),
                icc::ErrorCode::TagOutOfBounds);

    const auto tiny = make_explicit_profile(
        version,
        {{fourcc('A', 'A', 'A', 'A'), 156, 4, kXyz}},
        192);
    CHECK_ERROR(icc::validate_profile(tiny),
                icc::ErrorCode::TagSizeTooSmall);
}

void test_lut_bombs_and_limits() {
    constexpr std::uint32_t version = 0x02100000U;

    const auto exponent_overflow = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'),
          make_mft(15, 3, 255, 2, false)}});
    CHECK_ERROR(icc::validate_profile(exponent_overflow),
                icc::ErrorCode::ClutElementOverflow);

    const auto byte_overflow = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'),
          make_mft(8, 1, 255, 2, false)}});
    CHECK_ERROR(icc::validate_profile(byte_overflow),
                icc::ErrorCode::ClutByteOverflow);

    auto constrained = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'),
          make_mft(3, 3, 17, 1, false)}});
    icc::ValidationOptions options;
    options.max_clut_elements = std::numeric_limits<std::uint64_t>::max();
    options.max_clut_bytes = 1000U;
    CHECK_ERROR(icc::validate_profile(constrained, options),
                icc::ErrorCode::ClutLimitExceeded);

    const auto too_short = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'),
          make_mft(1, 1, 2, 1, false)}});
    CHECK_ERROR(icc::validate_profile(too_short),
                icc::ErrorCode::LutLengthExceedsTag);
}

void test_mab_offsets() {
    constexpr std::uint32_t version = 0x04300000U;

    const auto overlap = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'), make_mab_with_overlap()}});
    CHECK_ERROR(icc::validate_profile(overlap),
                icc::ErrorCode::SubOffsetOverlap);

    std::vector<std::uint8_t> outside(64U, 0);
    write_u32(outside, 0, kMab);
    write_u8(outside, 8, 1);
    write_u8(outside, 9, 1);
    write_u32(outside, 28, 64);
    const auto out_of_bounds = make_profile(
        version, {{fourcc('A', '2', 'B', '0'), outside}});
    CHECK_ERROR(icc::validate_profile(out_of_bounds),
                icc::ErrorCode::InvalidSubOffset);

    const auto clut_bomb = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'), make_mab_clut_bomb()}});
    CHECK_ERROR(icc::validate_profile(clut_bomb),
                icc::ErrorCode::ClutElementOverflow);

    std::vector<std::uint8_t> clut_outside(40U, 0);
    write_u32(clut_outside, 0, kMab);
    write_u8(clut_outside, 8, 1);
    write_u8(clut_outside, 9, 15);
    write_u32(clut_outside, 24, 32);
    write_u8(clut_outside, 32, 255);
    write_u8(clut_outside, 33, 2);
    const auto bad_clut_length = make_profile(
        version, {{fourcc('A', '2', 'B', '0'), clut_outside}});
    CHECK_ERROR(icc::validate_profile(bad_clut_length),
                icc::ErrorCode::InvalidSubOffset);

    icc::ValidationOptions tight_limit;
    tight_limit.max_clut_bytes = 10U;
    const auto limited = make_profile(
        version,
        {{fourcc('A', '2', 'B', '0'), make_valid_mab(kMab)}});
    CHECK_ERROR(icc::validate_profile(limited, tight_limit),
                icc::ErrorCode::ClutLimitExceeded);

    std::vector<std::uint8_t> misaligned(80U, 0);
    write_u32(misaligned, 0, kMab);
    write_u8(misaligned, 8, 1);
    write_u8(misaligned, 9, 1);
    write_u32(misaligned, 24, 33);
    const auto bad_alignment = make_profile(
        version, {{fourcc('A', '2', 'B', '0'), misaligned}});
    CHECK_ERROR(icc::validate_profile(bad_alignment),
                icc::ErrorCode::InvalidSubOffset);
}

void test_curves_and_text() {
    constexpr std::uint32_t version = 0x04300000U;

    for (std::uint16_t function_type = 0; function_type <= 4U;
         ++function_type) {
        const auto profile = make_profile(
            version,
            {{fourcc('p', 'a', 'r', 'a'), make_para(function_type)}});
        CHECK(icc::validate_profile(profile).ok());
    }

    const auto bad_para = make_profile(
        version,
        {{fourcc('p', 'a', 'r', 'a'), make_para(5)}});
    CHECK_ERROR(icc::validate_profile(bad_para),
                icc::ErrorCode::InvalidParametricCurve);

    auto truncated_para = make_para(0);
    truncated_para.resize(12U);
    const auto short_para = make_profile(
        version,
        {{fourcc('p', 'a', 'r', 'a'), truncated_para}});
    CHECK_ERROR(icc::validate_profile(short_para),
                icc::ErrorCode::InvalidParametricCurve);

    auto truncated_curv = make_curv(5);
    truncated_curv.resize(14U);
    const auto short_curv = make_profile(
        version,
        {{fourcc('r', 'T', 'R', 'C'), truncated_curv}});
    CHECK_ERROR(icc::validate_profile(short_curv),
                icc::ErrorCode::CurveTruncated);

    const auto valid_curv = make_profile(
        version,
        {{fourcc('r', 'T', 'R', 'C'), make_curv(3)}});
    CHECK(icc::validate_profile(valid_curv).ok());

    const auto good_mluc = make_profile(
        version,
        {{fourcc('d', 'e', 's', 'c'),
          make_mluc({0x00U, 0x48U, 0x00U, 0x69U})}});
    CHECK(icc::validate_profile(good_mluc).ok());

    auto odd_mluc = make_mluc({0x00U, 0x48U, 0x00U});
    const auto odd_profile = make_profile(
        version, {{fourcc('d', 'e', 's', 'c'), odd_mluc}});
    CHECK_ERROR(icc::validate_profile(odd_profile),
                icc::ErrorCode::InvalidMluc);

    auto outside_mluc = make_mluc({0x00U, 0x48U});
    write_u32(outside_mluc, 24, 30);
    const auto outside_profile = make_profile(
        version, {{fourcc('d', 'e', 's', 'c'), outside_mluc}});
    CHECK_ERROR(icc::validate_profile(outside_profile),
                icc::ErrorCode::InvalidMluc);

    auto bad_record_size = make_mluc({0x00U, 0x48U});
    write_u32(bad_record_size, 12, 8);
    const auto bad_record_profile = make_profile(
        version, {{fourcc('d', 'e', 's', 'c'), bad_record_size}});
    CHECK_ERROR(icc::validate_profile(bad_record_profile),
                icc::ErrorCode::InvalidMluc);

    std::vector<std::uint8_t> bad_table(16U, 0);
    write_u32(bad_table, 0, kMluc);
    write_u32(bad_table, 8, 2);
    write_u32(bad_table, 12, 12);
    const auto bad_table_profile = make_profile(
        version, {{fourcc('d', 'e', 's', 'c'), bad_table}});
    CHECK_ERROR(icc::validate_profile(bad_table_profile),
                icc::ErrorCode::InvalidMluc);
}

}  // namespace

int main() {
    test_valid_profiles();
    test_header_rejections();
    test_tag_table_rejections();
    test_lut_bombs_and_limits();
    test_mab_offsets();
    test_curves_and_text();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "All " << g_checks << " checks passed\n";
    return EXIT_SUCCESS;
}
