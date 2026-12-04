#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "elf_linker/elf_linker.hpp"
#include "elf_test_builder.hpp"

using namespace elf_linker;
using namespace elf_linker::test_support;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(condition)) {                                                              \
            ++g_failures;                                                                \
            std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ':'           \
                      << __LINE__ << '\n';                                               \
        }                                                                                \
    } while (0)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!((actual) == (expected))) {                                                 \
            ++g_failures;                                                                \
            std::cerr << "CHECK_EQ failed: " #actual " == " #expected " at " << __FILE__  \
                      << ':' << __LINE__ << '\n';                                         \
        }                                                                                \
    } while (0)

#define CHECK_THROWS_WITH(expression, needle)                                            \
    do {                                                                                 \
        bool caught = false;                                                             \
        std::string exception_message;                                                    \
        try {                                                                            \
            (void)(expression);                                                          \
        } catch (const std::exception& error) {                                           \
            caught = true;                                                               \
            exception_message = error.what();                                            \
        }                                                                                \
        ++g_checks;                                                                      \
        if (!caught) {                                                                   \
            ++g_failures;                                                                \
            std::cerr << "Expected exception at " << __FILE__ << ':' << __LINE__         \
                      << " for " #expression << '\n';                                      \
        } else if (exception_message.find(needle) == std::string::npos) {                 \
            ++g_failures;                                                                \
            std::cerr << "Exception message did not contain '" << needle                 \
                      << "' at " << __FILE__ << ':' << __LINE__ << ": "                 \
                      << exception_message << '\n';                                      \
        }                                                                                \
    } while (0)

const ResolvedSymbolInfo* find_symbol(const LinkResult& result,
                                      const std::string& name) {
    for (const ResolvedSymbolInfo& symbol : result.symbols) {
        if (symbol.name == name) {
            return &symbol;
        }
    }
    return nullptr;
}

const OutputSectionImage* find_section(const LinkResult& result,
                                       const std::string& name) {
    for (const OutputSectionImage& section : result.sections) {
        if (section.name == name) {
            return &section;
        }
    }
    return nullptr;
}

void test_elf_and_archive_parsing() {
    ElfObjectBuilder builder;
    const std::uint32_t text = builder.add_section(
        ".text", filled_bytes(16, 0xcc), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    builder.add_global("parsed_function", text, 0, 4, STT_FUNC);
    const std::vector<std::uint8_t> object_bytes = builder.build();

    const Elf64Object object = parseElf64(object_bytes, "parsed.o");
    CHECK_EQ(object.machine, static_cast<std::uint16_t>(ELF_MACHINE_X86_64));
    CHECK(object.sections.size() >= 5U);
    CHECK_EQ(object.sections[text].name, std::string(".text"));
    CHECK_EQ(object.sections[text].contents.size(), 16U);
    CHECK_EQ(object.symbol_tables.size(), 1U);
    CHECK_EQ(object.symbol_tables[0].symbols.size(), 2U);
    CHECK_EQ(object.symbol_tables[0].symbols[1].name,
             std::string("parsed_function"));

    const LinkResult linked = linkObjects({object_bytes}, LinkOptions{0});
    CHECK_EQ(linked.image.size(), 16U);
    CHECK_EQ(linked.image[0], static_cast<std::uint8_t>(0xcc));

    std::vector<std::uint8_t> truncated = object_bytes;
    truncated.resize(object_bytes.size() - 1U);
    CHECK_THROWS_WITH(parseElf64(truncated, "truncated.o"), "truncated");

    std::vector<std::uint8_t> bad_magic = object_bytes;
    bad_magic[0] = static_cast<std::uint8_t>('x');
    CHECK_THROWS_WITH(parseElf64(bad_magic, "bad-magic.o"), "bad ELF magic");

    std::vector<std::uint8_t> huge_size = object_bytes;
    const std::uint64_t shoff = detail::read_le64(huge_size.data() + 40);
    detail::write_le64(huge_size.data() + static_cast<std::size_t>(shoff) +
                           text * 64U + 32U,
                       0xffffffffffffffffULL);
    CHECK_THROWS_WITH(parseElf64(huge_size, "huge-size.o"), "bounds check failed");

    CHECK_THROWS_WITH(parseElf64(byte_list({0x7f, 'E', 'L', 'F'}), "tiny.o"),
                      "truncated ELF64 header");

    const std::vector<std::uint8_t> archive_bytes = make_ar_archive({
        {"foo.o", byte_list({1, 2, 3})},
        {"bar.o", byte_list({4, 5})},
    });
    const Archive archive = parseArArchive(archive_bytes, "test.a");
    CHECK_EQ(archive.members.size(), 2U);
    CHECK_EQ(archive.members[0].name, std::string("foo.o"));
    CHECK(archive.members[0].bytes == byte_list({1, 2, 3}));
    CHECK_EQ(archive.members[1].name, std::string("bar.o"));
    CHECK(archive.members[1].bytes == byte_list({4, 5}));
    CHECK_THROWS_WITH(parseArArchive(byte_list({0, 1, 2}), "bad.a"),
                      "bad ar archive magic");
}

void test_strong_conflict_rejected() {
    ElfObjectBuilder first;
    const std::uint32_t text_first = first.add_section(
        ".text", byte_list({0xaa, 0xcc}), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    first.add_global("conflicting", text_first, 0, 1, STT_FUNC);
    const std::vector<std::uint8_t> first_bytes = first.build();

    ElfObjectBuilder second;
    const std::uint32_t text_second = second.add_section(
        ".text", byte_list({0xbb, 0xcc}), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    second.add_global("conflicting", text_second, 0, 1, STT_FUNC);
    const std::vector<std::uint8_t> second_bytes = second.build();

    CHECK_THROWS_WITH(linkObjects({first_bytes, second_bytes}, LinkOptions{0}),
                      "multiple strong definitions for symbol 'conflicting'");
}

void test_strong_overrides_weak() {
    ElfObjectBuilder weak_object;
    const std::uint32_t weak_data = weak_object.add_section(
        ".data", byte_list({0x11, 0x22, 0x33, 0x44}), SHT_PROGBITS,
        SHF_ALLOC | SHF_WRITE, 4);
    weak_object.add_weak("resolved_value", weak_data, 0, 4, STT_OBJECT);
    const std::vector<std::uint8_t> weak_bytes = weak_object.build();

    ElfObjectBuilder strong_object;
    const std::uint32_t strong_data = strong_object.add_section(
        ".data", byte_list({0x78, 0x56, 0x34, 0x12}), SHT_PROGBITS,
        SHF_ALLOC | SHF_WRITE, 4);
    strong_object.add_global("resolved_value", strong_data, 0, 4, STT_OBJECT);
    const std::vector<std::uint8_t> strong_bytes = strong_object.build();

    const LinkResult result =
        linkObjects({weak_bytes, strong_bytes}, LinkOptions{0});
    const ResolvedSymbolInfo* symbol = find_symbol(result, "resolved_value");
    CHECK(symbol != nullptr);
    if (symbol != nullptr) {
        CHECK_EQ(symbol->kind, ResolvedSymbolKind::Strong);
        CHECK_EQ(symbol->address, 4ULL);
        CHECK_EQ(symbol->size, 4ULL);
    }
    CHECK_EQ(result.image.size(), 8U);
    CHECK_EQ(result.image[0], static_cast<std::uint8_t>(0x11));
    CHECK_EQ(result.image[4], static_cast<std::uint8_t>(0x78));
    CHECK_EQ(result.image[5], static_cast<std::uint8_t>(0x56));
    CHECK_EQ(result.image[6], static_cast<std::uint8_t>(0x34));
    CHECK_EQ(result.image[7], static_cast<std::uint8_t>(0x12));

    const LinkResult reverse =
        linkObjects({strong_bytes, weak_bytes}, LinkOptions{0});
    const ResolvedSymbolInfo* reverse_symbol =
        find_symbol(reverse, "resolved_value");
    CHECK(reverse_symbol != nullptr);
    if (reverse_symbol != nullptr) {
        CHECK_EQ(reverse_symbol->kind, ResolvedSymbolKind::Strong);
        CHECK_EQ(reverse_symbol->address, 0ULL);
    }
    CHECK_EQ(reverse.image[0], static_cast<std::uint8_t>(0x78));
}

void test_two_weak_symbols_keep_first() {
    ElfObjectBuilder first;
    const std::uint32_t first_data = first.add_section(
        ".data", byte_list({0xaa, 0, 0, 0}), SHT_PROGBITS,
        SHF_ALLOC | SHF_WRITE, 4);
    first.add_weak("weak_pair", first_data, 0, 4, STT_OBJECT);
    const std::vector<std::uint8_t> first_bytes = first.build();

    ElfObjectBuilder second;
    const std::uint32_t second_data = second.add_section(
        ".data", byte_list({0xbb, 0, 0, 0}), SHT_PROGBITS,
        SHF_ALLOC | SHF_WRITE, 4);
    second.add_weak("weak_pair", second_data, 0, 4, STT_OBJECT);
    const std::vector<std::uint8_t> second_bytes = second.build();

    const LinkResult result =
        linkObjects({first_bytes, second_bytes}, LinkOptions{0});
    const ResolvedSymbolInfo* symbol = find_symbol(result, "weak_pair");
    CHECK(symbol != nullptr);
    if (symbol != nullptr) {
        CHECK_EQ(symbol->kind, ResolvedSymbolKind::Weak);
        CHECK_EQ(symbol->address, 0ULL);
    }
    CHECK_EQ(result.image[0], static_cast<std::uint8_t>(0xaa));
    CHECK_EQ(result.image[4], static_cast<std::uint8_t>(0xbb));
}

void test_common_symbols_merge_and_strong_override() {
    ElfObjectBuilder common_a;
    common_a.add_section(".bss", filled_bytes(8, 0), SHT_NOBITS,
                         SHF_ALLOC | SHF_WRITE, 1);
    common_a.add_global("common_block", SHN_COMMON, 16, 10, STT_OBJECT);
    const std::vector<std::uint8_t> common_a_bytes = common_a.build();

    ElfObjectBuilder common_b;
    common_b.add_global("common_block", SHN_COMMON, 32, 40, STT_OBJECT);
    const std::vector<std::uint8_t> common_b_bytes = common_b.build();

    const LinkResult merged =
        linkObjects({common_a_bytes, common_b_bytes}, LinkOptions{0});
    const ResolvedSymbolInfo* common = find_symbol(merged, "common_block");
    CHECK(common != nullptr);
    if (common != nullptr) {
        CHECK_EQ(common->kind, ResolvedSymbolKind::Common);
        CHECK_EQ(common->size, 40ULL);
        CHECK_EQ(common->address, 32ULL);
    }
    const OutputSectionImage* bss = find_section(merged, ".bss");
    CHECK(bss != nullptr);
    if (bss != nullptr) {
        CHECK_EQ(bss->type, static_cast<std::uint32_t>(SHT_NOBITS));
        CHECK_EQ(bss->alignment, 32ULL);
        CHECK_EQ(bss->size, 72ULL);
    }
    CHECK_EQ(merged.image.size(), 72U);
    for (std::uint8_t byte : merged.image) {
        CHECK_EQ(byte, static_cast<std::uint8_t>(0));
    }

    ElfObjectBuilder strong;
    const std::uint32_t data = strong.add_section(
        ".data", byte_list({0xde, 0xad, 0xbe, 0xef}), SHT_PROGBITS,
        SHF_ALLOC | SHF_WRITE, 4);
    strong.add_global("common_block", data, 0, 4, STT_OBJECT);
    const std::vector<std::uint8_t> strong_bytes = strong.build();

    const LinkResult overridden = linkObjects(
        {common_a_bytes, common_b_bytes, strong_bytes}, LinkOptions{0});
    const ResolvedSymbolInfo* winner = find_symbol(overridden, "common_block");
    CHECK(winner != nullptr);
    if (winner != nullptr) {
        CHECK_EQ(winner->kind, ResolvedSymbolKind::Strong);
        CHECK_EQ(winner->address, 0ULL);
        CHECK_EQ(winner->size, 4ULL);
    }
    CHECK_EQ(overridden.image[0], static_cast<std::uint8_t>(0xde));
    CHECK_EQ(overridden.image[1], static_cast<std::uint8_t>(0xad));
    CHECK_EQ(overridden.image[2], static_cast<std::uint8_t>(0xbe));
    CHECK_EQ(overridden.image[3], static_cast<std::uint8_t>(0xef));
    CHECK(find_section(overridden, ".bss") != nullptr);
}

void test_local_symbols_are_file_isolated() {
    auto make_object = [](std::uint8_t marker) {
        ElfObjectBuilder builder;
        const std::uint32_t text = builder.add_section(
            ".text", filled_bytes(16, 0xcc), SHT_PROGBITS,
            SHF_ALLOC | SHF_EXECINSTR, 16);
        const std::uint32_t rodata = builder.add_section(
            ".rodata", byte_list({marker, marker, marker, marker, marker,
                                  marker, marker, marker}),
            SHT_PROGBITS, SHF_ALLOC, 1);
        const std::uint32_t local = builder.add_local(
            "local_target", rodata, 0, 8, STT_OBJECT);
        builder.add_rela(text, local, R_X86_64_64, 0, 0);
        return builder.build();
    };

    const LinkResult result = linkObjects(
        {make_object(0xa1), make_object(0xb2)}, LinkOptions{0});
    CHECK_EQ(result.symbols.size(), 0U);
    CHECK_EQ(detail::read_le64(result.image.data() + 0), 32ULL);
    CHECK_EQ(detail::read_le64(result.image.data() + 16), 40ULL);
}

void test_archive_on_demand_and_cyclic_rescan() {
    ElfObjectBuilder root;
    const std::uint32_t root_text = root.add_section(
        ".text", filled_bytes(32, 0xcc), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    const std::uint32_t root_a =
        root.add_global("archive_a", SHN_UNDEF, 0, 0, STT_FUNC);
    root.add_rela(root_text, root_a, R_X86_64_PC32, 0, 0);
    const std::vector<std::uint8_t> root_bytes = root.build();

    ElfObjectBuilder builder_b;
    const std::uint32_t text_b = builder_b.add_section(
        ".text", filled_bytes(32, 0xbb), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    builder_b.add_global("archive_b", text_b, 0, 1, STT_FUNC);
    const std::uint32_t b_needs_a =
        builder_b.add_global("archive_a", SHN_UNDEF, 0, 0, STT_FUNC);
    builder_b.add_rela(text_b, b_needs_a, R_X86_64_PC32, 8, 0);
    const std::vector<std::uint8_t> member_b = builder_b.build();

    ElfObjectBuilder builder_a;
    const std::uint32_t text_a = builder_a.add_section(
        ".text", filled_bytes(32, 0xaa), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    builder_a.add_global("archive_a", text_a, 0, 1, STT_FUNC);
    const std::uint32_t a_needs_b =
        builder_a.add_global("archive_b", SHN_UNDEF, 0, 0, STT_FUNC);
    builder_a.add_rela(text_a, a_needs_b, R_X86_64_PC32, 8, 0);
    const std::vector<std::uint8_t> member_a = builder_a.build();

    ElfObjectBuilder unused;
    const std::uint32_t unused_text = unused.add_section(
        ".text", byte_list({0x55}), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 1);
    unused.add_global("unused_archive_symbol", unused_text, 0, 1, STT_FUNC);
    const std::vector<std::uint8_t> unused_member = unused.build();

    const std::vector<std::uint8_t> archive_bytes = make_ar_archive({
        {"b.o", member_b},
        {"a.o", member_a},
        {"unused.o", unused_member},
    });

    LinkInputs inputs;
    inputs.objects.push_back(LinkInputObject{"root.o", root_bytes});
    inputs.archives.push_back(LinkInputArchive{"libcycle.a", archive_bytes});
    const LinkResult result = linkInputs(inputs, LinkOptions{0});

    const ResolvedSymbolInfo* symbol_a = find_symbol(result, "archive_a");
    const ResolvedSymbolInfo* symbol_b = find_symbol(result, "archive_b");
    CHECK(symbol_a != nullptr);
    CHECK(symbol_b != nullptr);
    CHECK(find_symbol(result, "unused_archive_symbol") == nullptr);
    if (symbol_a != nullptr) {
        CHECK_EQ(symbol_a->address, 32ULL);
        CHECK_EQ(symbol_a->kind, ResolvedSymbolKind::Strong);
    }
    if (symbol_b != nullptr) {
        CHECK_EQ(symbol_b->address, 64ULL);
        CHECK_EQ(symbol_b->kind, ResolvedSymbolKind::Strong);
    }
    const OutputSectionImage* text = find_section(result, ".text");
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK_EQ(text->size, 96ULL);
    }
    CHECK_EQ(detail::read_le32(result.image.data() + 0), 0x00000020U);
    CHECK_EQ(detail::read_le32(result.image.data() + 40), 0x00000018U);
    CHECK_EQ(detail::read_le32(result.image.data() + 72),
             static_cast<std::uint32_t>(-40));
}

void test_string_pool_deduplication() {
    ElfObjectBuilder first;
    const std::uint32_t strings_first = first.add_section(
        ".rodata.str1.1",
        byte_list({'h', 'e', 'l', 'l', 'o', 0, 'w', 'o', 'r', 'l', 'd', 0}),
        SHT_PROGBITS, SHF_ALLOC | SHF_MERGE | SHF_STRINGS, 1, 1);
    first.add_global("hello_a", strings_first, 0, 6, STT_OBJECT);
    first.add_global("world_a", strings_first, 6, 6, STT_OBJECT);
    const std::vector<std::uint8_t> first_bytes = first.build();

    ElfObjectBuilder second;
    const std::uint32_t strings_second = second.add_section(
        ".rodata.str1.1",
        byte_list({'h', 'e', 'l', 'l', 'o', 0, 'a', 'g', 'a', 'i', 'n', 0}),
        SHT_PROGBITS, SHF_ALLOC | SHF_MERGE | SHF_STRINGS, 1, 1);
    second.add_global("hello_b", strings_second, 0, 6, STT_OBJECT);
    second.add_global("again_b", strings_second, 6, 6, STT_OBJECT);
    const std::vector<std::uint8_t> second_bytes = second.build();

    const LinkResult result =
        linkObjects({first_bytes, second_bytes}, LinkOptions{0});
    const OutputSectionImage* rodata = find_section(result, ".rodata");
    CHECK(rodata != nullptr);
    const std::vector<std::uint8_t> expected = byte_list(
        {'h', 'e', 'l', 'l', 'o', 0, 'w', 'o', 'r', 'l', 'd', 0,
         'a', 'g', 'a', 'i', 'n', 0});
    if (rodata != nullptr) {
        CHECK(rodata->data == expected);
        const std::string pool(reinterpret_cast<const char*>(rodata->data.data()),
                               rodata->data.size());
        CHECK_EQ(std::count(pool.begin(), pool.end(), 'h'), 1);
        CHECK(pool.find("hello") == 0U);
    }
    const ResolvedSymbolInfo* hello_a = find_symbol(result, "hello_a");
    const ResolvedSymbolInfo* hello_b = find_symbol(result, "hello_b");
    const ResolvedSymbolInfo* world_a = find_symbol(result, "world_a");
    const ResolvedSymbolInfo* again_b = find_symbol(result, "again_b");
    CHECK(hello_a != nullptr && hello_b != nullptr);
    CHECK(world_a != nullptr && again_b != nullptr);
    if (hello_a != nullptr && hello_b != nullptr) {
        CHECK_EQ(hello_a->address, hello_b->address);
        CHECK_EQ(hello_a->address, 0ULL);
    }
    if (world_a != nullptr) {
        CHECK_EQ(world_a->address, 6ULL);
    }
    if (again_b != nullptr) {
        CHECK_EQ(again_b->address, 12ULL);
    }
}

std::vector<std::uint8_t> make_ar_header(const std::string& name,
                                          std::uint64_t size) {
    std::vector<std::uint8_t> header(60, static_cast<std::uint8_t>(' '));
    const std::size_t name_copy = std::min(name.size(), std::size_t{16});
    std::memcpy(header.data(), name.data(), name_copy);

    auto write_decimal = [&](std::size_t offset, std::size_t width,
                             std::uint64_t value) {
        const std::string number = std::to_string(value);
        const std::size_t copy = std::min(number.size(), width);
        std::memcpy(header.data() + offset + width - copy, number.data(), copy);
    };
    write_decimal(16, 12, 0);
    write_decimal(28, 6, 0);
    write_decimal(34, 6, 0);
    write_decimal(40, 8, 0);
    write_decimal(48, 10, size);
    header[58] = static_cast<std::uint8_t>('`');
    header[59] = static_cast<std::uint8_t>('\n');
    return header;
}

void append_ar_member(std::vector<std::uint8_t>& archive,
                     const std::string& header_name,
                     const std::vector<std::uint8_t>& payload) {
    const std::vector<std::uint8_t> header =
        make_ar_header(header_name, payload.size());
    archive.insert(archive.end(), header.begin(), header.end());
    archive.insert(archive.end(), payload.begin(), payload.end());
    if ((payload.size() & 1U) != 0) {
        archive.push_back(static_cast<std::uint8_t>('\n'));
    }
}

void test_archive_extended_name_formats() {
    ElfObjectBuilder object_builder;
    const std::uint32_t text = object_builder.add_section(
        ".text", byte_list({0xc3}), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 1);
    object_builder.add_global("extended_member_symbol", text, 0, 1, STT_FUNC);
    const std::vector<std::uint8_t> object_bytes = object_builder.build();

    const std::string long_name = "very_long_archive_member_name.o";
    std::vector<std::uint8_t> long_name_table;
    long_name_table.insert(long_name_table.end(), long_name.begin(),
                           long_name.end());
    long_name_table.push_back(static_cast<std::uint8_t>('/'));
    long_name_table.push_back(static_cast<std::uint8_t>('\n'));

    const char ar_magic[8] = {'!', '<', 'a', 'r', 'c', 'h', '>', '\n'};
    std::vector<std::uint8_t> gnu_archive;
    gnu_archive.insert(gnu_archive.end(), ar_magic, ar_magic + 8);
    append_ar_member(gnu_archive, "//", long_name_table);
    append_ar_member(gnu_archive, "/0", object_bytes);

    const Archive gnu = parseArArchive(gnu_archive, "long-names.a");
    CHECK_EQ(gnu.members.size(), 1U);
    if (gnu.members.size() == 1U) {
        CHECK_EQ(gnu.members[0].name, long_name);
        CHECK(gnu.members[0].bytes == object_bytes);
    }

    const std::string bsd_name = "bsd_member.o";
    std::vector<std::uint8_t> bsd_payload;
    bsd_payload.insert(bsd_payload.end(), bsd_name.begin(), bsd_name.end());
    bsd_payload.insert(bsd_payload.end(), object_bytes.begin(),
                       object_bytes.end());
    std::vector<std::uint8_t> bsd_archive;
    bsd_archive.insert(bsd_archive.end(), ar_magic, ar_magic + 8);
    append_ar_member(bsd_archive, "#1/" + std::to_string(bsd_name.size()),
                     bsd_payload);

    const Archive bsd = parseArArchive(bsd_archive, "bsd-names.a");
    CHECK_EQ(bsd.members.size(), 1U);
    if (bsd.members.size() == 1U) {
        CHECK_EQ(bsd.members[0].name, bsd_name);
        CHECK(bsd.members[0].bytes == object_bytes);
    }

    std::vector<std::uint8_t> truncated = make_ar_archive({
        {"member.o", object_bytes},
    });
    truncated.resize(8U + 12U);
    CHECK_THROWS_WITH(parseArArchive(truncated, "truncated.a"),
                      "ar member header");
}

void test_all_core_relocations_patch_bytes() {
    std::vector<std::uint8_t> text = filled_bytes(0x100, 0xcc);
    ElfObjectBuilder builder;
    const std::uint32_t text_section = builder.add_section(
        ".text", text, SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 16);

    const std::uint32_t sym_64 =
        builder.add_global("target_64", text_section, 0x80, 0, STT_NOTYPE);
    const std::uint32_t sym_pc32 =
        builder.add_global("target_pc32", text_section, 0x40, 0, STT_NOTYPE);
    const std::uint32_t sym_plt32 =
        builder.add_global("target_plt32", text_section, 0x50, 0, STT_NOTYPE);
    const std::uint32_t sym_32 =
        builder.add_global("target_32", text_section, 0x60, 0, STT_NOTYPE);
    const std::uint32_t sym_32s =
        builder.add_global("target_32s", text_section, 0x70, 0, STT_NOTYPE);
    const std::uint32_t sym_pc64 =
        builder.add_global("target_pc64", text_section, 0x90, 0, STT_NOTYPE);

    builder.add_rela(text_section, sym_64, R_X86_64_64, 0x00,
                     static_cast<std::int64_t>(0x0102030405060708ULL));
    builder.add_rela(text_section, sym_pc32, R_X86_64_PC32, 0x08, 0);
    builder.add_rela(text_section, sym_plt32, R_X86_64_PLT32, 0x10, 0);
    builder.add_rela(text_section, sym_32, R_X86_64_32, 0x18, 0x100);
    builder.add_rela(text_section, sym_32s, R_X86_64_32S, 0x1c, -8);
    builder.add_rela(text_section, sym_pc64, R_X86_64_PC64, 0x20, 0);

    const std::vector<std::uint8_t> object_bytes = builder.build();
    const LinkResult result = linkObjects({object_bytes}, LinkOptions{0});

    std::vector<std::uint8_t> expected = text;
    detail::write_le64(expected.data() + 0x00, 0x0102030405060788ULL);
    detail::write_le32(expected.data() + 0x08, 0x00000038U);
    detail::write_le32(expected.data() + 0x10, 0x00000040U);
    detail::write_le32(expected.data() + 0x18, 0x00000160U);
    detail::write_le32(expected.data() + 0x1c, 0x00000068U);
    detail::write_le64(expected.data() + 0x20, 0x0000000000000070ULL);

    CHECK_EQ(result.image.size(), expected.size());
    CHECK(result.image == expected);
    CHECK(detail::read_le64(result.image.data() + 0x00) ==
          0x0102030405060788ULL);
    CHECK(detail::read_le32(result.image.data() + 0x08) == 0x38U);
    CHECK(detail::read_le32(result.image.data() + 0x10) == 0x40U);
    CHECK(detail::read_le32(result.image.data() + 0x18) == 0x160U);
    CHECK(detail::read_le32(result.image.data() + 0x1c) == 0x68U);
    CHECK(detail::read_le64(result.image.data() + 0x20) == 0x70ULL);
}

struct OverflowCase {
    std::uint32_t type;
    std::uint64_t symbol_value;
    std::int64_t addend;
    const char* needle;
};

void test_relocation_overflow_is_rejected() {
    const OverflowCase cases[] = {
        {R_X86_64_PC32, 0x100000000ULL, 0, "R_X86_64_PC32 overflow"},
        {R_X86_64_PLT32, 0x100000000ULL, 0, "R_X86_64_PLT32 overflow"},
        {R_X86_64_PC32, 0, -2147483649LL, "R_X86_64_PC32 overflow"},
        {R_X86_64_32, 0x100000000ULL, 0, "R_X86_64_32 overflow"},
        {R_X86_64_32, 0, -1, "R_X86_64_32 overflow"},
        {R_X86_64_32S, 0x80000000ULL, 0, "R_X86_64_32S overflow"},
        {R_X86_64_32S, 0, -2147483649LL, "R_X86_64_32S overflow"},
    };

    for (const OverflowCase& test_case : cases) {
        ElfObjectBuilder builder;
        const std::uint32_t text = builder.add_section(
            ".text", filled_bytes(64, 0), SHT_PROGBITS,
            SHF_ALLOC | SHF_EXECINSTR, 16);
        const std::uint32_t symbol = builder.add_global(
            "absolute_target", SHN_ABS, test_case.symbol_value, 0, STT_NOTYPE);
        builder.add_rela(text, symbol, test_case.type, 0, test_case.addend);
        const std::vector<std::uint8_t> bytes = builder.build();
        CHECK_THROWS_WITH(linkObjects({bytes}, LinkOptions{0}), test_case.needle);
    }

    ElfObjectBuilder valid_pc64;
    const std::uint32_t text = valid_pc64.add_section(
        ".text", filled_bytes(32, 0), SHT_PROGBITS,
        SHF_ALLOC | SHF_EXECINSTR, 16);
    const std::uint32_t absolute = valid_pc64.add_global(
        "wide_target", SHN_ABS, 0x123456789abcdef0ULL, 0, STT_NOTYPE);
    valid_pc64.add_rela(text, absolute, R_X86_64_PC64, 0, 0);
    const LinkResult wide =
        linkObjects({valid_pc64.build()}, LinkOptions{0});
    CHECK_EQ(detail::read_le64(wide.image.data() + 0),
             0x123456789abcdef0ULL);
}

}  // namespace

int main() {
    test_elf_and_archive_parsing();
    test_strong_conflict_rejected();
    test_strong_overrides_weak();
    test_two_weak_symbols_keep_first();
    test_common_symbols_merge_and_strong_override();
    test_local_symbols_are_file_isolated();
    test_archive_on_demand_and_cyclic_rescan();
    test_archive_extended_name_formats();
    test_string_pool_deduplication();
    test_all_core_relocations_patch_bytes();
    test_relocation_overflow_is_rejected();

    std::cout << "elf_linker tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
