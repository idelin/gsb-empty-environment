#include "nvme/prp_sgl.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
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

void check_u64(std::uint64_t actual, std::uint64_t expected,
               const char* expression, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cerr << "FAIL line " << line << ": " << expression << " is "
                  << actual << ", expected " << expected << '\n';
    }
}

void check_size(std::size_t actual, std::size_t expected,
                const char* expression, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cerr << "FAIL line " << line << ": " << expression << " is "
                  << actual << ", expected " << expected << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)
#define CHECK_U64(actual, expected) \
    check_u64((actual), (expected), #actual, __LINE__)
#define CHECK_SIZE(actual, expected) \
    check_size((actual), (expected), #actual, __LINE__)

constexpr std::uint64_t kBase = 0x10000000ULL;

void write_le64(std::uint8_t* output, std::uint64_t value) {
    for (unsigned int index = 0; index < 8U; ++index) {
        output[index] = static_cast<std::uint8_t>(
            value >> (static_cast<unsigned int>(index) * 8U));
    }
}

void write_le32(std::uint8_t* output, std::uint32_t value) {
    for (unsigned int index = 0; index < 4U; ++index) {
        output[index] = static_cast<std::uint8_t>(
            value >> (static_cast<unsigned int>(index) * 8U));
    }
}

bool write_bytes(nvme::MemoryAccess& memory, std::uint64_t address,
                 const std::vector<std::uint8_t>& bytes) {
    return memory.write(address, bytes.data(), bytes.size());
}

void put_prp_entry(nvme::HostMemory& memory, std::uint64_t list_address,
                   std::size_t index, std::uint64_t value) {
    std::array<std::uint8_t, 8> bytes = {};
    write_le64(bytes.data(), value);
    CHECK(memory.write(list_address + static_cast<std::uint64_t>(index) * 8U,
                       bytes.data(), bytes.size()));
}

std::vector<std::uint8_t> make_sgl_table(std::size_t descriptor_count) {
    return std::vector<std::uint8_t>(descriptor_count * 16U, 0U);
}

void set_sgl_descriptor(std::vector<std::uint8_t>& table, std::size_t index,
                        std::uint64_t address, std::uint32_t length,
                        std::uint8_t type) {
    std::uint8_t* descriptor = table.data() + index * 16U;
    write_le64(descriptor, address);
    write_le32(descriptor + 8U, length);
    descriptor[15] = type;
}

void test_page_size_mapping() {
    CHECK(nvme::is_supported_page_size(nvme::kPageSize4K));
    CHECK(nvme::is_supported_page_size(nvme::kPageSize16K));
    CHECK(nvme::is_supported_page_size(nvme::kPageSize64K));
    CHECK(!nvme::is_supported_page_size(8192U));
    CHECK_U64(nvme::page_size_from_mps(0U), nvme::kPageSize4K);
    CHECK_U64(nvme::page_size_from_mps(2U), nvme::kPageSize16K);
    CHECK_U64(nvme::page_size_from_mps(4U), nvme::kPageSize64K);
    CHECK_U64(nvme::page_size_from_mps(1U), 0U);
}

void test_host_memory_regions() {
    nvme::HostMemory memory;
    CHECK(memory.add_region(kBase, 16U));
    CHECK(memory.add_region(kBase + 16U, 16U));
    CHECK(!memory.add_region(kBase + 8U, 4U));

    std::array<std::uint8_t, 32> input = {};
    for (std::size_t index = 0; index < input.size(); ++index) {
        input[index] = static_cast<std::uint8_t>(index);
    }
    CHECK(memory.write(kBase, input.data(), input.size()));
    std::array<std::uint8_t, 32> output = {};
    CHECK(memory.read(kBase, output.data(), output.size()));
    CHECK(output == input);
    CHECK(memory.data(kBase, 16U) != nullptr);
    CHECK(memory.data(kBase, 32U) == nullptr);
}

void test_prp_single_page_unaligned() {
    nvme::HostMemory memory(kBase, 0x20000U);
    const std::uint64_t prp1 = kBase + 0x124U;
    const nvme::Translation translation =
        nvme::translate_prp(memory, prp1, 0U, 100U, nvme::kPageSize4K);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 1U);
    CHECK_U64(translation.segments[0].address, prp1);
    CHECK_U64(translation.segments[0].length, 100U);
    CHECK_U64(translation.segments[0].logical_offset, 0U);

    const nvme::Translation bad =
        nvme::translate_prp(memory, prp1 + 1U, 0U, 100U, nvme::kPageSize4K);
    CHECK(bad.error.status == nvme::Status::INVALID_FIELD);
}

void test_prp_two_pages_and_alignment() {
    nvme::HostMemory memory(kBase, 0x20000U);
    const std::uint64_t prp1 = kBase + 0x80U;
    const std::uint64_t first_length = nvme::kPageSize4K - 0x80U;
    const std::uint64_t total = first_length + 300U;
    const std::uint64_t prp2 = kBase + 0x4000U;

    const nvme::Translation translation =
        nvme::translate_prp(memory, prp1, prp2, total, nvme::kPageSize4K);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 2U);
    CHECK_U64(translation.segments[0].address, prp1);
    CHECK_U64(translation.segments[0].length, first_length);
    CHECK_U64(translation.segments[1].address, prp2);
    CHECK_U64(translation.segments[1].length, 300U);
    CHECK_U64(translation.segments[1].logical_offset, first_length);

    const nvme::Translation contiguous = nvme::translate_prp(
        memory, prp1, kBase + 0x1000U, total, nvme::kPageSize4K);
    CHECK(contiguous.ok());
    CHECK_SIZE(contiguous.segments.size(), 1U);
    CHECK_U64(contiguous.segments[0].length, total);

    const nvme::Translation bad_prp2 = nvme::translate_prp(
        memory, prp1, kBase + 0x1001U, total, nvme::kPageSize4K);
    CHECK(bad_prp2.error.status == nvme::Status::INVALID_FIELD);
}

void test_prp_single_list() {
    nvme::HostMemory memory(kBase, 0x200000U);
    const std::uint64_t prp1 = kBase + 0x80U;
    const std::uint64_t first_length = nvme::kPageSize4K - 0x80U;
    const std::uint64_t total = first_length + 2U * nvme::kPageSize4K + 100U;
    const std::uint64_t list_address = kBase + 0x8000U;

    put_prp_entry(memory, list_address, 0U, kBase + 0x1000U);
    put_prp_entry(memory, list_address, 1U, kBase + 0x2000U);
    put_prp_entry(memory, list_address, 2U, kBase + 0x3000U);

    const nvme::Translation translation = nvme::translate_prp(
        memory, prp1, list_address, total, nvme::kPageSize4K);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 1U);
    CHECK_U64(translation.segments[0].address, prp1);
    CHECK_U64(translation.segments[0].length, total);

    const std::uint64_t unaligned_entry = kBase + 0x4001U;
    put_prp_entry(memory, list_address, 0U, unaligned_entry);
    const nvme::Translation bad = nvme::translate_prp(
        memory, prp1, list_address, total, nvme::kPageSize4K);
    CHECK(bad.error.status == nvme::Status::INVALID_FIELD);
}

void test_prp_chained_lists_unaligned_first_page() {
    nvme::HostMemory memory(kBase, 0x400000U);
    const std::uint64_t page_size = nvme::kPageSize4K;
    const std::uint64_t prp1 = kBase + 0x100U;
    const std::uint64_t first_length = page_size - 0x100U;
    const std::uint64_t data_pages = 513U;
    const std::uint64_t total = first_length + data_pages * page_size;
    const std::uint64_t first_list = kBase + 0x300000U;
    const std::uint64_t second_list = kBase + 0x301000U;
    constexpr std::size_t entries_per_page = nvme::kPageSize4K / 8U;

    for (std::size_t index = 0; index < entries_per_page - 1U; ++index) {
        put_prp_entry(memory, first_list, index,
                      kBase + 0x1000U +
                          static_cast<std::uint64_t>(index) * page_size);
    }
    put_prp_entry(memory, first_list, entries_per_page - 1U, second_list);
    put_prp_entry(memory, second_list, 0U,
                  kBase + 0x1000U +
                      static_cast<std::uint64_t>(entries_per_page - 1U) *
                          page_size);
    put_prp_entry(memory, second_list, 1U,
                  kBase + 0x1000U +
                      static_cast<std::uint64_t>(entries_per_page) * page_size);

    const nvme::Translation translation = nvme::translate_prp(
        memory, prp1, first_list, total, nvme::kPageSize4K);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 1U);
    CHECK_U64(translation.segments[0].address, prp1);
    CHECK_U64(translation.segments[0].length, total);
}

void test_prp_list_cycle_and_limits() {
    nvme::HostMemory memory(kBase, 0x400000U);
    const std::uint64_t page_size = nvme::kPageSize4K;
    const std::uint64_t prp1 = kBase;
    const std::uint64_t total = page_size + 513U * page_size;
    const std::uint64_t list_address = kBase + 0x300000U;
    constexpr std::size_t entries_per_page = nvme::kPageSize4K / 8U;

    for (std::size_t index = 0; index < entries_per_page - 1U; ++index) {
        put_prp_entry(memory, list_address, index,
                      kBase + 0x1000U +
                          static_cast<std::uint64_t>(index) * page_size);
    }
    put_prp_entry(memory, list_address, entries_per_page - 1U, list_address);

    const nvme::Translation cyclic = nvme::translate_prp(
        memory, prp1, list_address, total, nvme::kPageSize4K);
    CHECK(cyclic.error.status == nvme::Status::PRP_LIST_CYCLE);

    nvme::PrpOptions options;
    options.max_list_pages = 1U;
    const nvme::Translation too_deep = nvme::translate_prp(
        memory, prp1, list_address, total, nvme::kPageSize4K, options);
    CHECK(too_deep.error.status == nvme::Status::PRP_LIST_TOO_DEEP);
}

void test_prp_address_overflow_and_page_sizes() {
    nvme::HostMemory memory(kBase, 0x20000U);
    const std::uint64_t near_max =
        std::numeric_limits<std::uint64_t>::max() & ~0x3ULL;
    const nvme::Translation overflow = nvme::translate_prp(
        memory, near_max, 0U, 8U, nvme::kPageSize4K);
    CHECK(overflow.error.status == nvme::Status::ADDRESS_OVERFLOW);

    const nvme::Translation bad_mps = nvme::translate_prp(
        memory, kBase, 0U, 8U, 8192U);
    CHECK(bad_mps.error.status == nvme::Status::INVALID_PAGE_SIZE);

    const nvme::Translation page16 = nvme::translate_prp(
        memory, kBase + 0x20U, 0U, 0x100U, nvme::kPageSize16K);
    CHECK(page16.ok());
    CHECK_U64(page16.segments[0].length, 0x100U);

    const nvme::Translation page64 = nvme::translate_prp(
        memory, kBase + 0x40U, 0U, 0x200U, nvme::kPageSize64K);
    CHECK(page64.ok());
    CHECK_U64(page64.segments[0].length, 0x200U);
}

void test_prp_list_page_size_matrix() {
    const std::array<std::uint32_t, 3> page_sizes = {
        nvme::kPageSize4K, nvme::kPageSize16K, nvme::kPageSize64K};
    for (std::uint32_t page_size : page_sizes) {
        nvme::HostMemory memory(kBase,
                                static_cast<std::size_t>(page_size) * 6U);
        const std::uint64_t page = static_cast<std::uint64_t>(page_size);
        const std::uint64_t prp1 = kBase + 0x40U;
        const std::uint64_t first_length = page - 0x40U;
        const std::uint64_t total = first_length + 2U * page + 50U;
        const std::uint64_t list_address = kBase + 4U * page;

        put_prp_entry(memory, list_address, 0U, kBase + page);
        put_prp_entry(memory, list_address, 1U, kBase + 2U * page);
        put_prp_entry(memory, list_address, 2U, kBase + 3U * page);

        const nvme::Translation translation = nvme::translate_prp(
            memory, prp1, list_address, total, page_size);
        CHECK(translation.ok());
        CHECK_SIZE(translation.segments.size(), 1U);
        CHECK_U64(translation.segments[0].address, prp1);
        CHECK_U64(translation.segments[0].length, total);
    }
}

void test_sgl_segment_last_segment_nesting() {
    nvme::HostMemory memory(kBase, 0x20000U);
    std::vector<std::uint8_t> root = make_sgl_table(1U);
    set_sgl_descriptor(root, 0U, kBase + 0x100U, 16U, 2U);

    std::vector<std::uint8_t> middle = make_sgl_table(1U);
    set_sgl_descriptor(middle, 0U, kBase + 0x200U, 32U, 3U);
    CHECK(write_bytes(memory, kBase + 0x100U, middle));

    std::vector<std::uint8_t> final_table = make_sgl_table(2U);
    set_sgl_descriptor(final_table, 0U, kBase + 0x1000U, 100U, 0U);
    set_sgl_descriptor(final_table, 1U, kBase + 0x2000U, 100U, 0U);
    CHECK(write_bytes(memory, kBase + 0x200U, final_table));

    const nvme::Translation translation = nvme::translate_sgl(
        memory, root, 200U, nvme::Direction::Read);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 2U);
    CHECK_U64(translation.segments[0].address, kBase + 0x1000U);
    CHECK_U64(translation.segments[1].address, kBase + 0x2000U);
}

void test_sgl_invalid_nested_final_segment() {
    nvme::HostMemory memory(kBase, 0x20000U);
    std::vector<std::uint8_t> root = make_sgl_table(1U);
    set_sgl_descriptor(root, 0U, kBase + 0x100U, 16U, 2U);

    std::vector<std::uint8_t> last = make_sgl_table(1U);
    set_sgl_descriptor(last, 0U, kBase + 0x200U, 16U, 3U);
    CHECK(write_bytes(memory, kBase + 0x100U, last));

    std::vector<std::uint8_t> nested = make_sgl_table(1U);
    set_sgl_descriptor(nested, 0U, kBase + 0x300U, 16U, 2U);
    CHECK(write_bytes(memory, kBase + 0x200U, nested));

    const nvme::Translation translation = nvme::translate_sgl(
        memory, root, 0U, nvme::Direction::Read);
    CHECK(translation.error.status ==
          nvme::Status::SGL_DESCRIPTOR_TYPE_INVALID);
}

void test_sgl_bit_bucket_read_and_write() {
    nvme::HostMemory memory(kBase, 0x20000U);
    std::vector<std::uint8_t> root = make_sgl_table(3U);
    set_sgl_descriptor(root, 0U, kBase + 0x1000U, 100U, 0U);
    set_sgl_descriptor(root, 1U, 0U, 50U, 1U);
    set_sgl_descriptor(root, 2U, kBase + 0x1064U, 100U, 0U);

    const nvme::Translation read = nvme::translate_sgl(
        memory, root, 250U, nvme::Direction::Read);
    CHECK(read.ok());
    CHECK_SIZE(read.segments.size(), 2U);
    CHECK_U64(read.segments[0].logical_offset, 0U);
    CHECK_U64(read.segments[1].logical_offset, 150U);

    std::vector<std::uint8_t> source(250U, 0U);
    for (std::size_t index = 0; index < source.size(); ++index) {
        source[index] = static_cast<std::uint8_t>(index);
    }
    CHECK(nvme::copy_to_host(read, source, memory) == nvme::Status::Ok);
    CHECK(std::uint8_t{0U} == *memory.data(kBase + 0x1000U, 1U));
    CHECK(std::uint8_t{99U} == *memory.data(kBase + 0x1063U, 1U));
    CHECK(std::uint8_t{150U} == *memory.data(kBase + 0x1064U, 1U));
    CHECK(std::uint8_t{249U} == *memory.data(kBase + 0x10C7U, 1U));

    std::vector<std::uint8_t> output;
    CHECK(nvme::copy_from_host(read, memory, output) == nvme::Status::Ok);
    CHECK_SIZE(output.size(), 250U);
    CHECK(std::uint8_t{0U} == output[0]);
    CHECK(std::uint8_t{99U} == output[99]);
    CHECK(std::uint8_t{0U} == output[100]);
    CHECK(std::uint8_t{0U} == output[149]);
    CHECK(std::uint8_t{150U} == output[150]);
    CHECK(std::uint8_t{249U} == output[249]);

    const nvme::Translation write = nvme::translate_sgl(
        memory, root, 250U, nvme::Direction::Write);
    CHECK(write.error.status == nvme::Status::BIT_BUCKET_NOT_ALLOWED);
}

void test_sgl_length_type_and_cycles() {
    nvme::HostMemory memory(kBase, 0x20000U);

    std::vector<std::uint8_t> short_table = make_sgl_table(1U);
    set_sgl_descriptor(short_table, 0U, kBase + 0x1000U, 100U, 0U);
    const nvme::Translation too_short = nvme::translate_sgl(
        memory, short_table, 200U, nvme::Direction::Read);
    CHECK(too_short.error.status == nvme::Status::DATA_SGL_LENGTH_INVALID);

    const nvme::Translation too_long = nvme::translate_sgl(
        memory, short_table, 50U, nvme::Direction::Read);
    CHECK(too_long.error.status == nvme::Status::DATA_SGL_LENGTH_INVALID);

    std::vector<std::uint8_t> bad_type = make_sgl_table(1U);
    set_sgl_descriptor(bad_type, 0U, kBase + 0x1000U, 100U, 4U);
    const nvme::Translation invalid_type = nvme::translate_sgl(
        memory, bad_type, 100U, nvme::Direction::Read);
    CHECK(invalid_type.error.status ==
          nvme::Status::SGL_DESCRIPTOR_TYPE_INVALID);

    std::vector<std::uint8_t> root = make_sgl_table(1U);
    set_sgl_descriptor(root, 0U, kBase + 0x8000U, 16U, 2U);
    std::vector<std::uint8_t> self = make_sgl_table(1U);
    set_sgl_descriptor(self, 0U, kBase + 0x8000U, 16U, 2U);
    CHECK(write_bytes(memory, kBase + 0x8000U, self));
    const nvme::Translation cycle = nvme::translate_sgl(
        memory, root, 0U, nvme::Direction::Read);
    CHECK(cycle.error.status ==
          nvme::Status::SGL_DESCRIPTOR_TYPE_INVALID);

    std::vector<std::uint8_t> chain_a = make_sgl_table(1U);
    std::vector<std::uint8_t> chain_b = make_sgl_table(1U);
    set_sgl_descriptor(chain_a, 0U, kBase + 0xA000U, 16U, 2U);
    set_sgl_descriptor(chain_b, 0U, kBase + 0xB000U, 16U, 2U);
    CHECK(write_bytes(memory, kBase + 0xA000U, chain_a));
    CHECK(write_bytes(memory, kBase + 0xB000U, chain_b));
    set_sgl_descriptor(root, 0U, kBase + 0xA000U, 16U, 2U);

    nvme::SglOptions options;
    options.max_chain_depth = 1U;
    const nvme::Translation too_deep = nvme::translate_sgl(
        memory, root, 0U, nvme::Direction::Read, options);
    CHECK(too_deep.error.status ==
          nvme::Status::SGL_DESCRIPTOR_TYPE_INVALID);

    std::vector<std::uint8_t> bad_link = make_sgl_table(1U);
    set_sgl_descriptor(bad_link, 0U, kBase + 0xC000U, 15U, 2U);
    const nvme::Translation bad_link_length = nvme::translate_sgl(
        memory, bad_link, 0U, nvme::Direction::Read);
    CHECK(bad_link_length.error.status == nvme::Status::INVALID_FIELD);

    std::vector<std::uint8_t> overflow_data = make_sgl_table(1U);
    set_sgl_descriptor(
        overflow_data, 0U,
        std::numeric_limits<std::uint64_t>::max() - 7U, 16U, 0U);
    const nvme::Translation data_overflow = nvme::translate_sgl(
        memory, overflow_data, 16U, nvme::Direction::Read);
    CHECK(data_overflow.error.status == nvme::Status::ADDRESS_OVERFLOW);
}

void test_sgl_coalescing_and_roundtrip() {
    nvme::HostMemory memory(kBase, 0x20000U);
    std::vector<std::uint8_t> root = make_sgl_table(2U);
    set_sgl_descriptor(root, 0U, kBase + 0x1000U, 100U, 0U);
    set_sgl_descriptor(root, 1U, kBase + 0x1064U, 100U, 0U);

    const nvme::Translation translation = nvme::translate_sgl(
        memory, root, 200U, nvme::Direction::Read);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 1U);
    CHECK_U64(translation.segments[0].length, 200U);

    std::vector<std::uint8_t> source(200U, 0U);
    for (std::size_t index = 0; index < source.size(); ++index) {
        source[index] = static_cast<std::uint8_t>(index * 3U);
    }
    CHECK(nvme::copy_to_host(translation, source, memory) ==
          nvme::Status::Ok);

    std::vector<std::uint8_t> output;
    CHECK(nvme::copy_from_host(translation, memory, output) ==
          nvme::Status::Ok);
    CHECK(output == source);

    std::vector<nvme::DmaSegment> segments;
    segments.push_back(nvme::DmaSegment{0x4000U, 100U, 0U});
    segments.push_back(nvme::DmaSegment{0x4064U, 100U, 100U});
    segments.push_back(nvme::DmaSegment{0x5000U, 100U, 200U});
    const nvme::Translation manual =
        nvme::coalesce_segments(segments, 300U);
    CHECK(manual.ok());
    CHECK_SIZE(manual.segments.size(), 2U);
    CHECK_U64(manual.segments[0].length, 200U);
    CHECK_U64(manual.segments[1].address, 0x5000U);
}

void test_prp_end_to_end_roundtrip() {
    nvme::HostMemory memory(kBase, 0x20000U);
    const std::uint64_t prp1 = kBase + 0x88U;
    const std::uint64_t first_length = nvme::kPageSize4K - 0x88U;
    const std::uint64_t total = first_length + 0x288U;
    const std::uint64_t prp2 = kBase + 0x8000U;

    const nvme::Translation translation = nvme::translate_prp(
        memory, prp1, prp2, total, nvme::kPageSize4K);
    CHECK(translation.ok());
    CHECK_SIZE(translation.segments.size(), 2U);

    std::vector<std::uint8_t> payload(static_cast<std::size_t>(total), 0U);
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<std::uint8_t>((index * 7U) & 0xFFU);
    }
    CHECK(nvme::copy_to_host(translation, payload, memory) ==
          nvme::Status::Ok);

    std::vector<std::uint8_t> roundtrip;
    CHECK(nvme::copy_from_host(translation, memory, roundtrip) ==
          nvme::Status::Ok);
    CHECK(roundtrip == payload);

    std::vector<std::uint8_t> short_buffer(10U, 0U);
    CHECK(nvme::copy_from_host(translation, memory, short_buffer.data(),
                               short_buffer.size()) ==
          nvme::Status::BUFFER_TOO_SMALL);
}

}  // namespace

int main() {
    test_page_size_mapping();
    test_host_memory_regions();
    test_prp_single_page_unaligned();
    test_prp_two_pages_and_alignment();
    test_prp_single_list();
    test_prp_chained_lists_unaligned_first_page();
    test_prp_list_cycle_and_limits();
    test_prp_address_overflow_and_page_sizes();
    test_prp_list_page_size_matrix();
    test_sgl_segment_last_segment_nesting();
    test_sgl_invalid_nested_final_segment();
    test_sgl_bit_bucket_read_and_write();
    test_sgl_length_type_and_cycles();
    test_sgl_coalescing_and_roundtrip();
    test_prp_end_to_end_roundtrip();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << "all " << g_checks << " checks passed\n";
    return 0;
}
