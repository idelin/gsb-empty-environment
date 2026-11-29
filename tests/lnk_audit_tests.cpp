#include "lnk_audit/lnk_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

void put_u16(std::vector<u8>& bytes, std::size_t offset, u16 value) {
    bytes[offset] = static_cast<u8>(value & 0xFFU);
    bytes[offset + 1U] = static_cast<u8>((value >> 8U) & 0xFFU);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset] = static_cast<u8>(value & 0xFFU);
    bytes[offset + 1U] = static_cast<u8>((value >> 8U) & 0xFFU);
    bytes[offset + 2U] = static_cast<u8>((value >> 16U) & 0xFFU);
    bytes[offset + 3U] = static_cast<u8>((value >> 24U) & 0xFFU);
}

void append_u16(std::vector<u8>& bytes, u16 value) {
    bytes.push_back(static_cast<u8>(value & 0xFFU));
    bytes.push_back(static_cast<u8>((value >> 8U) & 0xFFU));
}

void append_u32(std::vector<u8>& bytes, u32 value) {
    bytes.push_back(static_cast<u8>(value & 0xFFU));
    bytes.push_back(static_cast<u8>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<u8>((value >> 16U) & 0xFFU));
    bytes.push_back(static_cast<u8>((value >> 24U) & 0xFFU));
}

void append_zeros(std::vector<u8>& bytes, std::size_t count) {
    bytes.insert(bytes.end(), count, static_cast<u8>(0));
}

std::vector<u8> utf16le(const std::string& value) {
    std::vector<u8> bytes;
    bytes.reserve(value.size() * 2U);
    for (const char character : value) {
        append_u16(bytes, static_cast<u16>(character));
    }
    return bytes;
}

void append_fixed_ansi(std::vector<u8>& bytes, const std::string& value,
                       std::size_t length) {
    const std::size_t copied = value.size() < length ? value.size() : length;
    for (std::size_t index = 0U; index < copied; ++index) {
        bytes.push_back(static_cast<u8>(value[index]));
    }
    if (copied < length) {
        append_zeros(bytes, length - copied);
    }
}

void append_fixed_utf16(std::vector<u8>& bytes, const std::string& value,
                        std::size_t byte_length) {
    const std::vector<u8> encoded = utf16le(value);
    const std::size_t copied =
        encoded.size() < byte_length ? encoded.size() : byte_length;
    bytes.insert(bytes.end(), encoded.begin(),
                 encoded.begin() + static_cast<std::ptrdiff_t>(copied));
    if (copied < byte_length) {
        append_zeros(bytes, byte_length - copied);
    }
}

void append_string_data(std::vector<u8>& bytes, const std::string& value,
                        bool unicode) {
    if (unicode) {
        const std::vector<u8> encoded = utf16le(value);
        const std::size_t units = encoded.size() / 2U;
        append_u16(bytes, static_cast<u16>(units));
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    } else {
        append_u16(bytes, static_cast<u16>(value.size()));
        for (const char character : value) {
            bytes.push_back(static_cast<u8>(character));
        }
    }
}

struct FixtureOptions {
    std::string local_target = "C:\\Users\\Public\\Documents\\audit.txt";
    std::string relative_path = "..\\Documents\\audit.txt";
    std::string working_dir = "C:\\Users\\Public\\Documents";
    std::string arguments = "--open";
    std::string icon_location = "C:\\Windows\\System32\\shell32.dll,0";
    std::string env_ansi;
    std::string env_unicode;
    bool unicode_strings = true;
    bool unicode_link_info = true;
    bool network_link = false;
    std::string network_share = "\\\\server\\share";
    std::string network_suffix = "\\payload.txt";
    bool include_tracker = true;
    bool include_environment = true;
    bool duplicate_environment = false;
    u32 environment_block_size = 0x314U;
    std::size_t overlay_length = 0U;
    bool corrupt_clsid = false;
    bool corrupt_idlist_item_size = false;
    bool corrupt_tracker_size = false;
};

struct BuiltFixture {
    std::vector<u8> bytes;
    std::size_t id_list_offset = 0U;
    std::size_t link_info_offset = 0U;
    std::size_t strings_offset = 0U;
    std::size_t tracker_offset = 0U;
    std::size_t environment_offset = 0U;
    std::size_t terminal_offset = 0U;
};

void append_environment_block(std::vector<u8>& bytes, const std::string& ansi,
                              const std::string& unicode, u32 block_size) {
    append_u32(bytes, block_size);
    append_u32(bytes, 0xA0000001U);
    append_fixed_ansi(bytes, ansi, 260U);
    append_fixed_utf16(bytes, unicode, 520U);
}

BuiltFixture build_fixture(const FixtureOptions& options) {
    BuiltFixture fixture;
    std::vector<u8>& bytes = fixture.bytes;
    bytes.assign(76U, static_cast<u8>(0));

    put_u32(bytes, 0U, 0x0000004CU);
    static constexpr u8 kClsid[16] = {
        0x01U, 0x02U, 0x14U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x46U,
    };
    for (std::size_t index = 0U; index < 16U; ++index) {
        bytes[4U + index] = kClsid[index];
    }
    if (options.corrupt_clsid) {
        bytes[4U] = 0x7FU;
    }

    u32 flags = 0x00000001U | 0x00000002U | 0x00000004U | 0x00000008U |
                0x00000010U | 0x00000020U | 0x00000040U;
    if (options.unicode_strings) {
        flags |= 0x00000080U;
    }
    if (options.include_environment) {
        flags |= 0x00000200U;
    }
    put_u32(bytes, 20U, flags);
    put_u32(bytes, 24U, 0x00000020U);
    put_u32(bytes, 60U, 1U);

    fixture.id_list_offset = bytes.size();
    append_u32(bytes, 16U);
    append_u16(bytes, 10U);
    append_zeros(bytes, 8U);
    append_u16(bytes, 0U);
    if (options.corrupt_idlist_item_size) {
        put_u16(bytes, fixture.id_list_offset + 4U, 0xFFFFU);
    }

    fixture.link_info_offset = bytes.size();
    std::vector<u8> link;
    if (!options.network_link) {
        const std::size_t link_header_size =
            options.unicode_link_info ? 0x24U : 0x1CU;
        link.resize(link_header_size, static_cast<u8>(0));
        put_u32(link, 4U, static_cast<u32>(link_header_size));
        put_u32(link, 8U, 0x00000001U);

        const std::size_t volume_offset = link.size();
        append_u32(link, 0x00000011U);
        append_u32(link, 3U);
        append_u32(link, 0x307A8A81U);
        append_u32(link, 0x00000010U);
        link.push_back(0U);

        const std::size_t local_ansi_offset = link.size();
        for (const char character : options.local_target) {
            link.push_back(static_cast<u8>(character));
        }
        link.push_back(0U);

        std::size_t local_unicode_offset = 0U;
        if (options.unicode_link_info) {
            local_unicode_offset = link.size();
            const std::vector<u8> local_unicode = utf16le(options.local_target);
            link.insert(link.end(), local_unicode.begin(), local_unicode.end());
            link.push_back(0U);
            link.push_back(0U);
        }

        const std::size_t suffix_ansi_offset = link.size();
        link.push_back(0U);

        std::size_t suffix_unicode_offset = 0U;
        if (options.unicode_link_info) {
            suffix_unicode_offset = link.size();
            link.push_back(0U);
            link.push_back(0U);
        }

        put_u32(link, 0U, static_cast<u32>(link.size()));
        put_u32(link, 12U, static_cast<u32>(volume_offset));
        put_u32(link, 16U, static_cast<u32>(local_ansi_offset));
        put_u32(link, 20U, 0U);
        put_u32(link, 24U, static_cast<u32>(suffix_ansi_offset));
        if (options.unicode_link_info) {
            put_u32(link, 28U, static_cast<u32>(local_unicode_offset));
            put_u32(link, 32U, static_cast<u32>(suffix_unicode_offset));
        }
    } else {
        link.resize(0x1CU, static_cast<u8>(0));
        put_u32(link, 4U, 0x0000001CU);
        put_u32(link, 8U, 0x00000002U);

        const std::size_t network_offset = link.size();
        const std::size_t network_start = link.size();
        append_u32(link, 0U);
        append_u32(link, 0U);
        append_u32(link, 0x00000014U);
        append_u32(link, 0U);
        append_u32(link, 0U);
        for (const char character : options.network_share) {
            link.push_back(static_cast<u8>(character));
        }
        link.push_back(0U);
        put_u32(link, network_start,
                static_cast<u32>(link.size() - network_start));

        const std::size_t suffix_offset = link.size();
        for (const char character : options.network_suffix) {
            link.push_back(static_cast<u8>(character));
        }
        link.push_back(0U);

        put_u32(link, 0U, static_cast<u32>(link.size()));
        put_u32(link, 12U, 0U);
        put_u32(link, 16U, 0U);
        put_u32(link, 20U, static_cast<u32>(network_offset));
        put_u32(link, 24U, static_cast<u32>(suffix_offset));
    }
    bytes.insert(bytes.end(), link.begin(), link.end());

    fixture.strings_offset = bytes.size();
    append_string_data(bytes, "Audit Report", options.unicode_strings);
    append_string_data(bytes, options.relative_path, options.unicode_strings);
    append_string_data(bytes, options.working_dir, options.unicode_strings);
    append_string_data(bytes, options.arguments, options.unicode_strings);
    append_string_data(bytes, options.icon_location, options.unicode_strings);

    if (options.include_tracker) {
        fixture.tracker_offset = bytes.size();
        append_u32(bytes, 0x00000060U);
        append_u32(bytes, 0xA0000003U);
        append_u32(bytes, 0x00000058U);
        append_u32(bytes, 0U);
        append_zeros(bytes, 0x60U - 16U);
        if (options.corrupt_tracker_size) {
            put_u32(bytes, fixture.tracker_offset, 0x00000058U);
        }
    }

    if (options.include_environment) {
        const std::string ansi =
            options.env_ansi.empty() ? options.local_target : options.env_ansi;
        const std::string unicode =
            options.env_unicode.empty() ? options.local_target : options.env_unicode;
        fixture.environment_offset = bytes.size();
        append_environment_block(bytes, ansi, unicode,
                                 options.environment_block_size);
        if (options.duplicate_environment) {
            append_environment_block(bytes, ansi, unicode, 0x314U);
        }
    }

    fixture.terminal_offset = bytes.size();
    append_u32(bytes, 0U);
    for (std::size_t index = 0U; index < options.overlay_length; ++index) {
        bytes.push_back(static_cast<u8>(0xA5U));
    }
    return fixture;
}

struct TestRunner {
    int failures = 0;

    void check(bool condition, const char* expression, int line) {
        if (!condition) {
            ++failures;
            std::cerr << "FAIL line " << line << ": " << expression << '\n';
        }
    }
};

#define CHECK(condition) runner.check((condition), #condition, __LINE__)

void test_valid_fixture(TestRunner& runner) {
    FixtureOptions options;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(result.ok());
    CHECK(result.findings.empty());
}

void test_valid_ansi_link_info_header(TestRunner& runner) {
    FixtureOptions options;
    options.unicode_link_info = false;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(result.ok());
}

void test_valid_network_link_info(TestRunner& runner) {
    FixtureOptions options;
    options.network_link = true;
    options.include_environment = false;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(result.ok());
}

void test_invalid_clsid(TestRunner& runner) {
    FixtureOptions options;
    options.corrupt_clsid = true;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ClsidMismatch));
}

void test_truncated_idlist(TestRunner& runner) {
    FixtureOptions options;
    options.corrupt_idlist_item_size = true;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::IdListItemTruncated));
}

void test_idlist_trailing_data(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    put_u16(fixture.bytes, fixture.id_list_offset + 4U, 0U);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::IdListTrailingData));
}

void test_obfuscated_arguments(TestRunner& runner) {
    FixtureOptions options;
    options.arguments =
        std::string(64U, ' ') + "cmd.exe /c calc.exe";
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::StringDataObfuscation));
    const lnk_audit::Finding* finding =
        result.first(lnk_audit::AuditCode::StringDataObfuscation);
    CHECK(finding != nullptr);
    if (finding != nullptr) {
        CHECK(finding->offset > fixture.strings_offset);
        CHECK(finding->length > 64U);
    }
}

void test_embedded_nul_in_arguments(TestRunner& runner) {
    FixtureOptions options;
    options.arguments = std::string("visible arguments", 9U) +
                        std::string(1U, '\0') + "hidden.exe /c calc.exe";
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::StringDataEmbeddedNul));
}

void test_truncated_string_data(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    put_u16(fixture.bytes, fixture.strings_offset, 0xFFFFU);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::StringDataTruncated));
}

void test_extra_data_length_mismatch(TestRunner& runner) {
    FixtureOptions options;
    options.environment_block_size = 0x313U;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataKnownBlockLengthMismatch));
}

void test_extra_data_block_truncation(TestRunner& runner) {
    FixtureOptions options;
    options.corrupt_tracker_size = true;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataKnownBlockLengthMismatch));
}

void test_extra_data_block_out_of_range(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    put_u32(fixture.bytes, fixture.tracker_offset, 0x00100000U);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataBlockTruncated));
}

void test_extra_data_short_terminal_block(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    put_u32(fixture.bytes, fixture.terminal_offset, 1U);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataBlockSizeInvalid));
}

void test_link_info_offset_out_of_range(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    put_u32(fixture.bytes, fixture.link_info_offset + 16U, 0xFFFFFFFFU);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::LinkInfoOffsetOutOfRange));
}

void test_environment_path_conflict(TestRunner& runner) {
    FixtureOptions options;
    options.env_ansi = "\\\\evil.example\\share\\payload.exe";
    options.env_unicode = options.env_ansi;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::TargetPathConflict));
    CHECK(result.has(lnk_audit::AuditCode::SuspiciousEnvironmentTarget));
}

void test_environment_ansi_unicode_mismatch(TestRunner& runner) {
    FixtureOptions options;
    options.env_ansi = options.local_target;
    options.env_unicode = "\\\\evil.example\\share\\payload.exe";
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::EnvironmentAnsiUnicodeMismatch));
    CHECK(result.has(lnk_audit::AuditCode::TargetPathConflict));
}

void test_environment_without_unicode_copy(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    for (std::size_t index = 0U; index < 520U; ++index) {
        fixture.bytes[fixture.environment_offset + 268U + index] = 0U;
    }
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(result.ok());
}

void test_comspec_environment_target(TestRunner& runner) {
    FixtureOptions options;
    options.env_ansi = "%COMSPEC% /c calc.exe";
    options.env_unicode = options.env_ansi;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::SuspiciousEnvironmentTarget));
    CHECK(result.has(lnk_audit::AuditCode::TargetPathConflict));
}

void test_duplicate_extra_data_block(TestRunner& runner) {
    FixtureOptions options;
    options.duplicate_environment = true;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataDuplicateBlock));
}

void test_overlay_payload(TestRunner& runner) {
    FixtureOptions options;
    options.overlay_length = 7U;
    const BuiltFixture fixture = build_fixture(options);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    const lnk_audit::Finding* finding =
        result.first(lnk_audit::AuditCode::OverlayPayloadDetected);
    CHECK(finding != nullptr);
    if (finding != nullptr) {
        CHECK(finding->offset == fixture.terminal_offset + 4U);
        CHECK(finding->length == 7U);
    }
}

void test_missing_extra_data_terminator(TestRunner& runner) {
    FixtureOptions options;
    BuiltFixture fixture = build_fixture(options);
    fixture.bytes.resize(fixture.terminal_offset);
    const lnk_audit::AuditResult result = lnk_audit::audit(fixture.bytes);
    CHECK(!result.ok());
    CHECK(result.has(lnk_audit::AuditCode::ExtraDataMissingTerminator));
}

}  // namespace

int main() {
    TestRunner runner;
    test_valid_fixture(runner);
    test_valid_ansi_link_info_header(runner);
    test_valid_network_link_info(runner);
    test_invalid_clsid(runner);
    test_truncated_idlist(runner);
    test_idlist_trailing_data(runner);
    test_obfuscated_arguments(runner);
    test_embedded_nul_in_arguments(runner);
    test_truncated_string_data(runner);
    test_extra_data_length_mismatch(runner);
    test_extra_data_block_truncation(runner);
    test_extra_data_block_out_of_range(runner);
    test_extra_data_short_terminal_block(runner);
    test_link_info_offset_out_of_range(runner);
    test_environment_path_conflict(runner);
    test_environment_ansi_unicode_mismatch(runner);
    test_environment_without_unicode_copy(runner);
    test_comspec_environment_target(runner);
    test_duplicate_extra_data_block(runner);
    test_overlay_payload(runner);
    test_missing_extra_data_terminator(runner);

    if (runner.failures != 0) {
        std::cerr << runner.failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All lnk_audit tests passed\n";
    return 0;
}
