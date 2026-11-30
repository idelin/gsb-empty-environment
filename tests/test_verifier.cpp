#include "kmod_verifier/verifier.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using kmod_verifier::Diagnostic;
using kmod_verifier::ErrorCode;
using kmod_verifier::PagePermission;
using kmod_verifier::RelocationInfo;
using kmod_verifier::VmaMapping;
using kmod_verifier::VerificationOptions;
using kmod_verifier::VerificationReport;

constexpr std::uint32_t kSectionNull = 0U;
constexpr std::uint32_t kSectionProgbits = 1U;
constexpr std::uint32_t kSectionSymtab = 2U;
constexpr std::uint32_t kSectionStrtab = 3U;
constexpr std::uint32_t kSectionRela = 4U;
constexpr std::uint32_t kSectionNobits = 8U;

constexpr std::uint64_t kFlagWrite = 0x1U;
constexpr std::uint64_t kFlagAlloc = 0x2U;
constexpr std::uint64_t kFlagExec = 0x4U;

constexpr std::uint32_t kRelocation64 = 1U;
constexpr std::uint32_t kRelocationPc32 = 2U;
constexpr std::uint32_t kRelocationPlt32 = 4U;
constexpr std::uint32_t kRelocation32 = 10U;
constexpr std::uint32_t kRelocation32S = 11U;

int failures = 0;

void Check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

void ExpectOk(const VerificationReport& report, const char* label, int line) {
    if (!report.ok()) {
        std::cerr << "FAIL line " << line << ": " << label << " -> "
                  << kmod_verifier::ErrorCodeName(report.diagnostic.code)
                  << ": " << report.diagnostic.message << '\n';
        ++failures;
    }
}

void ExpectError(const VerificationReport& report, ErrorCode expected,
                 const char* label, int line) {
    if (report.ok()) {
        std::cerr << "FAIL line " << line << ": " << label
                  << " unexpectedly succeeded\n";
        ++failures;
        return;
    }
    if (report.diagnostic.code != expected) {
        std::cerr << "FAIL line " << line << ": " << label << " expected "
                  << kmod_verifier::ErrorCodeName(expected) << ", got "
                  << kmod_verifier::ErrorCodeName(report.diagnostic.code)
                  << ": " << report.diagnostic.message << '\n';
        ++failures;
    }
}

#define CHECK(expression) Check((expression), #expression, __LINE__)
#define EXPECT_OK(report, label) ExpectOk((report), (label), __LINE__)
#define EXPECT_ERROR(report, code, label) \
    ExpectError((report), (code), (label), __LINE__)

void PutLe16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void PutLe32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
    for (unsigned index = 0U; index < 4U; ++index) {
        bytes[offset + static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>(
                (value >> static_cast<unsigned>(index * 8U)) & 0xffU);
    }
}

void PutLe64(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint64_t value) {
    for (unsigned index = 0U; index < 8U; ++index) {
        bytes[offset + static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>(
                (value >> static_cast<unsigned>(index * 8U)) & 0xffU);
    }
}

std::uint64_t ReadLe64(const std::vector<std::uint8_t>& bytes,
                       std::size_t offset) {
    std::uint64_t value = 0U;
    for (unsigned index = 0U; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(
                     bytes[offset + static_cast<std::size_t>(index)])
                 << static_cast<unsigned>(index * 8U);
    }
    return value;
}

struct TestSection {
    std::string name;
    std::uint32_t type = kSectionProgbits;
    std::uint64_t flags = 0U;
    std::uint64_t alignment = 1U;
    std::uint64_t nobits_size = 0U;
    std::vector<std::uint8_t> data;
    std::uint32_t link = 0U;
    std::uint32_t info = 0U;
    std::uint64_t entry_size = 0U;
};

struct TestSymbol {
    std::string name;
    std::uint8_t info = 0U;
    std::uint16_t section_index = 0U;
    std::uint64_t value = 0U;
    std::uint64_t size = 0U;
};

struct TestRelocation {
    std::uint64_t offset = 0U;
    std::uint32_t type = 0U;
    std::uint32_t symbol = 0U;
    std::int64_t addend = 0;
};

struct StringTableData {
    std::vector<std::uint8_t> bytes;
    std::map<std::string, std::uint32_t> offsets;
};

StringTableData BuildStringTable(const std::vector<TestSymbol>& symbols) {
    StringTableData table;
    table.bytes.push_back(0U);
    table.offsets.emplace("", 0U);
    for (const TestSymbol& symbol : symbols) {
        if (symbol.name.empty() || table.offsets.count(symbol.name) != 0U) {
            continue;
        }
        table.offsets.emplace(
            symbol.name, static_cast<std::uint32_t>(table.bytes.size()));
        for (char character : symbol.name) {
            table.bytes.push_back(static_cast<std::uint8_t>(character));
        }
        table.bytes.push_back(0U);
    }
    return table;
}

std::vector<std::uint8_t> BuildSymbolTable(
    const std::vector<TestSymbol>& symbols,
    const StringTableData& strings) {
    std::vector<std::uint8_t> bytes(symbols.size() * 24U, 0U);
    for (std::size_t index = 0U; index < symbols.size(); ++index) {
        const TestSymbol& symbol = symbols[index];
        const std::size_t offset = index * 24U;
        PutLe32(bytes, offset, strings.offsets.at(symbol.name));
        bytes[offset + 4U] = symbol.info;
        PutLe16(bytes, offset + 6U, symbol.section_index);
        PutLe64(bytes, offset + 8U, symbol.value);
        PutLe64(bytes, offset + 16U, symbol.size);
    }
    return bytes;
}

std::vector<std::uint8_t> BuildRelaTable(
    const std::vector<TestRelocation>& relocations) {
    std::vector<std::uint8_t> bytes(relocations.size() * 24U, 0U);
    for (std::size_t index = 0U; index < relocations.size(); ++index) {
        const TestRelocation& relocation = relocations[index];
        const std::size_t offset = index * 24U;
        const std::uint64_t info =
            (static_cast<std::uint64_t>(relocation.symbol) << 32U) |
            static_cast<std::uint64_t>(relocation.type);
        PutLe64(bytes, offset, relocation.offset);
        PutLe64(bytes, offset + 8U, info);
        PutLe64(bytes, offset + 16U,
                static_cast<std::uint64_t>(relocation.addend));
    }
    return bytes;
}

std::uint64_t AlignValue(std::uint64_t value, std::uint64_t alignment) {
    if (alignment <= 1U) {
        return value;
    }
    const std::uint64_t remainder = value % alignment;
    return remainder == 0U ? value : value + alignment - remainder;
}

std::vector<std::uint8_t> BuildElf(
    const std::vector<TestSection>& input_sections) {
    std::vector<TestSection> sections = input_sections;
    std::size_t shstr_index = sections.size();
    for (std::size_t index = 0U; index < sections.size(); ++index) {
        if (sections[index].name == ".shstrtab") {
            shstr_index = index;
            break;
        }
    }
    if (sections.empty() || shstr_index == sections.size()) {
        return {};
    }

    std::vector<std::uint32_t> name_offsets(sections.size(), 0U);
    std::vector<std::uint8_t> section_names;
    section_names.push_back(0U);
    for (std::size_t index = 0U; index < sections.size(); ++index) {
        name_offsets[index] =
            static_cast<std::uint32_t>(section_names.size());
        for (char character : sections[index].name) {
            section_names.push_back(static_cast<std::uint8_t>(character));
        }
        section_names.push_back(0U);
    }
    sections[shstr_index].data = section_names;

    std::vector<std::uint64_t> section_offsets(sections.size(), 0U);
    std::vector<std::uint8_t> image(64U, 0U);
    std::uint64_t cursor = 64U;
    for (std::size_t index = 0U; index < sections.size(); ++index) {
        cursor = AlignValue(cursor, sections[index].alignment);
        if (cursor > image.size()) {
            image.resize(static_cast<std::size_t>(cursor), 0U);
        }
        section_offsets[index] = cursor;
        if (sections[index].type != kSectionNobits) {
            image.insert(image.end(), sections[index].data.begin(),
                         sections[index].data.end());
            cursor = static_cast<std::uint64_t>(image.size());
        }
    }

    const std::uint64_t section_header_offset = AlignValue(cursor, 8U);
    if (section_header_offset > image.size()) {
        image.resize(static_cast<std::size_t>(section_header_offset), 0U);
    }
    image.resize(
        static_cast<std::size_t>(section_header_offset) +
            sections.size() * 64U,
        0U);

    image[0] = 0x7fU;
    image[1] = static_cast<std::uint8_t>('E');
    image[2] = static_cast<std::uint8_t>('L');
    image[3] = static_cast<std::uint8_t>('F');
    image[4] = 2U;
    image[5] = 1U;
    image[6] = 1U;
    PutLe16(image, 16U, 1U);
    PutLe16(image, 18U, 62U);
    PutLe32(image, 20U, 1U);
    PutLe64(image, 40U, section_header_offset);
    PutLe16(image, 52U, 64U);
    PutLe16(image, 54U, 56U);
    PutLe16(image, 56U, 0U);
    PutLe16(image, 58U, 64U);
    PutLe16(image, 60U, static_cast<std::uint16_t>(sections.size()));
    PutLe16(image, 62U, static_cast<std::uint16_t>(shstr_index));

    for (std::size_t index = 0U; index < sections.size(); ++index) {
        const TestSection& section = sections[index];
        const std::size_t header =
            static_cast<std::size_t>(section_header_offset) + index * 64U;
        const std::uint64_t section_size =
            section.type == kSectionNobits ? section.nobits_size
                                           : static_cast<std::uint64_t>(
                                                 section.data.size());
        PutLe32(image, header, name_offsets[index]);
        PutLe32(image, header + 4U, section.type);
        PutLe64(image, header + 8U, section.flags);
        PutLe64(image, header + 16U, 0U);
        PutLe64(image, header + 24U, section_offsets[index]);
        PutLe64(image, header + 32U, section_size);
        PutLe32(image, header + 40U, section.link);
        PutLe32(image, header + 44U, section.info);
        PutLe64(image, header + 48U, section.alignment);
        PutLe64(image, header + 56U, section.entry_size);
    }
    return image;
}

TestSection MakeSection(const std::string& name, std::uint32_t type,
                        std::uint64_t flags, std::uint64_t alignment) {
    TestSection section;
    section.name = name;
    section.type = type;
    section.flags = flags;
    section.alignment = alignment;
    return section;
}

struct ValidFixture {
    std::vector<std::uint8_t> image;
    std::uint32_t text_index = 0U;
    std::uint32_t rela_text_index = 0U;
    std::uint32_t rodata_index = 0U;
    std::uint32_t data_index = 0U;
    std::uint32_t symtab_index = 0U;
    std::uint32_t strtab_index = 0U;
    std::uint32_t rela_data_index = 0U;
};

ValidFixture BuildValidFixture() {
    ValidFixture fixture;
    std::vector<TestSection> sections;
    sections.push_back(MakeSection("", kSectionNull, 0U, 0U));
    fixture.text_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(
        MakeSection(".text", kSectionProgbits, kFlagAlloc | kFlagExec, 16U));
    sections.back().data.resize(16U, 0U);
    fixture.rela_text_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(MakeSection(".rela.text", kSectionRela, 0U, 8U));
    fixture.rodata_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(
        MakeSection(".rodata", kSectionProgbits, kFlagAlloc, 8U));
    sections.back().data.resize(16U, 0U);
    fixture.data_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(
        MakeSection(".data", kSectionProgbits, kFlagAlloc | kFlagWrite, 8U));
    sections.back().data.resize(32U, 0U);
    sections.push_back(
        MakeSection(".bss", kSectionNobits, kFlagAlloc | kFlagWrite, 8U));
    sections.back().nobits_size = 16U;
    fixture.symtab_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(MakeSection(".symtab", kSectionSymtab, 0U, 8U));
    fixture.strtab_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(MakeSection(".strtab", kSectionStrtab, 0U, 1U));
    fixture.rela_data_index = static_cast<std::uint32_t>(sections.size());
    sections.push_back(MakeSection(".rela.data", kSectionRela, 0U, 8U));
    sections.push_back(MakeSection(".shstrtab", kSectionStrtab, 0U, 1U));

    const std::vector<TestSymbol> symbols = {
        TestSymbol{"", 0U, 0U, 0U, 0U},
        TestSymbol{"", 0x03U, 1U, 0U, 0U},
        TestSymbol{"", 0x03U, 3U, 0U, 0U},
        TestSymbol{"", 0x03U, 4U, 0U, 0U},
        TestSymbol{"local_fn", 0x02U, 1U, 0U, 16U},
        TestSymbol{"printk", 0x10U, 0U, 0U, 0U},
        TestSymbol{"kmalloc", 0x10U, 0U, 0U, 0U},
        TestSymbol{"local_data", 0x01U, 4U, 0U, 8U},
        TestSymbol{"exported_fn", 0x12U, 1U, 8U, 8U},
    };
    const StringTableData strings = BuildStringTable(symbols);
    sections[fixture.strtab_index].data = strings.bytes;
    sections[fixture.symtab_index].data = BuildSymbolTable(symbols, strings);
    sections[fixture.symtab_index].link = fixture.strtab_index;
    sections[fixture.symtab_index].info = 5U;
    sections[fixture.symtab_index].entry_size = 24U;

    const std::vector<TestRelocation> text_relocations = {
        TestRelocation{0U, kRelocation64, 1U, 0},
        TestRelocation{8U, kRelocationPc32, 5U, -4},
        TestRelocation{12U, kRelocationPlt32, 6U, -4},
    };
    sections[fixture.rela_text_index].data =
        BuildRelaTable(text_relocations);
    sections[fixture.rela_text_index].link = fixture.symtab_index;
    sections[fixture.rela_text_index].info = fixture.text_index;
    sections[fixture.rela_text_index].entry_size = 24U;

    const std::vector<TestRelocation> data_relocations = {
        TestRelocation{0U, kRelocation32, 5U, 0},
        TestRelocation{8U, kRelocation32S, 3U, 0},
    };
    sections[fixture.rela_data_index].data =
        BuildRelaTable(data_relocations);
    sections[fixture.rela_data_index].link = fixture.symtab_index;
    sections[fixture.rela_data_index].info = fixture.data_index;
    sections[fixture.rela_data_index].entry_size = 24U;

    fixture.image = BuildElf(sections);
    return fixture;
}

VerificationOptions ValidOptions() {
    VerificationOptions options;
    options.base_address = 0x10000000ULL;
    options.authorized_exports.emplace("printk", 0x10001000ULL);
    options.authorized_exports.emplace("kmalloc", 0x10001100ULL);
    return options;
}

std::size_t SectionHeaderPosition(const std::vector<std::uint8_t>& image,
                                  std::uint32_t index) {
    const std::uint64_t table = ReadLe64(image, 40U);
    return static_cast<std::size_t>(table) +
           static_cast<std::size_t>(index) * 64U;
}

std::size_t SectionDataPosition(const std::vector<std::uint8_t>& image,
                                std::uint32_t index) {
    const std::size_t header = SectionHeaderPosition(image, index);
    return static_cast<std::size_t>(ReadLe64(image, header + 24U));
}

const VmaMapping* FindMapping(const VerificationReport& report,
                              const std::string& name) {
    for (const VmaMapping& mapping : report.layout) {
        if (mapping.section_name == name) {
            return &mapping;
        }
    }
    return nullptr;
}

const RelocationInfo* FindRelocation(const VerificationReport& report,
                                     std::uint32_t type) {
    for (const RelocationInfo& relocation : report.relocations) {
        if (relocation.type == type) {
            return &relocation;
        }
    }
    return nullptr;
}

void TestValidModuleLayoutAndRelocations() {
    const ValidFixture fixture = BuildValidFixture();
    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_OK(report, "valid module");
    if (!report.ok()) {
        return;
    }

    CHECK(report.sections.size() == 10U);
    CHECK(report.layout.size() == 4U);
    CHECK(report.relocations.size() == 5U);
    CHECK(kmod_verifier::ValidatePageIsolation(report.layout).ok());

    const VmaMapping* text = FindMapping(report, ".text");
    const VmaMapping* rodata = FindMapping(report, ".rodata");
    const VmaMapping* data = FindMapping(report, ".data");
    const VmaMapping* bss = FindMapping(report, ".bss");
    CHECK(text != nullptr);
    CHECK(rodata != nullptr);
    CHECK(data != nullptr);
    CHECK(bss != nullptr);
    if (text == nullptr || rodata == nullptr || data == nullptr ||
        bss == nullptr) {
        return;
    }

    CHECK(text->permission ==
          PagePermission::ReadOnlyExecutable);
    CHECK(text->executable && !text->writable);
    CHECK(rodata->permission == PagePermission::ReadOnlyData);
    CHECK(!rodata->executable && !rodata->writable);
    CHECK(data->permission == PagePermission::ReadWriteData);
    CHECK(data->writable && !data->executable);
    CHECK(bss->permission == PagePermission::ReadWriteData);

    for (const VmaMapping& mapping : report.layout) {
        CHECK(mapping.virtual_address % kmod_verifier::kPageSize == 0U);
        CHECK(mapping.mapped_size % kmod_verifier::kPageSize == 0U);
        CHECK(mapping.mapped_size >= mapping.virtual_size);
    }
    for (std::size_t left = 0U; left < report.layout.size(); ++left) {
        for (std::size_t right = left + 1U; right < report.layout.size();
             ++right) {
            const VmaMapping& first = report.layout[left];
            const VmaMapping& second = report.layout[right];
            const std::uint64_t first_end =
                first.virtual_address + first.mapped_size;
            const std::uint64_t second_end =
                second.virtual_address + second.mapped_size;
            CHECK(first_end <= second.virtual_address ||
                  second_end <= first.virtual_address);
        }
    }

    std::uint32_t seen_types = 0U;
    for (const RelocationInfo& relocation : report.relocations) {
        switch (relocation.type) {
            case kRelocation64:
                seen_types |= 1U;
                break;
            case kRelocationPc32:
                seen_types |= 2U;
                break;
            case kRelocationPlt32:
                seen_types |= 4U;
                break;
            case kRelocation32:
                seen_types |= 8U;
                break;
            case kRelocation32S:
                seen_types |= 16U;
                break;
            default:
                break;
        }
    }
    CHECK(seen_types == 31U);

    const RelocationInfo* pc32 = FindRelocation(report, kRelocationPc32);
    CHECK(pc32 != nullptr);
    if (pc32 != nullptr) {
        CHECK(pc32->computed_value == 0x00000ff4ULL);
        CHECK(pc32->pc_relative);
        CHECK(pc32->symbol_name == "printk");
    }
    const RelocationInfo* plt32 = FindRelocation(report, kRelocationPlt32);
    CHECK(plt32 != nullptr);
    if (plt32 != nullptr) {
        CHECK(plt32->computed_value == 0x000010f0ULL);
        CHECK(plt32->pc_relative);
    }
}

void TestWritableExecutableSectionRejected() {
    std::vector<TestSection> sections;
    sections.push_back(MakeSection("", kSectionNull, 0U, 0U));
    sections.push_back(MakeSection(
        ".text", kSectionProgbits, kFlagAlloc | kFlagWrite | kFlagExec, 16U));
    sections.back().data.resize(8U, 0U);
    sections.push_back(MakeSection(".symtab", kSectionSymtab, 0U, 8U));
    sections.back().link = 3U;
    sections.back().entry_size = 24U;
    sections.push_back(MakeSection(".strtab", kSectionStrtab, 0U, 1U));
    sections.back().data = {0U};
    sections.push_back(MakeSection(".shstrtab", kSectionStrtab, 0U, 1U));
    const std::vector<std::uint8_t> image = BuildElf(sections);

    const VerificationReport report =
        kmod_verifier::VerifyElf64Relocatable(image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::WritableExecutableSection, "W+X section");
}

void TestPagePermissionMixingRejected() {
    VmaMapping executable;
    executable.section_index = 1U;
    executable.section_name = ".text";
    executable.permission = PagePermission::ReadOnlyExecutable;
    executable.virtual_address = 0x2000U;
    executable.virtual_size = 64U;
    executable.mapped_size = kmod_verifier::kPageSize;
    executable.readable = true;
    executable.writable = false;
    executable.executable = true;

    VmaMapping writable = executable;
    writable.section_index = 2U;
    writable.section_name = ".data";
    writable.permission = PagePermission::ReadWriteData;
    writable.writable = true;
    writable.executable = false;

    const std::vector<VmaMapping> mappings = {executable, writable};
    const Diagnostic diagnostic =
        kmod_verifier::ValidatePageIsolation(mappings);
    CHECK(diagnostic.code == ErrorCode::PagePermissionConflict);
    CHECK(!diagnostic.message.empty());
}

void TestRelocationTailWriteRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t rela_position =
        SectionDataPosition(fixture.image, fixture.rela_text_index);
    PutLe64(fixture.image, rela_position, 12U);

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::RelocationOffsetOutOfBounds,
                 "tail-crossing relocation");
}

void TestUnsigned32OverflowRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t rela_position =
        SectionDataPosition(fixture.image, fixture.rela_data_index);
    PutLe64(fixture.image, rela_position + 16U, 0xf0000000ULL);

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::RelocationOverflow,
                 "R_X86_64_32 overflow");
}

void TestSigned32OverflowRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t rela_position =
        SectionDataPosition(fixture.image, fixture.rela_data_index);
    PutLe64(fixture.image, rela_position + 24U + 16U, 0x70000000ULL);

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::RelocationOverflow,
                 "R_X86_64_32S overflow");
}

void TestUnauthorizedKernelSymbolRejected() {
    const ValidFixture fixture = BuildValidFixture();
    VerificationOptions options = ValidOptions();
    options.authorized_exports.erase("printk");

    const VerificationReport report =
        kmod_verifier::VerifyElf64Relocatable(fixture.image, options);
    EXPECT_ERROR(report, ErrorCode::UnauthorizedKernelSymbol,
                 "unauthorized kernel export");
}

void TestReadOnlyDataRelocationRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t header =
        SectionHeaderPosition(fixture.image, fixture.rela_text_index);
    PutLe32(fixture.image, header + 44U, fixture.rodata_index);

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::RelocationIntoReadOnlyData,
                 "relocation into .rodata");
}

void TestNonLoadableRelocationTargetRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t header =
        SectionHeaderPosition(fixture.image, fixture.rela_text_index);
    PutLe32(fixture.image, header + 44U, fixture.symtab_index);

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::InvalidRelocationTarget,
                 "non-loadable relocation target");
}

void TestSymbolPointingToNonLoadableSectionRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t symtab_position =
        SectionDataPosition(fixture.image, fixture.symtab_index);
    constexpr std::size_t printk_symbol_index = 5U;
    PutLe16(fixture.image,
            symtab_position + printk_symbol_index * 24U + 6U,
            static_cast<std::uint16_t>(fixture.symtab_index));

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::InvalidRelocationTarget,
                 "symbol in non-loadable section");
}

void TestOutOfRangeSymbolIndexRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t rela_position =
        SectionDataPosition(fixture.image, fixture.rela_text_index);
    PutLe64(fixture.image, rela_position + 8U,
            (static_cast<std::uint64_t>(999U) << 32U) |
                static_cast<std::uint64_t>(kRelocation64));

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::InvalidSymbolIndex,
                 "out-of-range relocation symbol index");
}

void TestNonTerminatedStringTableRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t strtab_position =
        SectionDataPosition(fixture.image, fixture.strtab_index);
    const std::size_t header =
        SectionHeaderPosition(fixture.image, fixture.strtab_index);
    const std::size_t size =
        static_cast<std::size_t>(ReadLe64(fixture.image, header + 32U));
    CHECK(size > 0U);
    if (size == 0U) {
        return;
    }
    fixture.image[strtab_position + size - 1U] =
        static_cast<std::uint8_t>('X');

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::InvalidStringTable,
                 "unterminated .strtab");
}

void TestOverlappingSectionDataRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t data_header =
        SectionHeaderPosition(fixture.image, fixture.data_index);
    const std::size_t text_header =
        SectionHeaderPosition(fixture.image, fixture.text_index);
    PutLe64(fixture.image, data_header + 24U,
            ReadLe64(fixture.image, text_header + 24U));

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::OverlappingFileRanges,
                 "overlapping sections");
}

void TestSectionRangeWrapRejected() {
    ValidFixture fixture = BuildValidFixture();
    const std::size_t data_header =
        SectionHeaderPosition(fixture.image, fixture.data_index);
    PutLe64(fixture.image, data_header + 32U,
            std::numeric_limits<std::uint64_t>::max());

    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::SectionRangeOverflow,
                 "section offset plus size overflow");
}

void TestTruncatedImageRejected() {
    ValidFixture fixture = BuildValidFixture();
    fixture.image.resize(40U);
    const VerificationReport report = kmod_verifier::VerifyElf64Relocatable(
        fixture.image, ValidOptions());
    EXPECT_ERROR(report, ErrorCode::TruncatedImage, "truncated ELF header");
}

}  // namespace

int main() {
    TestValidModuleLayoutAndRelocations();
    TestWritableExecutableSectionRejected();
    TestPagePermissionMixingRejected();
    TestRelocationTailWriteRejected();
    TestUnsigned32OverflowRejected();
    TestSigned32OverflowRejected();
    TestUnauthorizedKernelSymbolRejected();
    TestReadOnlyDataRelocationRejected();
    TestNonLoadableRelocationTargetRejected();
    TestSymbolPointingToNonLoadableSectionRejected();
    TestOutOfRangeSymbolIndexRejected();
    TestNonTerminatedStringTableRejected();
    TestOverlappingSectionDataRejected();
    TestSectionRangeWrapRejected();
    TestTruncatedImageRejected();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all kmod_verifier tests passed\n";
    return 0;
}
