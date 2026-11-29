#include "elf_guard.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::uint64_t kFileSize = 0x3000U;
constexpr std::uint64_t kLoadVaddr = 0x1000U;
constexpr std::uint64_t kDynstrOffset = 0x200U;
constexpr std::uint64_t kDynsymOffset = 0x220U;
constexpr std::uint64_t kGnuHashOffset = 0x280U;
constexpr std::uint64_t kEhFrameOffset = 0x300U;
constexpr std::uint64_t kShstrtabOffset = 0x500U;
constexpr std::uint64_t kSectionHeaderOffset = 0x2000U;
constexpr std::uint64_t kDynamicOffset = 0x100U;
constexpr std::uint64_t kProgramHeaderOffset = 0x40U;
constexpr std::uint64_t kEhFrameVaddr = kLoadVaddr + kEhFrameOffset;
constexpr std::uint32_t kBucketCount = 2U;
constexpr std::uint32_t kBloomSize = 2U;
constexpr std::uint32_t kBloomShift = 6U;
constexpr std::uint32_t kSymoffset = 1U;

void put_u8(std::vector<std::uint8_t>& data, std::size_t offset,
    std::uint8_t value)
{
    data.at(offset) = value;
}

void put_u16(std::vector<std::uint8_t>& data, std::size_t offset,
    std::uint16_t value)
{
    data.at(offset) = static_cast<std::uint8_t>(value & 0xffU);
    data.at(offset + 1U) = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void put_u32(std::vector<std::uint8_t>& data, std::size_t offset,
    std::uint32_t value)
{
    for (unsigned int i = 0; i < 4U; ++i) {
        data.at(offset + i) = static_cast<std::uint8_t>(
            (value >> (i * 8U)) & 0xffU);
    }
}

void put_i32(std::vector<std::uint8_t>& data, std::size_t offset,
    std::int32_t value)
{
    put_u32(data, offset, static_cast<std::uint32_t>(value));
}

void put_u64(std::vector<std::uint8_t>& data, std::size_t offset,
    std::uint64_t value)
{
    for (unsigned int i = 0; i < 8U; ++i) {
        data.at(offset + i) = static_cast<std::uint8_t>(
            (value >> (i * 8U)) & 0xffU);
    }
}

void put_i64(std::vector<std::uint8_t>& data, std::size_t offset,
    std::int64_t value)
{
    put_u64(data, offset, static_cast<std::uint64_t>(value));
}

std::uint32_t read_u32_at(const std::vector<std::uint8_t>& data,
    std::size_t offset)
{
    return static_cast<std::uint32_t>(data.at(offset))
        | (static_cast<std::uint32_t>(data.at(offset + 1U)) << 8U)
        | (static_cast<std::uint32_t>(data.at(offset + 2U)) << 16U)
        | (static_cast<std::uint32_t>(data.at(offset + 3U)) << 24U);
}

void append_u8(std::vector<std::uint8_t>& data, std::uint8_t value)
{
    data.push_back(value);
}

void append_u32(std::vector<std::uint8_t>& data, std::uint32_t value)
{
    for (unsigned int i = 0; i < 4U; ++i) {
        data.push_back(static_cast<std::uint8_t>(
            (value >> (i * 8U)) & 0xffU));
    }
}

void append_i32(std::vector<std::uint8_t>& data, std::int32_t value)
{
    append_u32(data, static_cast<std::uint32_t>(value));
}

void append_uleb(std::vector<std::uint8_t>& data, std::uint64_t value)
{
    do {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fU);
        value >>= 7U;
        if (value != 0U) {
            byte = static_cast<std::uint8_t>(byte | 0x80U);
        }
        data.push_back(byte);
    } while (value != 0U);
}

void append_sleb(std::vector<std::uint8_t>& data, std::int64_t value)
{
    bool more = true;
    while (more) {
        const std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7f);
        value >>= 7U;
        const bool sign = (byte & 0x40U) != 0U;
        more = !((value == 0 && !sign) || (value == -1 && sign));
        data.push_back(static_cast<std::uint8_t>(
            byte | (more ? 0x80U : 0x00U)));
    }
}

void put_bytes(std::vector<std::uint8_t>& data, std::size_t offset,
    std::string_view bytes)
{
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        data.at(offset + i) = static_cast<std::uint8_t>(bytes[i]);
    }
}

void append_bytes(std::vector<std::uint8_t>& data, std::string_view bytes)
{
    for (char byte : bytes) {
        data.push_back(static_cast<std::uint8_t>(byte));
    }
}

std::uint32_t gnu_hash(std::string_view name)
{
    std::uint32_t hash = 5381U;
    for (char character : name) {
        hash = hash * 33U
            + static_cast<std::uint32_t>(
                static_cast<unsigned char>(character));
    }
    return hash;
}

struct Fixture {
    std::vector<std::uint8_t> image;
    std::size_t bloom_offset = 0;
    std::size_t bucket_offset = 0;
    std::size_t chain_offset = 0;
    std::size_t first_fde_pointer_offset = 0;
    std::size_t second_fde_pointer_offset = 0;
    std::size_t first_fde_initial_offset = 0;
    std::uint64_t first_fde_field_vaddr = 0;
    std::size_t second_fde_initial_offset = 0;
    std::uint64_t second_fde_field_vaddr = 0;
    std::size_t last_chain_entry_offset = 0;
    std::size_t cie_fde_encoding_offset = 0;
    std::size_t eh_frame_size = 0;
};

void patch_fde_initial(Fixture& fixture, std::size_t field_offset,
    std::uint64_t field_vaddr, std::uint64_t target_vaddr)
{
    const auto delta = static_cast<std::int64_t>(target_vaddr)
        - static_cast<std::int64_t>(field_vaddr);
    put_i32(fixture.image, field_offset,
        static_cast<std::int32_t>(delta));
}

Fixture build_fixture(bool extended_records = false,
    bool fde_has_lsda = false)
{
    Fixture fixture;
    fixture.image.assign(static_cast<std::size_t>(kFileSize), 0U);

    put_u8(fixture.image, 0, 0x7fU);
    put_u8(fixture.image, 1, static_cast<std::uint8_t>('E'));
    put_u8(fixture.image, 2, static_cast<std::uint8_t>('L'));
    put_u8(fixture.image, 3, static_cast<std::uint8_t>('F'));
    put_u8(fixture.image, 4, 2U);
    put_u8(fixture.image, 5, 1U);
    put_u8(fixture.image, 6, 1U);
    put_u16(fixture.image, 16, 2U);
    put_u16(fixture.image, 18, 62U);
    put_u32(fixture.image, 20, 1U);
    put_u64(fixture.image, 24, 0x1800U);
    put_u64(fixture.image, 32, kProgramHeaderOffset);
    put_u64(fixture.image, 40, kSectionHeaderOffset);
    put_u16(fixture.image, 52, 64U);
    put_u16(fixture.image, 54, 56U);
    put_u16(fixture.image, 56, 3U);
    put_u16(fixture.image, 58, 64U);
    put_u16(fixture.image, 60, 6U);
    put_u16(fixture.image, 62, 5U);

    std::vector<std::string> names {"foo", "bar", "baz"};
    std::stable_sort(names.begin(), names.end(),
        [](const std::string& lhs, const std::string& rhs) {
            return (gnu_hash(lhs) % kBucketCount)
                < (gnu_hash(rhs) % kBucketCount);
        });

    std::uint64_t dynstr_cursor = 1U;
    std::vector<std::uint32_t> name_offsets;
    for (const std::string& name : names) {
        name_offsets.push_back(static_cast<std::uint32_t>(dynstr_cursor));
        dynstr_cursor += static_cast<std::uint64_t>(name.size()) + 1U;
    }
    const std::uint64_t dynstr_size = dynstr_cursor;
    put_u8(fixture.image, static_cast<std::size_t>(kDynstrOffset), 0U);
    std::uint64_t cursor = 1U;
    for (const std::string& name : names) {
        put_bytes(fixture.image,
            static_cast<std::size_t>(kDynstrOffset + cursor), name);
        cursor += static_cast<std::uint64_t>(name.size()) + 1U;
    }

    const std::uint64_t dynsym_size =
        static_cast<std::uint64_t>(names.size() + 1U) * 24U;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::size_t symbol_offset = static_cast<std::size_t>(
            kDynsymOffset + static_cast<std::uint64_t>(i + 1U) * 24U);
        put_u32(fixture.image, symbol_offset, name_offsets[i]);
        put_u8(fixture.image, symbol_offset + 4U, 0x12U);
        put_u8(fixture.image, symbol_offset + 5U, 0U);
        put_u16(fixture.image, symbol_offset + 6U, 1U);
        put_u64(fixture.image, symbol_offset + 8U, 0x1800U);
        put_u64(fixture.image, symbol_offset + 16U, 0x20U);
    }

    const std::size_t bloom_offset =
        static_cast<std::size_t>(kGnuHashOffset + 16U);
    const std::size_t bucket_offset = bloom_offset
        + static_cast<std::size_t>(kBloomSize) * 8U;
    const std::size_t chain_offset = bucket_offset
        + static_cast<std::size_t>(kBucketCount) * 4U;
    std::vector<std::uint64_t> bloom(kBloomSize, 0U);
    std::vector<std::uint32_t> buckets(kBucketCount, 0U);
    std::vector<std::uint32_t> chains(names.size(), 0U);

    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::uint32_t hash = gnu_hash(names[i]);
        const std::uint32_t bucket = hash % kBucketCount;
        const std::uint64_t bloom_index =
            (static_cast<std::uint64_t>(hash) / 64U)
            & (static_cast<std::uint64_t>(kBloomSize) - 1U);
        const unsigned int bit_a =
            static_cast<unsigned int>(hash & 63U);
        const unsigned int bit_b = static_cast<unsigned int>(
            (hash >> kBloomShift) & 63U);
        bloom[static_cast<std::size_t>(bloom_index)] |=
            (std::uint64_t {1} << bit_a)
            | (std::uint64_t {1} << bit_b);
        if (buckets[bucket] == 0U) {
            buckets[bucket] = static_cast<std::uint32_t>(i + 1U);
        }
        chains[i] = hash & 0xfffffffeU;
        if (i + 1U == names.size()
            || (gnu_hash(names[i + 1U]) % kBucketCount) != bucket) {
            chains[i] |= 1U;
        }
    }

    put_u32(fixture.image, static_cast<std::size_t>(kGnuHashOffset),
        kBucketCount);
    put_u32(fixture.image, static_cast<std::size_t>(kGnuHashOffset + 4U),
        kSymoffset);
    put_u32(fixture.image, static_cast<std::size_t>(kGnuHashOffset + 8U),
        kBloomSize);
    put_u32(fixture.image, static_cast<std::size_t>(kGnuHashOffset + 12U),
        kBloomShift);
    for (std::size_t i = 0; i < bloom.size(); ++i) {
        put_u64(fixture.image, bloom_offset + i * 8U, bloom[i]);
    }
    for (std::size_t i = 0; i < buckets.size(); ++i) {
        put_u32(fixture.image, bucket_offset + i * 4U, buckets[i]);
    }
    for (std::size_t i = 0; i < chains.size(); ++i) {
        put_u32(fixture.image, chain_offset + i * 4U, chains[i]);
    }
    const std::uint64_t gnu_hash_size =
        static_cast<std::uint64_t>(chain_offset + chains.size() * 4U)
        - kGnuHashOffset;

    std::vector<std::uint8_t> eh_frame;
    const std::size_t cie_start = 0U;
    const auto begin_record = [&]() {
        const std::size_t start = eh_frame.size();
        if (extended_records) {
            append_u32(eh_frame, 0xffffffffU);
            for (unsigned int i = 0; i < 8U; ++i) {
                append_u8(eh_frame, 0U);
            }
        } else {
            append_u32(eh_frame, 0U);
        }
        return start;
    };
    const auto finish_record = [&](std::size_t start) {
        const std::uint64_t content_length = extended_records
            ? static_cast<std::uint64_t>(eh_frame.size() - start - 12U)
            : static_cast<std::uint64_t>(eh_frame.size() - start - 4U);
        if (extended_records) {
            put_u64(eh_frame, start + 4U, content_length);
        } else {
            put_u32(eh_frame, start,
                static_cast<std::uint32_t>(content_length));
        }
    };
    const std::size_t cie_record_start = begin_record();
    append_u32(eh_frame, 0U);
    append_u8(eh_frame, 1U);
    append_bytes(eh_frame, "zPLRS");
    append_u8(eh_frame, 0U);
    append_uleb(eh_frame, 1U);
    append_sleb(eh_frame, -8);
    append_u8(eh_frame, 16U);
    append_uleb(eh_frame, 7U);
    append_u8(eh_frame, 0x1bU);
    const std::uint64_t personality_field_vaddr =
        kEhFrameVaddr + static_cast<std::uint64_t>(eh_frame.size());
    const auto personality_delta =
        static_cast<std::int64_t>(personality_field_vaddr)
        - static_cast<std::int64_t>(personality_field_vaddr);
    append_i32(eh_frame, static_cast<std::int32_t>(personality_delta));
    append_u8(eh_frame, 0x1bU);
    fixture.cie_fde_encoding_offset = eh_frame.size();
    append_u8(eh_frame, 0x1bU);
    append_u8(eh_frame, 0x0cU);
    append_u8(eh_frame, 0x07U);
    append_u8(eh_frame, 0x08U);
    while ((eh_frame.size() % 8U) != 0U) {
        append_u8(eh_frame, 0U);
    }
    finish_record(cie_record_start);

    const auto append_fde = [&](std::uint64_t target,
                                std::size_t& pointer_offset,
                                std::size_t& initial_offset,
                                std::uint64_t& initial_field_vaddr) {
        const std::size_t fde_start = begin_record();
        pointer_offset = eh_frame.size();
        append_u32(eh_frame, static_cast<std::uint32_t>(
                                pointer_offset - cie_start));
        initial_offset = eh_frame.size();
        initial_field_vaddr =
            kEhFrameVaddr + static_cast<std::uint64_t>(initial_offset);
        const auto delta = static_cast<std::int64_t>(target)
            - static_cast<std::int64_t>(initial_field_vaddr);
        append_i32(eh_frame, static_cast<std::int32_t>(delta));
        append_u32(eh_frame, 0x20U);
        if (fde_has_lsda) {
            append_uleb(eh_frame, 4U);
            const std::uint64_t lsda_field_vaddr =
                kEhFrameVaddr + static_cast<std::uint64_t>(eh_frame.size());
            append_i32(eh_frame, static_cast<std::int32_t>(
                                    0x1800U - lsda_field_vaddr));
        } else {
            append_uleb(eh_frame, 0U);
        }
        append_u8(eh_frame, 0x00U);
        while ((eh_frame.size() % 8U) != 0U) {
            append_u8(eh_frame, 0U);
        }
        finish_record(fde_start);
    };

    append_fde(0x1800U, fixture.first_fde_pointer_offset,
        fixture.first_fde_initial_offset, fixture.first_fde_field_vaddr);
    append_fde(0x1840U, fixture.second_fde_pointer_offset,
        fixture.second_fde_initial_offset, fixture.second_fde_field_vaddr);
    fixture.first_fde_pointer_offset +=
        static_cast<std::size_t>(kEhFrameOffset);
    fixture.second_fde_pointer_offset +=
        static_cast<std::size_t>(kEhFrameOffset);
    fixture.first_fde_initial_offset +=
        static_cast<std::size_t>(kEhFrameOffset);
    fixture.second_fde_initial_offset +=
        static_cast<std::size_t>(kEhFrameOffset);
    fixture.cie_fde_encoding_offset +=
        static_cast<std::size_t>(kEhFrameOffset);
    fixture.last_chain_entry_offset =
        chain_offset + (chains.size() - 1U) * 4U;
    while ((eh_frame.size() % 4U) != 0U) {
        append_u8(eh_frame, 0U);
    }
    append_u32(eh_frame, 0U);
    fixture.eh_frame_size = eh_frame.size();
    std::copy(eh_frame.begin(), eh_frame.end(),
        fixture.image.begin() + static_cast<std::ptrdiff_t>(kEhFrameOffset));

    static constexpr char shstrtab_chars[] =
        "\0.dynstr\0.dynsym\0.gnu.hash\0.eh_frame\0.shstrtab\0";
    static constexpr std::string_view shstrtab(
        shstrtab_chars, sizeof(shstrtab_chars) - 1U);
    const std::size_t shstrtab_size = shstrtab.size();
    put_bytes(fixture.image, static_cast<std::size_t>(kShstrtabOffset),
        shstrtab);

    const auto section_name_offset = [&](std::string_view name) {
        const std::size_t position = shstrtab.find(name);
        return static_cast<std::uint32_t>(position);
    };
    const auto write_section = [&](std::size_t index, std::uint32_t name,
                                   std::uint32_t type, std::uint64_t flags,
                                   std::uint64_t address,
                                   std::uint64_t offset, std::uint64_t size,
                                   std::uint64_t alignment,
                                   std::uint64_t entsize) {
        const std::size_t base = static_cast<std::size_t>(
            kSectionHeaderOffset + static_cast<std::uint64_t>(index) * 64U);
        put_u32(fixture.image, base, name);
        put_u32(fixture.image, base + 4U, type);
        put_u64(fixture.image, base + 8U, flags);
        put_u64(fixture.image, base + 16U, address);
        put_u64(fixture.image, base + 24U, offset);
        put_u64(fixture.image, base + 32U, size);
        put_u64(fixture.image, base + 48U, alignment);
        put_u64(fixture.image, base + 56U, entsize);
    };
    write_section(0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
    write_section(1U, section_name_offset(".dynstr"), 3U, 0x2U,
        kLoadVaddr + kDynstrOffset, kDynstrOffset, dynstr_size, 1U, 0U);
    write_section(2U, section_name_offset(".dynsym"), 11U, 0x2U,
        kLoadVaddr + kDynsymOffset, kDynsymOffset, dynsym_size, 8U, 24U);
    write_section(3U, section_name_offset(".gnu.hash"), 0x6ffffff6U, 0x2U,
        kLoadVaddr + kGnuHashOffset, kGnuHashOffset, gnu_hash_size, 8U, 0U);
    write_section(4U, section_name_offset(".eh_frame"), 1U, 0x2U,
        kEhFrameVaddr, kEhFrameOffset, fixture.eh_frame_size, 8U, 0U);
    write_section(5U, section_name_offset(".shstrtab"), 3U, 0U, 0U,
        kShstrtabOffset, shstrtab_size, 1U, 0U);

    put_u32(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset),
        1U);
    put_u32(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 4U),
        5U);
    put_u64(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 8U),
        0U);
    put_u64(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 16U),
        kLoadVaddr);
    put_u64(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 32U),
        kFileSize);
    put_u64(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 40U),
        kFileSize);
    put_u64(fixture.image, static_cast<std::size_t>(kProgramHeaderOffset + 48U),
        0x1000U);

    const std::size_t dynamic_phdr =
        static_cast<std::size_t>(kProgramHeaderOffset + 56U);
    put_u32(fixture.image, dynamic_phdr, 2U);
    put_u32(fixture.image, dynamic_phdr + 4U, 6U);
    put_u64(fixture.image, dynamic_phdr + 8U, kDynamicOffset);
    put_u64(fixture.image, dynamic_phdr + 16U, kLoadVaddr + kDynamicOffset);
    put_u64(fixture.image, dynamic_phdr + 32U, 6U * 16U);
    put_u64(fixture.image, dynamic_phdr + 40U, 6U * 16U);
    put_u64(fixture.image, dynamic_phdr + 48U, 8U);

    const std::size_t eh_phdr =
        static_cast<std::size_t>(kProgramHeaderOffset + 112U);
    put_u32(fixture.image, eh_phdr, 0x6474e550U);
    put_u32(fixture.image, eh_phdr + 4U, 4U);
    put_u64(fixture.image, eh_phdr + 8U, kEhFrameOffset);
    put_u64(fixture.image, eh_phdr + 16U, kEhFrameVaddr);
    put_u64(fixture.image, eh_phdr + 32U, fixture.eh_frame_size);
    put_u64(fixture.image, eh_phdr + 40U, fixture.eh_frame_size);
    put_u64(fixture.image, eh_phdr + 48U, 8U);

    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset), 6);
    put_u64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 8U),
        kLoadVaddr + kDynsymOffset);
    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 16U), 5);
    put_u64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 24U),
        kLoadVaddr + kDynstrOffset);
    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 32U), 10);
    put_u64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 40U), dynstr_size);
    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 48U), 11);
    put_u64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 56U), 24U);
    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 64U),
        0x6ffffef5LL);
    put_u64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 72U),
        kLoadVaddr + kGnuHashOffset);
    put_i64(fixture.image,
        static_cast<std::size_t>(kDynamicOffset + 80U), 0);

    fixture.bloom_offset = bloom_offset;
    fixture.bucket_offset = bucket_offset;
    fixture.chain_offset = chain_offset;
    return fixture;
}

bool has_error(const elf_guard::AuditReport& report,
    elf_guard::ErrorCode code)
{
    return std::any_of(report.errors.begin(), report.errors.end(),
        [&](const elf_guard::AuditError& error) {
            return error.code == code;
        });
}

int failures = 0;

void print_report(const elf_guard::AuditReport& report)
{
    for (const elf_guard::AuditError& error : report.errors) {
        std::cerr << "  error offset=" << error.offset << " code="
                  << static_cast<int>(error.code) << " message="
                  << error.message << '\n';
    }
}

void expect(bool condition, std::string_view message,
    const elf_guard::AuditReport* report = nullptr)
{
    if (condition) {
        return;
    }
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
    if (report != nullptr) {
        print_report(*report);
    }
}

void test_valid_full_parse()
{
    Fixture fixture = build_fixture();
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(report.ok(), "legal ELF64 must pass", &report);
    expect(report.stats.cie_count == 1U, "one CIE must be parsed", &report);
    expect(report.stats.fde_count == 2U, "two FDEs must be parsed", &report);
    expect(report.stats.gnu_hash_symbols == 3U,
        "all GNU hash symbols must be audited", &report);
    expect(report.stats.gnu_hash_buckets == kBucketCount,
        "bucket count must be reported", &report);
}

void test_datarel_fde_encoding()
{
    Fixture fixture = build_fixture();
    put_u8(fixture.image, fixture.cie_fde_encoding_offset,
        0x33U); // DW_EH_PE_datarel | DW_EH_PE_sdata4
    put_i32(fixture.image, fixture.first_fde_initial_offset,
        static_cast<std::int32_t>(0x1800U - kEhFrameVaddr));
    put_i32(fixture.image, fixture.second_fde_initial_offset,
        static_cast<std::int32_t>(0x1840U - kEhFrameVaddr));
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(report.ok(), "datarel FDE pointers must be supported", &report);
}

void test_extended_eh_frame_lengths()
{
    Fixture fixture = build_fixture(true);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(report.ok(), "64-bit .eh_frame lengths must be supported", &report);
    expect(report.stats.cie_count == 1U && report.stats.fde_count == 2U,
        "extended records must yield one CIE and two FDEs", &report);
}

void test_fde_lsda_augmentation()
{
    Fixture fixture = build_fixture(false, true);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(report.ok(), "FDE LSDA augmentation must be supported", &report);
    expect(report.stats.cie_count == 1U && report.stats.fde_count == 2U,
        "LSDA augmentation must preserve CIE/FDE parsing", &report);
}

void test_unknown_pointer_encoding()
{
    Fixture fixture = build_fixture();
    put_u8(fixture.image, fixture.cie_fde_encoding_offset, 0x0dU);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "unknown DW_EH_PE format must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::unsupported_pointer_encoding),
        "unknown encoding error code", &report);
}

void test_cie_pointer_misaligned()
{
    Fixture fixture = build_fixture();
    const std::uint32_t wrong_pointer =
        static_cast<std::uint32_t>(
            fixture.first_fde_pointer_offset
            - static_cast<std::size_t>(kEhFrameOffset) - 1U);
    put_u32(fixture.image, fixture.first_fde_pointer_offset, wrong_pointer);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "misaligned CIE pointer must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::cie_target_invalid),
        "misaligned CIE target error code", &report);
}

void test_cie_pointer_forward()
{
    Fixture fixture = build_fixture();
    const std::uint32_t forward_pointer =
        static_cast<std::uint32_t>(
            fixture.first_fde_pointer_offset
            - static_cast<std::size_t>(kEhFrameOffset) + 0x100U);
    put_u32(fixture.image, fixture.first_fde_pointer_offset,
        forward_pointer);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "forward CIE pointer must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::cie_target_invalid),
        "forward CIE target error code", &report);
}

void test_cie_pointer_to_fde()
{
    Fixture fixture = build_fixture();
    put_u32(fixture.image, fixture.first_fde_pointer_offset, 4U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "CIE pointer to an FDE must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::cie_target_invalid),
        "FDE target instead of CIE error code", &report);
}

void test_fde_pc_outside_executable()
{
    Fixture fixture = build_fixture();
    patch_fde_initial(fixture, fixture.first_fde_initial_offset,
        fixture.first_fde_field_vaddr, 0x9000U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "FDE outside executable PT_LOAD must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::fde_pc_not_executable),
        "non-executable FDE error code", &report);
}

void test_fde_pc_overlap()
{
    Fixture fixture = build_fixture();
    patch_fde_initial(fixture, fixture.second_fde_initial_offset,
        fixture.second_fde_field_vaddr, 0x1810U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "overlapping FDE PC ranges must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::fde_pc_overlap),
        "overlapping FDE error code", &report);
}

void test_gnu_hash_missing_terminator()
{
    Fixture fixture = build_fixture();
    const std::uint32_t last =
        static_cast<std::uint32_t>(
            fixture.image.at(fixture.last_chain_entry_offset))
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.last_chain_entry_offset + 1U))
            << 8U)
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.last_chain_entry_offset + 2U))
            << 16U)
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.last_chain_entry_offset + 3U))
            << 24U);
    put_u32(fixture.image, fixture.last_chain_entry_offset,
        last & 0xfffffffeU);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "missing chain LSB terminator must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_gnu_hash_chain),
        "unterminated chain error code", &report);
}

void test_gnu_hash_bucket_out_of_range()
{
    Fixture fixture = build_fixture();
    put_u32(fixture.image, fixture.bucket_offset, 4U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "out-of-range bucket must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_gnu_hash_bucket),
        "out-of-range bucket error code", &report);
}

void test_gnu_hash_djb_mismatch()
{
    Fixture fixture = build_fixture();
    const std::uint32_t chain =
        static_cast<std::uint32_t>(
            fixture.image.at(fixture.chain_offset))
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.chain_offset + 1U))
            << 8U)
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.chain_offset + 2U))
            << 16U)
        | (static_cast<std::uint32_t>(
               fixture.image.at(fixture.chain_offset + 3U))
            << 24U);
    put_u32(fixture.image, fixture.chain_offset,
        (chain ^ 0x2U) | (chain & 1U));
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "DJB hash mismatch must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::gnu_hash_hash_mismatch),
        "hash mismatch error code", &report);
}

void test_gnu_hash_chain_overlap()
{
    Fixture fixture = build_fixture();
    const std::uint32_t bucket_zero =
        read_u32_at(fixture.image, fixture.bucket_offset);
    const std::uint32_t bucket_one =
        read_u32_at(fixture.image, fixture.bucket_offset + 4U);
    if (bucket_zero == 0U) {
        put_u32(fixture.image, fixture.bucket_offset, bucket_one);
    } else {
        put_u32(fixture.image, fixture.bucket_offset + 4U, bucket_zero);
    }
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "shared GNU hash chains must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::gnu_hash_chain_overlap),
        "overlapping chain error code", &report);
}

void test_gnu_hash_bloom_mismatch()
{
    Fixture fixture = build_fixture();
    put_u64(fixture.image, fixture.bloom_offset, 0U);
    put_u64(fixture.image, fixture.bloom_offset + 8U, 0U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "Bloom filter mismatch must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::gnu_hash_bloom_mismatch),
        "Bloom mismatch error code", &report);
}

void test_gnu_hash_bad_bloom_size()
{
    Fixture fixture = build_fixture();
    put_u32(fixture.image,
        static_cast<std::size_t>(kGnuHashOffset + 8U), 3U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "non-power-of-two Bloom size must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_gnu_hash_bloom),
        "bad Bloom size error code", &report);
}

void test_bad_eh_frame_length()
{
    Fixture fixture = build_fixture();
    put_u32(fixture.image, static_cast<std::size_t>(kEhFrameOffset),
        0xffffffffU);
    for (unsigned int i = 4U; i < 12U; ++i) {
        put_u8(fixture.image,
            static_cast<std::size_t>(kEhFrameOffset + i), 0U);
    }
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "oversized .eh_frame record must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_eh_frame_record),
        "bad .eh_frame length error code", &report);
}

void test_bad_elf_identity()
{
    Fixture fixture = build_fixture();
    put_u8(fixture.image, 5U, 2U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "non-little-endian ELF must be rejected", &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_elf_data),
        "bad ELF data error code", &report);
}

void test_truncated_cfi_instruction()
{
    Fixture fixture = build_fixture();
    put_u8(fixture.image,
        static_cast<std::size_t>(kEhFrameOffset + 26U), 0x01U);
    put_u32(fixture.image, static_cast<std::size_t>(kEhFrameOffset), 24U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "truncated DW_CFA instruction must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_cfi_instruction),
        "truncated CFI error code", &report);
}

void test_bad_section_alignment()
{
    Fixture fixture = build_fixture();
    const std::size_t eh_frame_section =
        static_cast<std::size_t>(kSectionHeaderOffset + 4U * 64U);
    put_u64(fixture.image, eh_frame_section + 48U, 3U);
    const elf_guard::AuditReport report =
        elf_guard::audit_elf64(fixture.image);
    expect(!report.ok(), "non-power-of-two section alignment must be rejected",
        &report);
    expect(has_error(report, elf_guard::ErrorCode::bad_section_alignment),
        "bad section alignment error code", &report);
}

} // namespace

int main()
{
    test_valid_full_parse();
    test_datarel_fde_encoding();
    test_extended_eh_frame_lengths();
    test_fde_lsda_augmentation();
    test_unknown_pointer_encoding();
    test_cie_pointer_misaligned();
    test_cie_pointer_forward();
    test_cie_pointer_to_fde();
    test_fde_pc_outside_executable();
    test_fde_pc_overlap();
    test_gnu_hash_missing_terminator();
    test_gnu_hash_bucket_out_of_range();
    test_gnu_hash_djb_mismatch();
    test_gnu_hash_chain_overlap();
    test_gnu_hash_bloom_mismatch();
    test_gnu_hash_bad_bloom_size();
    test_bad_eh_frame_length();
    test_bad_elf_identity();
    test_truncated_cfi_instruction();
    test_bad_section_alignment();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
