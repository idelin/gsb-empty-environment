#include "prefetch_safety/prefetch_safety.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using prefetch_safety::Finding;
using prefetch_safety::FindingCode;
using prefetch_safety::Report;

constexpr std::size_t kCommonHeaderEnd = 0x54;

int g_check_count = 0;
int g_failure_count = 0;

void check_true(bool condition, const char* expression, const char* file, int line,
                const std::string& detail = {}) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "CHECK FAILED at " << file << ':' << line << " for " << expression;
        if (!detail.empty()) {
            std::cerr << " (" << detail << ')';
        }
        std::cerr << '\n';
    }
}

#define CHECK(condition) \
    check_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    check_true((actual) == (expected), #actual " == " #expected, __FILE__, __LINE__, \
               std::string("actual=") + std::to_string(static_cast<long long>(actual)) + \
                   " expected=" + std::to_string(static_cast<long long>(expected)))

void put_u16(std::vector<std::uint8_t>& buffer, std::size_t offset, std::uint16_t value) {
    buffer[offset] = static_cast<std::uint8_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

void put_u32(std::vector<std::uint8_t>& buffer, std::size_t offset, std::uint32_t value) {
    buffer[offset] = static_cast<std::uint8_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    buffer[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    buffer[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

void put_u64(std::vector<std::uint8_t>& buffer, std::size_t offset, std::uint64_t value) {
    for (int byte = 0; byte < 8; ++byte) {
        buffer[offset + static_cast<std::size_t>(byte)] =
            static_cast<std::uint8_t>((value >> (byte * 8)) & 0xffULL);
    }
}

std::vector<std::uint8_t> encode_utf16le(const std::u16string& text, bool include_nul) {
    const std::size_t units = text.size() + (include_nul ? 1 : 0);
    std::vector<std::uint8_t> encoded(units * 2, 0);
    for (std::size_t index = 0; index < text.size(); ++index) {
        put_u16(encoded, index * 2, static_cast<std::uint16_t>(text[index]));
    }
    return encoded;
}

void write_utf16_field(std::vector<std::uint8_t>& buffer, std::size_t offset,
                       const std::u16string& text) {
    for (std::size_t index = 0; index < text.size(); ++index) {
        put_u16(buffer, offset + index * 2, static_cast<std::uint16_t>(text[index]));
    }
    put_u16(buffer, offset + text.size() * 2, 0);
}

struct BuiltSample {
    std::vector<std::uint8_t> bytes;
    std::uint32_t version = 23;
    std::size_t metrics_offset = 0;
    std::size_t chains_offset = 0;
    std::size_t strings_offset = 0;
    std::size_t volumes_offset = 0;
    std::size_t metrics_count = 0;
    std::size_t chain_count = 0;
    std::size_t strings_size = 0;
    std::size_t volume_size = 0;
    std::vector<std::uint32_t> metric_string_offsets;
};

std::size_t file_information_size(std::uint32_t version) {
    if (version == 17) {
        return 68;
    }
    if (version == 23) {
        return 156;
    }
    return 224;
}

std::size_t metrics_record_size(std::uint32_t version) {
    return version == 17 ? 20 : 32;
}

BuiltSample build_valid_sample(std::uint32_t version) {
    BuiltSample sample;
    sample.version = version;
    sample.metrics_count = 2;
    sample.chain_count = 4;
    sample.volume_size = 128;

    const std::vector<std::u16string> paths = {
        u"\\VOLUME{11111111-2222-3333-4444-555555555555}\\WINDOWS\\SYSTEM32\\KERNEL32.DLL",
        u"\\VOLUME{11111111-2222-3333-4444-555555555555}\\WINDOWS\\SYSTEM32\\NTDLL.DLL",
    };

    std::vector<std::uint8_t> string_blob;
    for (const std::u16string& path : paths) {
        sample.metric_string_offsets.push_back(static_cast<std::uint32_t>(string_blob.size()));
        const std::vector<std::uint8_t> encoded = encode_utf16le(path, true);
        string_blob.insert(string_blob.end(), encoded.begin(), encoded.end());
    }
    sample.strings_size = string_blob.size();

    const std::size_t metric_stride = metrics_record_size(version);
    std::vector<std::uint8_t> metrics_blob(sample.metrics_count * metric_stride, 0);
    for (std::size_t index = 0; index < sample.metrics_count; ++index) {
        const std::size_t record = index * metric_stride;
        put_u32(metrics_blob, record + 0, 100U + static_cast<std::uint32_t>(index * 7));
        put_u32(metrics_blob, record + 4, 12U + static_cast<std::uint32_t>(index));
        if (version == 17) {
            put_u32(metrics_blob, record + 8, sample.metric_string_offsets[index]);
            put_u32(metrics_blob, record + 12, static_cast<std::uint32_t>(paths[index].size()));
            put_u32(metrics_blob, record + 16, 0);
        } else {
            put_u32(metrics_blob, record + 8, 3);
            put_u32(metrics_blob, record + 12, sample.metric_string_offsets[index]);
            put_u32(metrics_blob, record + 16,
                    static_cast<std::uint32_t>(paths[index].size()));
            put_u32(metrics_blob, record + 20, 0);
            put_u64(metrics_blob, record + 24, 0x0001000000000000ULL | (index + 1));
        }
    }

    constexpr std::size_t kChainStride = 12;
    std::vector<std::uint8_t> chain_blob(sample.chain_count * kChainStride, 0);
    for (std::size_t index = 0; index < sample.chain_count; ++index) {
        const std::size_t record = index * kChainStride;
        const std::uint32_t next = index + 1 < sample.chain_count
                                       ? static_cast<std::uint32_t>(index + 1)
                                       : 0xffffffffU;
        put_u32(chain_blob, record + 0, next);
        put_u32(chain_blob, record + 4, 3U + static_cast<std::uint32_t>(index));
        chain_blob[record + 8] = 1;
        chain_blob[record + 9] = 2;
    }

    std::vector<std::uint8_t> volume_blob(sample.volume_size, 0);
    const std::u16string volume_path = u"\\Device\\HarddiskVolume1";
    constexpr std::uint32_t kVolumePathOffset = 64;
    put_u32(volume_blob, 0, kVolumePathOffset);
    put_u32(volume_blob, 4, static_cast<std::uint32_t>(volume_path.size() + 1));
    put_u64(volume_blob, 8, 0x01d8a00000000000ULL);
    put_u32(volume_blob, 16, 0x12345678U);
    const std::vector<std::uint8_t> encoded_volume_path = encode_utf16le(volume_path, true);
    std::copy(encoded_volume_path.begin(), encoded_volume_path.end(),
              volume_blob.begin() + kVolumePathOffset);

    std::size_t position = kCommonHeaderEnd + file_information_size(version);
    sample.metrics_offset = position;
    position += metrics_blob.size();
    sample.chains_offset = position;
    position += chain_blob.size();
    sample.strings_offset = position;
    position += string_blob.size();
    sample.volumes_offset = position;
    position += volume_blob.size();
    const std::size_t total_size = position;

    sample.bytes.assign(total_size, 0);
    std::vector<std::uint8_t>& file = sample.bytes;

    put_u32(file, 0x00, version);
    file[0x04] = static_cast<std::uint8_t>('S');
    file[0x05] = static_cast<std::uint8_t>('C');
    file[0x06] = static_cast<std::uint8_t>('C');
    file[0x07] = static_cast<std::uint8_t>('A');
    put_u32(file, 0x08, version == 17 ? 0x0fU : 0x11U);
    put_u32(file, 0x0c, static_cast<std::uint32_t>(total_size));
    write_utf16_field(file, 0x10, u"TEST.EXE");
    put_u32(file, 0x4c, 0xdeadbeefU);
    put_u32(file, 0x50, 0);

    put_u32(file, 0x54, static_cast<std::uint32_t>(sample.metrics_offset));
    put_u32(file, 0x58, static_cast<std::uint32_t>(sample.metrics_count));
    put_u32(file, 0x5c, static_cast<std::uint32_t>(sample.chains_offset));
    put_u32(file, 0x60, static_cast<std::uint32_t>(sample.chain_count));
    put_u32(file, 0x64, static_cast<std::uint32_t>(sample.strings_offset));
    put_u32(file, 0x68, static_cast<std::uint32_t>(sample.strings_size));
    put_u32(file, 0x6c, static_cast<std::uint32_t>(sample.volumes_offset));
    put_u32(file, 0x70, 1);
    put_u32(file, 0x74, static_cast<std::uint32_t>(sample.volume_size));

    if (version == 17) {
        put_u64(file, 0x78, 0x01d8a00000000000ULL);
        put_u32(file, 0x90, 7);
    } else if (version == 23) {
        put_u64(file, 0x80, 0x01d8a00000000000ULL);
        put_u32(file, 0x98, 7);
    } else {
        for (std::size_t index = 0; index < 8; ++index) {
            put_u64(file, 0x80 + index * 8, index == 0 ? 0x01d8a00000000000ULL : 0);
        }
    }

    std::copy(metrics_blob.begin(), metrics_blob.end(),
              file.begin() + static_cast<std::ptrdiff_t>(sample.metrics_offset));
    std::copy(chain_blob.begin(), chain_blob.end(),
              file.begin() + static_cast<std::ptrdiff_t>(sample.chains_offset));
    std::copy(string_blob.begin(), string_blob.end(),
              file.begin() + static_cast<std::ptrdiff_t>(sample.strings_offset));
    std::copy(volume_blob.begin(), volume_blob.end(),
              file.begin() + static_cast<std::ptrdiff_t>(sample.volumes_offset));

    return sample;
}

const Finding* find_finding(const Report& report, FindingCode code) {
    for (const Finding& finding : report.findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::size_t count_findings(const Report& report, FindingCode code) {
    std::size_t count = 0;
    for (const Finding& finding : report.findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

void print_findings(const Report& report) {
    for (const Finding& finding : report.findings) {
        std::cerr << "  finding: " << prefetch_safety::finding_code_to_string(finding.code)
                  << " " << finding.section << " @" << finding.offset << ": "
                  << finding.message << '\n';
    }
}

void test_normal_samples_for_all_versions() {
    const std::uint32_t versions[] = {17, 23, 26, 30};
    for (std::uint32_t version : versions) {
        BuiltSample sample = build_valid_sample(version);
        Report report = prefetch_safety::analyze(sample.bytes);
        if (!report.clean()) {
            std::cerr << "Normal v" << version << " sample unexpectedly had findings\n";
            print_findings(report);
        }
        CHECK(report.clean());
        CHECK_EQ(report.version, version);
        CHECK_EQ(report.signature, 0x41434353U);
        CHECK_EQ(report.actual_size, sample.bytes.size());
        CHECK_EQ(report.declared_file_size, sample.bytes.size());
        CHECK_EQ(report.sections.size(), 4U);
        CHECK_EQ(report.sections[0].record_size, metrics_record_size(version));
        CHECK_EQ(report.sections[1].record_size, 12U);
        for (const auto& section : report.sections) {
            CHECK(section.bounds_ok);
            CHECK(!section.overlap);
            CHECK(section.overlaps_with.empty());
        }
        CHECK_EQ(report.filenames.size(), 2U);
        for (const auto& filename : report.filenames) {
            CHECK(filename.valid);
            CHECK(!filename.text.empty());
        }
        CHECK_EQ(report.chain_nodes.size(), sample.chain_count);
        CHECK(report.chain_cycles.empty());
        CHECK_EQ(report.trailing_size, 0U);
        const std::string json = prefetch_safety::to_json_report(report);
        CHECK(json.find("\"version\": " + std::to_string(version)) != std::string::npos);
        CHECK(json.find("\"findings\": []") != std::string::npos);
        const std::string text = prefetch_safety::to_text_report(report);
        CHECK(text.find("no security findings") != std::string::npos);
    }
}

void test_header_validation_and_truncation() {
    const std::vector<std::uint8_t> empty;
    Report empty_report = prefetch_safety::analyze(empty);
    CHECK(empty_report.has_code(FindingCode::InputTooShort));

    BuiltSample bad_signature = build_valid_sample(23);
    bad_signature.bytes[4] = 'N';
    bad_signature.bytes[5] = 'O';
    bad_signature.bytes[6] = 'P';
    bad_signature.bytes[7] = 'E';
    Report signature_report = prefetch_safety::analyze(bad_signature.bytes);
    CHECK(signature_report.has_code(FindingCode::BadSignature));

    BuiltSample unknown_version = build_valid_sample(23);
    put_u32(unknown_version.bytes, 0x00, 99);
    Report version_report = prefetch_safety::analyze(unknown_version.bytes);
    CHECK(version_report.has_code(FindingCode::UnsupportedVersion));

    BuiltSample truncated = build_valid_sample(23);
    const std::vector<std::uint8_t> short_bytes(truncated.bytes.begin(),
                                                truncated.bytes.begin() + 20);
    Report truncated_report = prefetch_safety::analyze(short_bytes);
    CHECK(truncated_report.has_code(FindingCode::DescriptorTruncated));
    CHECK(truncated_report.has_code(FindingCode::DeclaredSizeMismatch));

    const std::vector<std::uint8_t> mam = {'M', 'A', 'M', 0x04, 0, 0, 0, 0};
    Report mam_report = prefetch_safety::analyze(mam);
    CHECK(mam_report.compressed_mam);
    CHECK(mam_report.has_code(FindingCode::CompressedMamContainer));
}

void test_declared_size_and_trailing_payload() {
    BuiltSample size_tamper = build_valid_sample(23);
    const std::size_t original_size = size_tamper.bytes.size();
    put_u32(size_tamper.bytes, 0x0c, static_cast<std::uint32_t>(original_size + 7));
    Report size_report = prefetch_safety::analyze(size_tamper.bytes);
    CHECK(size_report.has_code(FindingCode::DeclaredSizeMismatch));
    CHECK(!size_report.has_code(FindingCode::TrailingData));

    BuiltSample appended = build_valid_sample(23);
    const std::size_t baseline_size = appended.bytes.size();
    std::vector<std::uint8_t> hidden_payload = {
        0x4d, 0x5a, 0x90, 0x00, 0x03, 0x00, 0x00, 0x00,
        0x04, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
        0x48, 0x49, 0x44, 0x44, 0x45, 0x4e};
    const std::string marker = "PREFETCH_PAYLOAD_MARKER_2026";
    hidden_payload.insert(hidden_payload.end(), marker.begin(), marker.end());
    appended.bytes.insert(appended.bytes.end(), hidden_payload.begin(), hidden_payload.end());
    Report appended_report = prefetch_safety::analyze(appended.bytes);
    CHECK(appended_report.has_code(FindingCode::DeclaredSizeMismatch));
    const Finding* tail_finding = find_finding(appended_report, FindingCode::TrailingData);
    CHECK(tail_finding != nullptr);
    CHECK_EQ(appended_report.trailing_offset, baseline_size);
    CHECK_EQ(appended_report.trailing_size, hidden_payload.size());
    CHECK(!appended_report.trailing_preview.empty());
    CHECK_EQ(appended_report.trailing_preview[0], 0x4d);
    CHECK_EQ(appended_report.trailing_preview[1], 0x5a);

    BuiltSample clever_tail = build_valid_sample(30);
    const std::size_t clever_baseline = clever_tail.bytes.size();
    const std::vector<std::uint8_t> payload(48, 0x51);
    clever_tail.bytes.insert(clever_tail.bytes.end(), payload.begin(), payload.end());
    put_u32(clever_tail.bytes, 0x0c,
            static_cast<std::uint32_t>(clever_tail.bytes.size()));
    Report clever_report = prefetch_safety::analyze(clever_tail.bytes);
    CHECK(!clever_report.has_code(FindingCode::DeclaredSizeMismatch));
    CHECK(clever_report.has_code(FindingCode::TrailingData));
    CHECK_EQ(clever_report.trailing_offset, clever_baseline);
    CHECK_EQ(clever_report.trailing_size, payload.size());
}

void test_section_bounds_and_pairwise_overlap() {
    BuiltSample forged_count = build_valid_sample(23);
    put_u32(forged_count.bytes, 0x58, 100000);
    Report count_report = prefetch_safety::analyze(forged_count.bytes);
    const Finding* count_bounds = find_finding(count_report, FindingCode::SectionRangeOutOfBounds);
    CHECK(count_bounds != nullptr);
    CHECK(count_bounds != nullptr && count_bounds->section == "file_metrics");

    BuiltSample huge_string_size = build_valid_sample(17);
    put_u32(huge_string_size.bytes, 0x68, 0xffffffffU);
    Report string_bounds_report = prefetch_safety::analyze(huge_string_size.bytes);
    const Finding* string_bounds =
        find_finding(string_bounds_report, FindingCode::SectionRangeOutOfBounds);
    CHECK(string_bounds != nullptr);
    CHECK(string_bounds != nullptr && string_bounds->section == "filename_strings");

    BuiltSample overlap = build_valid_sample(23);
    put_u32(overlap.bytes, 0x54, 0x00000100U);  // metrics [0x100, 0x140)
    put_u32(overlap.bytes, 0x58, 2);
    put_u32(overlap.bytes, 0x5c, 0x00000110U);  // chains [0x110, 0x11c)
    put_u32(overlap.bytes, 0x60, 1);
    put_u32(overlap.bytes, 0x64, 0x00000118U);  // strings [0x118, 0x158)
    put_u32(overlap.bytes, 0x68, 64);
    put_u32(overlap.bytes, 0x6c, 0x0000011aU);  // volumes [0x11a, 0x15a)
    put_u32(overlap.bytes, 0x70, 1);
    put_u32(overlap.bytes, 0x74, 64);
    Report overlap_report = prefetch_safety::analyze(overlap.bytes);
    CHECK_EQ(count_findings(overlap_report, FindingCode::SectionsOverlap), 6U);
    CHECK_EQ(overlap_report.sections.size(), 4U);
    for (const auto& section : overlap_report.sections) {
        CHECK(section.overlap);
        CHECK_EQ(section.overlaps_with.size(), 3U);
    }
}

void test_filename_string_table_checks() {
    BuiltSample misaligned = build_valid_sample(23);
    put_u32(misaligned.bytes,
            misaligned.metrics_offset + 12,
            misaligned.metric_string_offsets[0] + 1);
    Report misaligned_report = prefetch_safety::analyze(misaligned.bytes);
    CHECK(misaligned_report.has_code(FindingCode::StringOffsetMisaligned));

    BuiltSample offset_out = build_valid_sample(23);
    put_u32(offset_out.bytes, offset_out.metrics_offset + 12,
            static_cast<std::uint32_t>(offset_out.strings_size + 10));
    Report offset_report = prefetch_safety::analyze(offset_out.bytes);
    CHECK(offset_report.has_code(FindingCode::StringOffsetOutOfBounds));

    BuiltSample missing_nul = build_valid_sample(26);
    put_u16(missing_nul.bytes,
            missing_nul.strings_offset + missing_nul.strings_size - 2, 0x0041U);
    Report nul_report = prefetch_safety::analyze(missing_nul.bytes);
    CHECK(nul_report.has_code(FindingCode::StringTableNotTerminated));
    CHECK(nul_report.has_code(FindingCode::StringTerminatorMismatch));

    BuiltSample odd_table = build_valid_sample(30);
    put_u32(odd_table.bytes, 0x68, static_cast<std::uint32_t>(odd_table.strings_size - 1));
    Report odd_report = prefetch_safety::analyze(odd_table.bytes);
    CHECK(odd_report.has_code(FindingCode::StringTableAlignment));

    BuiltSample shifted_table_start = build_valid_sample(17);
    put_u32(shifted_table_start.bytes, 0x64,
            static_cast<std::uint32_t>(shifted_table_start.strings_offset + 1));
    Report shifted_report = prefetch_safety::analyze(shifted_table_start.bytes);
    CHECK(shifted_report.has_code(FindingCode::StringTableAlignment));
}

void test_trace_chain_index_and_cycles() {
    BuiltSample bad_index = build_valid_sample(23);
    put_u32(bad_index.bytes, bad_index.chains_offset,
            static_cast<std::uint32_t>(bad_index.chain_count));
    Report index_report = prefetch_safety::analyze(bad_index.bytes);
    CHECK(index_report.has_code(FindingCode::ChainIndexOutOfRange));

    BuiltSample self_cycle = build_valid_sample(23);
    put_u32(self_cycle.bytes, self_cycle.chains_offset, 0);
    Report self_report = prefetch_safety::analyze(self_cycle.bytes);
    CHECK(self_report.has_code(FindingCode::ChainCycle));
    CHECK(!self_report.chain_cycles.empty());
    CHECK_EQ(self_report.chain_cycles.front().size(), 1U);
    CHECK_EQ(self_report.chain_cycles.front().front(), 0U);

    BuiltSample pair_cycle = build_valid_sample(26);
    put_u32(pair_cycle.bytes, pair_cycle.chains_offset + 0, 1);
    put_u32(pair_cycle.bytes, pair_cycle.chains_offset + 12, 0);
    Report pair_report = prefetch_safety::analyze(pair_cycle.bytes);
    CHECK(pair_report.has_code(FindingCode::ChainCycle));
    bool found_pair = false;
    for (const auto& cycle : pair_report.chain_cycles) {
        if (cycle.size() == 2 && cycle[0] == 0 && cycle[1] == 1) {
            found_pair = true;
        }
    }
    CHECK(found_pair);

    BuiltSample huge_index = build_valid_sample(30);
    put_u32(huge_index.bytes, huge_index.chains_offset, 0x12345678U);
    Report huge_report = prefetch_safety::analyze(huge_index.bytes);
    CHECK(huge_report.has_code(FindingCode::ChainIndexOutOfRange));
}

void test_analyze_file_roundtrip() {
    const char* tmp_directory = std::getenv("TMPDIR");
    const std::string directory = tmp_directory != nullptr ? tmp_directory : ".";
    const std::string path = directory + "/prefetch_safety_unit_test.pf";

    BuiltSample sample = build_valid_sample(30);
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        CHECK(output.good());
        output.write(reinterpret_cast<const char*>(sample.bytes.data()),
                     static_cast<std::streamsize>(sample.bytes.size()));
    }

    Report report = prefetch_safety::analyze_file(path);
    if (!report.clean()) {
        print_findings(report);
    }
    CHECK(report.clean());
    std::remove(path.c_str());

    Report missing = prefetch_safety::analyze_file(directory + "/does-not-exist-prefetch.pf");
    CHECK(missing.has_code(FindingCode::FileReadError));
}

void test_malformed_families_for_each_version() {
    const std::uint32_t versions[] = {17, 23, 26, 30};
    for (std::uint32_t version : versions) {
        BuiltSample bad_signature = build_valid_sample(version);
        bad_signature.bytes[4] = 'X';
        Report signature_report = prefetch_safety::analyze(bad_signature.bytes);
        CHECK(signature_report.has_code(FindingCode::BadSignature));

        BuiltSample trailing = build_valid_sample(version);
        trailing.bytes.push_back(0x51);
        Report trailing_report = prefetch_safety::analyze(trailing.bytes);
        CHECK(trailing_report.has_code(FindingCode::TrailingData));

        BuiltSample cycle = build_valid_sample(version);
        put_u32(cycle.bytes, cycle.chains_offset, 0);
        Report cycle_report = prefetch_safety::analyze(cycle.bytes);
        CHECK(cycle_report.has_code(FindingCode::ChainCycle));

        BuiltSample missing_nul = build_valid_sample(version);
        put_u16(missing_nul.bytes, missing_nul.strings_offset + missing_nul.strings_size - 2,
                0x0041U);
        Report nul_report = prefetch_safety::analyze(missing_nul.bytes);
        CHECK(nul_report.has_code(FindingCode::StringTableNotTerminated));

        BuiltSample overlap = build_valid_sample(version);
        put_u32(overlap.bytes, 0x64, static_cast<std::uint32_t>(overlap.chains_offset));
        Report overlap_report = prefetch_safety::analyze(overlap.bytes);
        CHECK(overlap_report.has_code(FindingCode::SectionsOverlap));

        BuiltSample forged_count = build_valid_sample(version);
        put_u32(forged_count.bytes, 0x58, 100000);
        Report count_report = prefetch_safety::analyze(forged_count.bytes);
        CHECK(count_report.has_code(FindingCode::SectionRangeOutOfBounds));
    }
}

}  // namespace

int main() {
    test_normal_samples_for_all_versions();
    test_header_validation_and_truncation();
    test_declared_size_and_trailing_payload();
    test_section_bounds_and_pairwise_overlap();
    test_filename_string_table_checks();
    test_trace_chain_index_and_cycles();
    test_analyze_file_roundtrip();
    test_malformed_families_for_each_version();

    std::cout << "Prefetch safety tests: " << g_check_count << " checks, "
              << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
