#include "ecoff_scan/ecoff_scanner.hpp"

#include <cstdint>
#include <cstring>
#include <limits>
#include <iostream>
#include <string>
#include <vector>

using ecoff_scan::IssueCode;
using ecoff_scan::ScanOptions;
using ecoff_scan::ScanReport;
using ecoff_scan::Verdict;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition   \
                      << '\n';                                                                   \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (false)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        const auto actual_value = (actual);                                                     \
        const auto expected_value = (expected);                                                  \
        if (!(actual_value == expected_value)) {                                                 \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__ << ": " #actual   \
                      << "=" << actual_value << " expected " #expected "=" << expected_value     \
                      << '\n';                                                                   \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (false)

void put_u16(std::vector<std::uint8_t> &image, std::size_t offset, std::uint16_t value,
              ecoff_scan::Endianness endian = ecoff_scan::Endianness::Little) {
    if (endian == ecoff_scan::Endianness::Little) {
        image[offset] = static_cast<std::uint8_t>(value);
        image[offset + 1] = static_cast<std::uint8_t>(value >> 8);
    } else {
        image[offset] = static_cast<std::uint8_t>(value >> 8);
        image[offset + 1] = static_cast<std::uint8_t>(value);
    }
}

void put_u32(std::vector<std::uint8_t> &image, std::size_t offset, std::uint32_t value,
              ecoff_scan::Endianness endian = ecoff_scan::Endianness::Little) {
    for (int i = 0; i < 4; ++i) {
        const int shift = endian == ecoff_scan::Endianness::Little ? i * 8 : 24 - i * 8;
        image[offset + i] = static_cast<std::uint8_t>((value >> shift) & 0xffu);
    }
}

void put_u64(std::vector<std::uint8_t> &image, std::size_t offset, std::uint64_t value,
              ecoff_scan::Endianness endian = ecoff_scan::Endianness::Little) {
    for (int i = 0; i < 8; ++i) {
        const int shift = endian == ecoff_scan::Endianness::Little ? i * 8 : 56 - i * 8;
        image[offset + i] = static_cast<std::uint8_t>((value >> shift) & 0xffu);
    }
}

void put_name(std::vector<std::uint8_t> &image, std::size_t offset, const char *name) {
    for (std::size_t i = 0; i < 8; ++i) {
        image[offset + i] = static_cast<std::uint8_t>(name[i] != '\0' ? name[i] : '\0');
        if (name[i] == '\0') break;
    }
}

std::vector<std::uint8_t> make_valid_mips_image(
    ecoff_scan::Endianness endian = ecoff_scan::Endianness::Little) {
    constexpr std::size_t kSize = 1200;
    constexpr std::size_t kHdrr = 256;
    constexpr std::size_t kSymbols = 512;
    constexpr std::size_t kAux = 600;
    constexpr std::size_t kStrings = 700;
    constexpr std::size_t kExtStrings = 760;
    constexpr std::size_t kExternal = 820;
    std::vector<std::uint8_t> image(kSize, 0);

    const std::uint16_t file_magic = endian == ecoff_scan::Endianness::Little ? 0x0162 : 0x0160;
    put_u16(image, 0, file_magic, endian);
    put_u16(image, 2, 1, endian);
    put_u32(image, 8, static_cast<std::uint32_t>(kHdrr), endian);
    put_u32(image, 12, 96, endian);

    put_name(image, 20, ".text");
    put_u32(image, 28, 0, endian);
    put_u32(image, 32, 0x1000, endian);
    put_u32(image, 36, 16, endian);
    put_u32(image, 40, 128, endian);
    put_u32(image, 44, 160, endian);
    put_u32(image, 48, 192, endian);
    put_u16(image, 52, 2, endian);
    put_u16(image, 54, 1, endian);
    put_u32(image, 56, 0x20, endian);

    for (std::size_t i = 0; i < 16; ++i) image[128 + i] = static_cast<std::uint8_t>(0x90 + i);

    auto reloc_bits = [&](std::uint32_t symbol, std::uint32_t type) {
        return endian == ecoff_scan::Endianness::Little
                   ? (symbol & 0x00ffffffu) | (type << 24)
                   : ((symbol & 0x00ffffffu) << 8) | ((type & 0x0fu) << 4);
    };
    put_u32(image, 160, 0x1000, endian);
    put_u32(image, 164, reloc_bits(0, 2), endian);
    put_u32(image, 168, 0x1004, endian);
    put_u32(image, 172, reloc_bits(1, 2), endian);

    put_u16(image, kHdrr + 0, 0x7009, endian);
    put_u16(image, kHdrr + 2, 0, endian);
    put_u32(image, kHdrr + 4, 0, endian);
    put_u32(image, kHdrr + 8, 0, endian);
    put_u32(image, kHdrr + 12, 0, endian);
    put_u32(image, kHdrr + 16, 0, endian);
    put_u32(image, kHdrr + 20, 0, endian);
    put_u32(image, kHdrr + 24, 0, endian);
    put_u32(image, kHdrr + 28, 0, endian);
    put_u32(image, kHdrr + 32, 3, endian);
    put_u32(image, kHdrr + 36, static_cast<std::uint32_t>(kSymbols), endian);
    put_u32(image, kHdrr + 40, 0, endian);
    put_u32(image, kHdrr + 44, 0, endian);
    put_u32(image, kHdrr + 48, 4, endian);
    put_u32(image, kHdrr + 52, static_cast<std::uint32_t>(kAux), endian);
    put_u32(image, kHdrr + 56, 16, endian);
    put_u32(image, kHdrr + 60, static_cast<std::uint32_t>(kStrings), endian);
    put_u32(image, kHdrr + 64, 12, endian);
    put_u32(image, kHdrr + 68, static_cast<std::uint32_t>(kExtStrings), endian);
    put_u32(image, kHdrr + 72, 0, endian);
    put_u32(image, kHdrr + 76, 0, endian);
    put_u32(image, kHdrr + 80, 0, endian);
    put_u32(image, kHdrr + 84, 0, endian);
    put_u32(image, kHdrr + 88, 1, endian);
    put_u32(image, kHdrr + 92, static_cast<std::uint32_t>(kExternal), endian);

    auto sym_aux_bits = [&](std::uint32_t aux_index) {
        return endian == ecoff_scan::Endianness::Little ? aux_index << 12
                                                          : aux_index & 0x000fffffu;
    };
    auto rndx_bits = [&](std::uint32_t symbol_index) {
        return endian == ecoff_scan::Endianness::Little ? symbol_index << 12
                                                         : symbol_index & 0x000fffffu;
    };

    for (std::uint32_t i = 0; i < 3; ++i) {
        const std::size_t offset = kSymbols + static_cast<std::size_t>(i) * 12;
        put_u32(image, offset, i * 2, endian);
        put_u32(image, offset + 4, 0x1000 + i * 4, endian);
        put_u32(image, offset + 8, sym_aux_bits(i), endian);
    }

    put_u32(image, kAux + 0, rndx_bits(1), endian);
    put_u32(image, kAux + 4, 0x12345678u, endian);
    put_u32(image, kAux + 8, rndx_bits(0), endian);
    put_u32(image, kAux + 12, 0xaaaaaaaa, endian);

    const char local_strings[] = "a\0b\0c\0";
    std::memcpy(image.data() + kStrings, local_strings, sizeof(local_strings) - 1);
    const char external_string[] = "ext\0";
    std::memcpy(image.data() + kExtStrings, external_string, sizeof(external_string) - 1);

    put_u32(image, kExternal + 0, 0, endian);
    put_u32(image, kExternal + 4, 0, endian);
    put_u32(image, kExternal + 8, 0, endian);
    put_u32(image, kExternal + 12, sym_aux_bits(3), endian);
    return image;
}

std::vector<std::uint8_t> make_valid_alpha_image() {
    constexpr std::size_t kSize = 1024;
    constexpr std::size_t kHdrr = 256;
    std::vector<std::uint8_t> image(kSize, 0);
    put_u16(image, 0, 0x0183);
    put_u16(image, 2, 1);
    put_u32(image, 4, 0);
    put_u64(image, 8, kHdrr);
    put_u32(image, 16, 144);
    put_u16(image, 20, 0);
    put_u16(image, 22, 0);
    put_name(image, 24, ".text");
    put_u16(image, 24 + 56, 0);
    put_u16(image, 24 + 58, 0);
    put_u32(image, 24 + 60, 0x20);
    put_u16(image, kHdrr + 0, 0x1992);
    return image;
}

void test_valid_images() {
    for (auto endian : {ecoff_scan::Endianness::Little, ecoff_scan::Endianness::Big}) {
        const std::vector<std::uint8_t> image = make_valid_mips_image(endian);
        const ScanReport report = ecoff_scan::scan_ecoff(image);
        if (!report.findings.empty()) {
            std::cerr << ecoff_scan::format_scan_report(report);
        }
        CHECK(report.completed);
        CHECK(report.verdict == Verdict::Clean);
        CHECK_EQ(report.findings.size(), 0u);
        CHECK_EQ(report.sections.size(), 1u);
        CHECK(report.symbol_header.has_value());
        if (report.symbol_header) {
            CHECK_EQ(report.symbol_header->magic,
                     endian == ecoff_scan::Endianness::Little ? 0x7009u : 0x7009u);
            CHECK_EQ(report.symbol_header->local_symbol_count, 3u);
            CHECK_EQ(report.symbol_header->auxiliary_count, 4u);
            CHECK_EQ(report.symbol_header->external_symbol_count, 1u);
        }
        CHECK(!report.reference_cycle_found);
        CHECK_EQ(report.graph_nodes_visited, 8u);
    }

    const ScanReport alpha = ecoff_scan::scan_ecoff(make_valid_alpha_image());
    if (!alpha.findings.empty()) std::cerr << ecoff_scan::format_scan_report(alpha);
    CHECK(alpha.completed);
    CHECK(alpha.verdict == Verdict::Clean);
    CHECK_EQ(alpha.findings.size(), 0u);
    CHECK(alpha.header.profile == ecoff_scan::ContainerProfile::Tru64Alpha64);
}

void test_basic_rejections() {
    ScanReport empty = ecoff_scan::scan_ecoff(nullptr, 0);
    CHECK(empty.completed);
    CHECK(empty.verdict == Verdict::Rejected);
    CHECK(empty.has_issue(IssueCode::EmptyImage));

    std::vector<std::uint8_t> empty_vector;
    CHECK(ecoff_scan::scan_ecoff(empty_vector).has_issue(IssueCode::EmptyImage));

    std::vector<std::uint8_t> bad_magic(64, 0);
    bad_magic[0] = 'M';
    bad_magic[1] = 'Z';
    const ScanReport magic_report = ecoff_scan::scan_ecoff(bad_magic);
    CHECK(magic_report.verdict == Verdict::Rejected);
    CHECK(magic_report.has_issue(IssueCode::InvalidFileMagic));
    CHECK(!ecoff_scan::looks_like_ecoff(bad_magic.data(), bad_magic.size()));

    std::vector<std::uint8_t> short_header = make_valid_mips_image();
    short_header.resize(10);
    const ScanReport truncated_header = ecoff_scan::scan_ecoff(short_header);
    CHECK(truncated_header.has_issue(IssueCode::TruncatedFileHeader));
    CHECK(truncated_header.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> truncated_section = make_valid_mips_image();
    truncated_section.resize(25);
    const ScanReport truncated_section_report = ecoff_scan::scan_ecoff(truncated_section);
    CHECK(truncated_section_report.completed);
    CHECK(truncated_section_report.has_issue(IssueCode::TruncatedSectionTable));
    CHECK(truncated_section_report.verdict == Verdict::Rejected);
}

void test_section_detection() {
    std::vector<std::uint8_t> raw_oob = make_valid_mips_image();
    put_u32(raw_oob, 40, 1190);
    const ScanReport raw_report = ecoff_scan::scan_ecoff(raw_oob);
    CHECK(raw_report.has_issue(IssueCode::SectionRawRangeOutOfBounds));
    CHECK(raw_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> reloc_oob = make_valid_mips_image();
    put_u16(reloc_oob, 52, 65535);
    put_u32(reloc_oob, 44, 160);
    const ScanReport reloc_report = ecoff_scan::scan_ecoff(reloc_oob);
    CHECK(reloc_report.has_issue(IssueCode::SectionRelocationRangeOutOfBounds));
    CHECK(reloc_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> overlap = make_valid_mips_image();
    put_u16(overlap, 2, 2);
    put_name(overlap, 60, ".data");
    put_u32(overlap, 68, 0);
    put_u32(overlap, 72, 0);
    put_u32(overlap, 76, 16);
    put_u32(overlap, 80, 128);
    put_u32(overlap, 84, 0);
    put_u32(overlap, 88, 0);
    put_u16(overlap, 92, 0);
    put_u16(overlap, 94, 0);
    put_u32(overlap, 96, 0x40);
    const ScanReport overlap_report = ecoff_scan::scan_ecoff(overlap);
    if (!overlap_report.has_issue(IssueCode::SectionIntervalOverlap)) {
        std::cerr << ecoff_scan::format_scan_report(overlap_report);
    }
    CHECK(overlap_report.has_issue(IssueCode::SectionIntervalOverlap));
    CHECK(overlap_report.verdict == Verdict::Rejected);
}

void test_hdrr_and_graph() {
    std::vector<std::uint8_t> hdrr_oob = make_valid_mips_image();
    put_u32(hdrr_oob, 256 + 36, 1190);
    const ScanReport hdrr_report = ecoff_scan::scan_ecoff(hdrr_oob);
    CHECK(hdrr_report.has_issue(IssueCode::HdrrSubtableRangeOutOfBounds));
    CHECK(hdrr_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> bad_hdrr_magic = make_valid_mips_image();
    put_u16(bad_hdrr_magic, 256, 0x1234);
    const ScanReport magic_report = ecoff_scan::scan_ecoff(bad_hdrr_magic);
    CHECK(magic_report.has_issue(IssueCode::InvalidSymbolHeaderMagic));
    CHECK(magic_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> cycle = make_valid_mips_image();
    put_u32(cycle, 600, 0);
    const ScanReport cycle_report = ecoff_scan::scan_ecoff(cycle);
    if (!cycle_report.reference_cycle_found) {
        std::cerr << ecoff_scan::format_scan_report(cycle_report);
    }
    CHECK(cycle_report.reference_cycle_found);
    CHECK(cycle_report.has_issue(IssueCode::ReferenceCycle));
    CHECK(cycle_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> bad_aux_index = make_valid_mips_image();
    put_u32(bad_aux_index, 512 + 8, 99u << 12);
    const ScanReport index_report = ecoff_scan::scan_ecoff(bad_aux_index);
    CHECK(index_report.has_issue(IssueCode::SymbolIndexOutOfRange));
    CHECK(index_report.verdict == Verdict::Rejected);

    std::vector<std::uint8_t> alpha_overflow = make_valid_alpha_image();
    put_u32(alpha_overflow, 256 + 16, 1);
    put_u64(alpha_overflow, 256 + 56, std::numeric_limits<std::uint64_t>::max());
    const ScanReport alpha_report = ecoff_scan::scan_ecoff(alpha_overflow);
    CHECK(alpha_report.has_issue(IssueCode::HdrrSubtableRangeOutOfBounds));
    CHECK(alpha_report.verdict == Verdict::Rejected);
}

void test_mutation_robustness() {
    const std::vector<std::uint8_t> base = make_valid_mips_image();
    for (std::size_t length = 0; length <= base.size(); ++length) {
        std::vector<std::uint8_t> image = base;
        image.resize(length);
        const ScanReport report = ecoff_scan::scan_ecoff(image);
        CHECK(report.completed);
    }

    std::vector<std::uint8_t> mutated = base;
    std::uint32_t state = 0x12345678u;
    for (int iteration = 0; iteration < 400; ++iteration) {
        state = state * 1664525u + 1013904223u;
        const std::size_t position = state % mutated.size();
        mutated[position] ^= static_cast<std::uint8_t>((state >> 8) & 0xffu);
        const ScanReport report = ecoff_scan::scan_ecoff(mutated);
        CHECK(report.completed);
    }
}

} // namespace

int main() {
    test_valid_images();
    test_basic_rejections();
    test_section_detection();
    test_hdrr_and_graph();
    test_mutation_robustness();
    if (g_failures == 0) {
        std::cout << "All ECOFF scanner tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed\n";
    return 1;
}
