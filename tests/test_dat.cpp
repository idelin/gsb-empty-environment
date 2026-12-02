#include "zarch_dat.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using zarch::dat::AccessType;
using zarch::dat::AddressSpace;
using zarch::dat::AliasConflict;
using zarch::dat::DesignationType;
using zarch::dat::Fault;
using zarch::dat::MemoryView;
using zarch::dat::Permissions;
using zarch::dat::StorageKeyView;
using zarch::dat::TableLevel;
using zarch::dat::TranslationContext;
using zarch::dat::TranslationResult;

constexpr std::uint64_t kP = 0x200ULL;
constexpr std::uint64_t kInvalid = 0x20ULL;
constexpr std::uint64_t kFormatControl = 0x400ULL;
constexpr std::uint64_t kAccfValid = 0x10000ULL;
constexpr std::uint64_t kIep = 0x100ULL;

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void check_fault(const TranslationResult& result, Fault expected,
                 const std::string& message) {
    ++checks;
    if (result.fault != expected) {
        ++failures;
        std::cerr << "FAIL: " << message << " (got "
                  << zarch::dat::fault_name(result.fault) << ", expected "
                  << zarch::dat::fault_name(expected) << ")\n";
    }
}

std::uint64_t make_asce(std::uint64_t origin, DesignationType type,
                        std::uint8_t table_length, std::uint64_t flags = 0) {
    return (origin & ~0xFFFULL) |
           (static_cast<std::uint64_t>(type) << 2) |
           (static_cast<std::uint64_t>(table_length) & 0x03ULL) | flags;
}

std::uint64_t make_region_entry(std::uint64_t next_origin,
                                std::uint8_t table_offset,
                                std::uint8_t table_length,
                                std::uint8_t table_type,
                                std::uint64_t flags = 0) {
    return (next_origin & ~0xFFFULL) |
           (static_cast<std::uint64_t>(table_offset) << 6) |
           (static_cast<std::uint64_t>(table_type) << 2) |
           (static_cast<std::uint64_t>(table_length) & 0x03ULL) | flags;
}

std::uint64_t make_segment_entry_fc0(std::uint64_t page_table_origin,
                                     std::uint64_t flags = 0) {
    return (page_table_origin & ~0xFFFULL) | flags;
}

std::uint64_t make_segment_entry_fc1(std::uint64_t frame_base,
                                     std::uint64_t flags = 0,
                                     std::uint8_t table_type = 0) {
    return (frame_base & ~0xFFFFFULL) | kFormatControl |
           (static_cast<std::uint64_t>(table_type) << 2) | flags;
}

std::uint64_t make_region_entry_fc1(std::uint64_t frame_base,
                                    std::uint64_t flags = 0,
                                    std::uint8_t table_type = 1) {
    return (frame_base & 0xFFFFFFFF80000000ULL) | kFormatControl |
           (static_cast<std::uint64_t>(table_type) << 2) | flags;
}

std::uint64_t make_page_entry(std::uint64_t frame_base,
                              std::uint64_t flags = 0) {
    return (frame_base & ~0xFFFULL) | flags;
}

std::uint64_t make_virtual_address(std::uint64_t rfx, std::uint64_t rsx,
                                   std::uint64_t rtx, std::uint64_t sx,
                                   std::uint64_t px, std::uint64_t offset) {
    return (rfx << 53) | (rsx << 42) | (rtx << 31) | (sx << 20) |
           (px << 12) | (offset & 0xFFFULL);
}

struct Memory {
    explicit Memory(std::uint64_t bytes, std::uint64_t limit = 0)
        : data(static_cast<std::size_t>(bytes), 0),
          keys(static_cast<std::size_t>(bytes / zarch::dat::kPageSize), 0),
          host_limit(limit == 0 ? bytes : limit) {}

    void put_be64(std::uint64_t address, std::uint64_t value) {
        data[address + 0] = static_cast<std::uint8_t>(value >> 56);
        data[address + 1] = static_cast<std::uint8_t>(value >> 48);
        data[address + 2] = static_cast<std::uint8_t>(value >> 40);
        data[address + 3] = static_cast<std::uint8_t>(value >> 32);
        data[address + 4] = static_cast<std::uint8_t>(value >> 24);
        data[address + 5] = static_cast<std::uint8_t>(value >> 16);
        data[address + 6] = static_cast<std::uint8_t>(value >> 8);
        data[address + 7] = static_cast<std::uint8_t>(value >> 0);
    }

    void set_key(std::uint64_t frame, std::uint8_t key) {
        keys[static_cast<std::size_t>(frame)] = key;
    }

    TranslationContext context(std::uint8_t psw_key) const {
        TranslationContext result;
        result.memory = MemoryView{data.data(), data.size(), host_limit};
        result.storage_keys =
            StorageKeyView{keys.data(), keys.size()};
        result.psw_key = psw_key;
        return result;
    }

    std::vector<std::uint8_t> data;
    std::vector<std::uint8_t> keys;
    std::uint64_t host_limit;
};

struct FiveLevel {
    std::uint64_t asce = 0;
    std::uint64_t virtual_address = 0;
    std::uint64_t target = 0;
};

FiveLevel install_five_level(Memory& memory, std::uint64_t root,
                             std::uint64_t target, std::uint64_t rfte_flags = 0,
                             std::uint64_t rste_flags = 0,
                             std::uint64_t rtte_flags = 0,
                             std::uint64_t ste_flags = 0,
                             std::uint64_t pte_flags = 0,
                             std::uint8_t asce_length = 0) {
    const std::uint64_t rst = root + 0x4000;
    const std::uint64_t rtt = root + 0x8000;
    const std::uint64_t st = root + 0xC000;
    const std::uint64_t pt = root + 0x10000;

    const std::uint64_t va = make_virtual_address(1, 2, 3, 4, 5, 0x123);
    memory.put_be64(root + 8 * 1,
                    make_region_entry(rst, 0, 0, 3, rfte_flags));
    memory.put_be64(rst + 8 * 2,
                    make_region_entry(rtt, 0, 0, 2, rste_flags));
    memory.put_be64(rtt + 8 * 3,
                    make_region_entry(st, 0, 0, 1, rtte_flags));
    memory.put_be64(st + 8 * 4, make_segment_entry_fc0(pt, ste_flags));
    memory.put_be64(pt + 8 * 5, make_page_entry(target, pte_flags));

    FiveLevel result;
    result.asce =
        make_asce(root, DesignationType::RegionFirst, asce_length);
    result.virtual_address = va;
    result.target = target + (va & 0xFFFULL);
    return result;
}

std::uint64_t install_segment_mapping(Memory& memory, std::uint64_t root,
                                      std::uint64_t target,
                                      std::uint64_t ste_flags = 0) {
    const std::uint64_t pt = root + 0x4000;
    const std::uint64_t va = make_virtual_address(0, 0, 0, 4, 5, 0x123);
    memory.put_be64(root + 8 * 4, make_segment_entry_fc0(pt, ste_flags));
    memory.put_be64(pt + 8 * 5, make_page_entry(target));
    (void)va;
    return make_asce(root, DesignationType::Segment, 0);
}

void test_asce_decoding() {
    const std::uint64_t origin = 0x12345000ULL;
    for (std::uint8_t dt = 0; dt < 4; ++dt) {
        const std::uint64_t flags = 0x200ULL | 0x100ULL | 0x80ULL |
                                    0x40ULL | 0x20ULL;
        const std::uint64_t raw = make_asce(
            origin, static_cast<DesignationType>(dt), 2, flags);
        const auto asce = zarch::dat::parse_asce(raw);
        check(asce.designation == static_cast<DesignationType>(dt),
              "ASCE designation type");
        check(asce.table_origin == origin, "ASCE table origin");
        check(asce.table_origin_field == (origin >> 12),
              "ASCE encoded table origin field");
        check(asce.table_length == 2, "ASCE table length");
        check(asce.real_space, "ASCE real-space bit");
        check(asce.private_space, "ASCE private-space bit");
        check(asce.subspace_group, "ASCE subspace-group bit");
        check(asce.storage_alteration_event, "ASCE storage-alteration bit");
        check(asce.space_switch_event, "ASCE space-switch bit");
    }

    const auto reserved = zarch::dat::parse_asce(0x900ULL);
    check(!reserved.reserved_bits_zero, "ASCE reserved bits detected");

    const Memory memory(4096ULL);
    const auto result = zarch::dat::translate(
        0x900ULL, 0, AccessType::Read, memory.context(0), 1);
    check_fault(result, Fault::AsceReservedBitsSet,
                "ASCE reserved-bit rejection");
}

void test_five_level_translation() {
    Memory memory(4ULL * 1024ULL * 1024ULL);
    const std::uint64_t target = 0x200000ULL;
    memory.set_key(target / zarch::dat::kPageSize, 0x10);
    const FiveLevel chain = install_five_level(memory, 0x10000ULL, target);

    const auto result = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Read, memory.context(1));
    check(result.ok(), "five-level translation succeeds");
    check(result.physical_address == chain.target,
          "five-level physical address");
    check(result.trace_count == 5, "five-level trace depth");
    check(result.trace[0].level == TableLevel::RegionFirst, "RFTE level");
    check(result.trace[1].level == TableLevel::RegionSecond, "RSTE level");
    check(result.trace[2].level == TableLevel::RegionThird, "RTTE level");
    check(result.trace[3].level == TableLevel::Segment, "STE level");
    check(result.trace[4].level == TableLevel::Page, "PTE level");
    check(result.permissions.read && result.permissions.write &&
              result.permissions.fetch,
          "key-matched permissions");
}

void test_start_levels() {
    Memory memory(4ULL * 1024ULL * 1024ULL);
    const std::uint64_t target = 0x300000ULL;
    memory.set_key(target / zarch::dat::kPageSize, 0x10);

    {
        const std::uint64_t root = 0x10000ULL;
        const std::uint64_t rtt = root + 0x4000;
        const std::uint64_t st = root + 0x8000;
        const std::uint64_t pt = root + 0xC000;
        const std::uint64_t va =
            make_virtual_address(0, 2, 3, 4, 5, 0x10);
        memory.put_be64(root + 8 * 2,
                        make_region_entry(rtt, 0, 0, 2));
        memory.put_be64(rtt + 8 * 3,
                        make_region_entry(st, 0, 0, 1));
        memory.put_be64(st + 8 * 4, make_segment_entry_fc0(pt));
        memory.put_be64(pt + 8 * 5, make_page_entry(target));
        const auto result = zarch::dat::translate(
            make_asce(root, DesignationType::RegionSecond, 0), va,
            AccessType::Read, memory.context(1));
        check(result.ok(), "region-second start translation");
        check(result.trace_count == 4, "region-second trace depth");
        check(result.physical_address == target + 0x10,
              "region-second physical address");
    }

    {
        const std::uint64_t root = 0x20000ULL;
        const std::uint64_t st = root + 0x4000;
        const std::uint64_t pt = root + 0x8000;
        const std::uint64_t va =
            make_virtual_address(0, 0, 2, 4, 5, 0x20);
        memory.put_be64(root + 8 * 2,
                        make_region_entry(st, 0, 0, 1));
        memory.put_be64(st + 8 * 4, make_segment_entry_fc0(pt));
        memory.put_be64(pt + 8 * 5, make_page_entry(target));
        const auto result = zarch::dat::translate(
            make_asce(root, DesignationType::RegionThird, 0), va,
            AccessType::Read, memory.context(1));
        check(result.ok(), "region-third start translation");
        check(result.trace_count == 3, "region-third trace depth");
        check(result.physical_address == target + 0x20,
              "region-third physical address");
    }

    {
        const std::uint64_t root = 0x30000ULL;
        const std::uint64_t pt = root + 0x4000;
        const std::uint64_t va =
            make_virtual_address(0, 0, 0, 4, 5, 0x30);
        memory.put_be64(root + 8 * 4, make_segment_entry_fc0(pt));
        memory.put_be64(pt + 8 * 5, make_page_entry(target));
        const auto result = zarch::dat::translate(
            make_asce(root, DesignationType::Segment, 0), va,
            AccessType::Read, memory.context(1));
        check(result.ok(), "segment start translation");
        check(result.trace_count == 2, "segment trace depth");
        check(result.physical_address == target + 0x30,
              "segment physical address");
    }
}

void test_tf_tl_bounds() {
    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t va =
            make_virtual_address(512, 0, 0, 0, 0, 0);
        const auto result = zarch::dat::translate(
            make_asce(0x10000ULL, DesignationType::RegionFirst, 0), va,
            AccessType::Read, memory.context(1));
        check_fault(result, Fault::TableIndexOutOfRange,
                    "ASCE table-length bounds");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x200000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const std::uint64_t root = 0x10000ULL;
        const std::uint64_t rst = root + 0x4000;
        const std::uint64_t rtt = root + 0x8000;
        const std::uint64_t st = root + 0xC000;
        const std::uint64_t pt = root + 0x10000;
        const std::uint64_t va =
            make_virtual_address(0, 0, 3, 4, 5, 0);
        memory.put_be64(root, make_region_entry(rst, 1, 1, 3));
        memory.put_be64(rst, make_region_entry(rtt, 0, 0, 2));
        memory.put_be64(rtt + 8 * 3, make_region_entry(st, 0, 0, 1));
        memory.put_be64(st + 8 * 4, make_segment_entry_fc0(pt));
        memory.put_be64(pt + 8 * 5, make_page_entry(target));
        const auto result = zarch::dat::translate(
            make_asce(root, DesignationType::RegionFirst, 0), va,
            AccessType::Read, memory.context(1));
        check_fault(result, Fault::TableIndexOutOfRange,
                    "child TF lower-bound bounds");
    }
}

void test_edat_frames() {
    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t frame = 0x200000ULL;
        const std::uint64_t va =
            make_virtual_address(0, 0, 0, 4, 5, 0x123);
        const std::uint64_t target = frame + (va & 0xFFFFFULL);
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        memory.put_be64(0x10020ULL, make_segment_entry_fc1(frame));
        const auto result = zarch::dat::translate(
            make_asce(0x10000ULL, DesignationType::Segment, 0), va,
            AccessType::Read, memory.context(1));
        check(result.ok(), "EDAT-1 1 MiB frame translation");
        check(result.large_frame, "EDAT-1 large-frame flag");
        check(result.mapping_size == zarch::dat::kSegmentFrameSize,
              "EDAT-1 frame size");
        check(result.physical_address == target,
              "EDAT-1 frame offset truncation");
        check(result.trace_count == 1, "EDAT-1 short path");

        memory.put_be64(
            0x10020ULL,
            make_segment_entry_fc1(frame) | (1ULL << 18));
        const auto misaligned = zarch::dat::translate(
            make_asce(0x10000ULL, DesignationType::Segment, 0), va,
            AccessType::Read, memory.context(1));
        check_fault(misaligned, Fault::EdatFrameMisaligned,
                    "EDAT-1 frame alignment rejection");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t frame = 0;
        const std::uint64_t va =
            make_virtual_address(0, 0, 1, 2, 3, 0x44);
        const std::uint64_t target = frame + (va & 0x7FFFFFFFULL);
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        memory.put_be64(0x10008ULL, make_region_entry_fc1(frame));
        const auto result = zarch::dat::translate(
            make_asce(0x10000ULL, DesignationType::RegionThird, 0), va,
            AccessType::Read, memory.context(1));
        check(result.ok(), "EDAT-2 2 GiB frame translation");
        check(result.large_frame, "EDAT-2 large-frame flag");
        check(result.mapping_size == zarch::dat::kRegionFrameSize,
              "EDAT-2 frame size");
        check(result.physical_address == target,
              "EDAT-2 frame offset truncation");
        check(result.trace_count == 1, "EDAT-2 short path");

        memory.put_be64(
            0x10008ULL,
            make_region_entry_fc1(frame) | (1ULL << 18));
        const auto misaligned = zarch::dat::translate(
            make_asce(0x10000ULL, DesignationType::RegionThird, 0), va,
            AccessType::Read, memory.context(1));
        check_fault(misaligned, Fault::EdatFrameMisaligned,
                    "EDAT-2 frame alignment rejection");
    }
}

void test_dat_protection_inheritance() {
    Memory memory(4ULL * 1024ULL * 1024ULL);
    const std::uint64_t target = 0x200000ULL;
    memory.set_key(target / zarch::dat::kPageSize, 0x10);
    const FiveLevel chain = install_five_level(
        memory, 0x10000ULL, target, 0, kP, 0, 0, 0);

    const auto write = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Write,
        memory.context(1), 1);
    check_fault(write, Fault::DatProtectionViolation,
                "intermediate DAT-protection write rejection");
    check(write.dat_protected, "intermediate DAT-protection accumulation");
    check(!write.permissions.write && write.permissions.read,
          "DAT-protection permissions");

    const auto read = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Read,
        memory.context(1), 1);
    check(read.ok(), "DAT-protected page remains readable");

    Memory second(4ULL * 1024ULL * 1024ULL);
    second.set_key(target / zarch::dat::kPageSize, 0x10);
    const FiveLevel second_chain =
        install_five_level(second, 0x10000ULL, target, kP, 0, 0, 0, kP);
    const auto second_write = zarch::dat::translate(
        second_chain.asce, second_chain.virtual_address, AccessType::Write,
        second.context(1), 1);
    check_fault(second_write, Fault::DatProtectionViolation,
                "multiple DAT-protection bits accumulate");
}

void test_storage_keys() {
    Memory memory(4ULL * 1024ULL * 1024ULL);
    const std::uint64_t target = 0x200000ULL;
    memory.set_key(target / zarch::dat::kPageSize, 0x20);
    const FiveLevel chain = install_five_level(memory, 0x10000ULL, target);

    const auto write = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Write,
        memory.context(1), 1);
    check_fault(write, Fault::StorageKeyViolation,
                "storage-key write mismatch");
    check(!write.key_match && !write.permissions.write,
          "storage-key mismatch permissions");

    const auto read = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Read,
        memory.context(1), 1);
    check(read.ok(), "unprotected read succeeds despite key mismatch");

    memory.set_key(target / zarch::dat::kPageSize, 0x28);
    const auto protected_read = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Read,
        memory.context(1), 1);
    check_fault(protected_read, Fault::StorageKeyViolation,
                "fetch-protected read mismatch");

    const auto protected_fetch = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Fetch,
        memory.context(1), 1);
    check_fault(protected_fetch, Fault::FetchProtectionViolation,
                "fetch-protected instruction fetch mismatch");

    const auto master_write = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Write,
        memory.context(0), 1);
    check(master_write.ok(), "PSW key zero bypasses storage key");

    memory.set_key(target / zarch::dat::kPageSize, 0x80);
    const auto acc8_write = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Write,
        memory.context(8), 1);
    check(acc8_write.ok(), "high ACC nibble is a valid storage key");

    memory.set_key(target / zarch::dat::kPageSize, 0x01);
    const auto malformed_key = zarch::dat::translate(
        chain.asce, chain.virtual_address, AccessType::Read,
        memory.context(1), 1);
    check_fault(malformed_key, Fault::StorageKeyInvalid,
                "reserved storage-key bit rejection");
}

void test_instruction_execution_protection() {
    Memory memory(4ULL * 1024ULL * 1024ULL);
    const std::uint64_t frame = 0x200000ULL;
    const std::uint64_t va =
        make_virtual_address(0, 0, 0, 4, 5, 0);
    const std::uint64_t target = frame + (va & 0xFFFFFULL);
    memory.set_key(target / zarch::dat::kPageSize, 0x10);
    memory.put_be64(0x10020ULL,
                    make_segment_entry_fc1(frame, kIep | kAccfValid | 0x10));
    const auto result = zarch::dat::translate(
        make_asce(0x10000ULL, DesignationType::Segment, 0), va,
        AccessType::Fetch, memory.context(1));
    check_fault(result, Fault::InstructionExecutionViolation,
                "EDAT-1 instruction-execution protection");
}

void test_low_address_protection() {
    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x100ULL;
        memory.set_key(0, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target);
        const std::uint64_t va = chain.virtual_address;
        const auto write = zarch::dat::translate(
            chain.asce, va, AccessType::Write, memory.context(1), 1);
        check_fault(write, Fault::LowAddressViolation,
                    "low-address block 0 write rejection");
        const auto read = zarch::dat::translate(
            chain.asce, va, AccessType::Read, memory.context(1), 1);
        check(read.ok(), "low-address block 0 read allowed");
        const auto master_write = zarch::dat::translate(
            chain.asce, va, AccessType::Write, memory.context(0), 1);
        check_fault(master_write, Fault::LowAddressViolation,
                    "low-address protection also applies to PSW key zero");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x1100ULL;
        memory.set_key(1, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target);
        const auto write = zarch::dat::translate(
            chain.asce, chain.virtual_address, AccessType::Write,
            memory.context(1), 1);
        check_fault(write, Fault::LowAddressViolation,
                    "low-address block 1 write rejection");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x2000ULL;
        memory.set_key(2, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target);
        const auto write = zarch::dat::translate(
            chain.asce, chain.virtual_address, AccessType::Write,
            memory.context(1), 1);
        check(write.ok(), "address after low-address block 1 is writable");
    }
}

void test_alias_conflict_detection() {
    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x300000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const std::uint64_t asce_a =
            install_segment_mapping(memory, 0x10000ULL, target, kP);
        const std::uint64_t asce_b =
            install_segment_mapping(memory, 0x20000ULL, target, 0);
        const std::uint64_t va =
            make_virtual_address(0, 0, 0, 4, 5, 0x123);

        const std::vector<AddressSpace> spaces = {
            AddressSpace{1, asce_a}, AddressSpace{2, asce_b}};
        const std::vector<zarch::dat::AccessProbe> probes = {
            zarch::dat::AccessProbe{1, va, AccessType::Write, 1},
            zarch::dat::AccessProbe{2, va, AccessType::Write, 1}};
        const auto conflicts = zarch::dat::detect_conflicting_aliases(
            spaces, probes, memory.context(1));
        check(conflicts.size() == 1, "conflicting alias count");
        if (!conflicts.empty()) {
            check(conflicts[0].physical_frame ==
                      target / zarch::dat::kPageSize,
                  "conflicting alias physical frame");
            check(!conflicts[0].permissions_a.write &&
                      conflicts[0].permissions_b.write,
                  "conflicting alias permissions");
        }
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x300000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const std::uint64_t asce_a =
            install_segment_mapping(memory, 0x10000ULL, target, 0);
        const std::uint64_t asce_b =
            install_segment_mapping(memory, 0x20000ULL, target, 0);
        const std::uint64_t va =
            make_virtual_address(0, 0, 0, 4, 5, 0x123);
        const std::vector<AddressSpace> spaces = {
            AddressSpace{3, asce_a}, AddressSpace{4, asce_b}};
        const std::vector<zarch::dat::AccessProbe> probes = {
            zarch::dat::AccessProbe{3, va, AccessType::Read, 1},
            zarch::dat::AccessProbe{4, va, AccessType::Read, 1}};
        const auto conflicts = zarch::dat::detect_conflicting_aliases(
            spaces, probes, memory.context(1));
        check(conflicts.empty(), "matching alias permissions are not flagged");
    }
}

void test_invalid_entries_and_types() {
    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x200000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target, kInvalid);
        const auto result = zarch::dat::translate(
            chain.asce, chain.virtual_address, AccessType::Read,
            memory.context(1), 1);
        check_fault(result, Fault::RegionEntryInvalid,
                    "invalid RFTE rejection");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL);
        const std::uint64_t target = 0x200000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target);
        memory.put_be64(
            0x10008ULL,
            make_region_entry(0x14000ULL, 0, 0, 2));
        const auto result = zarch::dat::translate(
            chain.asce, chain.virtual_address, AccessType::Read,
            memory.context(1), 1);
        check_fault(result, Fault::TableTypeMismatch,
                    "RFTE table-type mismatch rejection");
    }

    {
        Memory memory(4ULL * 1024ULL * 1024ULL, 0x200100ULL);
        const std::uint64_t target = 0x200000ULL;
        memory.set_key(target / zarch::dat::kPageSize, 0x10);
        const FiveLevel chain =
            install_five_level(memory, 0x10000ULL, target);
        const auto result = zarch::dat::translate(
            chain.asce, chain.virtual_address, AccessType::Read,
            memory.context(1), 1);
        check_fault(result, Fault::PhysicalOutOfRange,
                    "host physical limit enforcement");
    }
}

}  // namespace

int main() {
    test_asce_decoding();
    test_five_level_translation();
    test_start_levels();
    test_tf_tl_bounds();
    test_edat_frames();
    test_dat_protection_inheritance();
    test_storage_keys();
    test_instruction_execution_protection();
    test_low_address_protection();
    test_alias_conflict_detection();
    test_invalid_entries_and_types();

    if (failures == 0) {
        std::cout << "PASS: " << checks << " checks\n";
        return EXIT_SUCCESS;
    }
    std::cerr << failures << " of " << checks << " checks failed\n";
    return EXIT_FAILURE;
}
