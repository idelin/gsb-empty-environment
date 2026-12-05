#include "ia64_memory/ia64_memory.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void expect_true(bool condition, const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "FAIL " << file << ':' << line << " EXPECT_TRUE(" << expression << ")\n";
    }
}

template <typename Actual, typename Expected>
void expect_eq(const Actual& actual, const Expected& expected, const char* expression,
               const char* file, int line) {
    ++g_check_count;
    if (!(actual == expected)) {
        ++g_failure_count;
        std::cerr << "FAIL " << file << ':' << line << " EXPECT_EQ(" << expression
                  << ") actual=" << static_cast<long long>(actual)
                  << " expected=" << static_cast<long long>(expected) << '\n';
    }
}

#define EXPECT_TRUE(condition) \
    ::expect_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define EXPECT_FALSE(condition) EXPECT_TRUE(!(condition))
#define EXPECT_EQ(actual, expected) \
    ::expect_eq((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

using namespace ia64mem;

TlbEntry make_tlb_entry(std::uint64_t virtual_base, std::uint64_t physical_base,
                        std::uint8_t pl, std::uint8_t access_rights,
                        std::uint32_t protection_key = 0, std::uint32_t rid = 0,
                        std::uint8_t page_shift = 12) {
    TlbEntry entry{};
    entry.valid = true;
    entry.region = region_index_of(virtual_base);
    entry.rid = rid;
    entry.virtual_base = virtual_base;
    entry.page_shift = page_shift;
    entry.physical_base = physical_base;
    entry.present = true;
    entry.accessed = false;
    entry.dirty = false;
    entry.pl = pl;
    entry.access_rights = access_rights;
    entry.protection_key = protection_key;
    return entry;
}

const TlbEntry* find_tlb_entry(const ProtectionUnit& unit, std::uint64_t virtual_base) {
    for (const TlbEntry& entry : unit.tlb().entries()) {
        if (entry.virtual_base == virtual_base) {
            return &entry;
        }
    }
    return nullptr;
}

void test_global_address_and_page_geometry() {
    const GlobalAddress one = GlobalAddress::from_region(0x000001u, 0);
    EXPECT_EQ(one.low(), std::uint64_t{1} << 61);
    EXPECT_EQ(one.high(), 0u);

    const GlobalAddress all = GlobalAddress::from_region(0xFFFFFFu, kLow61Mask);
    EXPECT_EQ(all.low(), UINT64_MAX);
    EXPECT_EQ(all.high(), 0x1FFFFFu);
    EXPECT_EQ(all.to_hex().size(), 24u);  // "0x" plus 22 hex digits.

    const GlobalAddress tagged = GlobalAddress::from_region(0x123456u, 0x1000u);
    EXPECT_EQ(tagged.low(), UINT64_C(0xC000000000001000));
    EXPECT_EQ(tagged.high(), 0x2468Au);

    EXPECT_EQ(region_index_of(0x0000000000000000ULL), 0);
    EXPECT_EQ(region_index_of(0x2000000000000000ULL), 1);
    EXPECT_EQ(region_index_of(0xE000000000000000ULL), 7);
    EXPECT_EQ(region_index_of(UINT64_MAX), 7);

    for (std::uint8_t shift = 12; shift <= 28; ++shift) {
        EXPECT_TRUE(is_supported_page_shift(shift));
        EXPECT_TRUE(is_supported_page_size(page_size_from_shift(shift)));
    }
    EXPECT_FALSE(is_supported_page_shift(11));
    EXPECT_FALSE(is_supported_page_shift(29));
    EXPECT_TRUE(is_supported_page_size(4096));
    EXPECT_TRUE(is_supported_page_size(256ULL * 1024ULL * 1024ULL));
    EXPECT_FALSE(is_supported_page_size(2048));
    EXPECT_FALSE(is_supported_page_size(512ULL * 1024ULL * 1024ULL));

    EXPECT_EQ(page_base_of(0x123456789ULL, 12), 0x123456000ULL);
    EXPECT_EQ(page_base_of(0x10001234ULL, 28), 0x10000000ULL);

    std::uint64_t end = 0;
    EXPECT_TRUE(checked_range_end(0x1000, 8, end));
    EXPECT_EQ(end, 0x1008ULL);
    EXPECT_FALSE(checked_range_end(UINT64_MAX, 16, end));
}

void test_tlb_read_write_updates_a_and_d() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.set_cpl(3);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x1000, 3, 2));
    memory.data()[0x1000] = 10;
    memory.data()[0x1001] = 20;

    std::uint8_t output[2] = {0, 0};
    AccessResult read_result = unit.read(0x1000, output, sizeof(output));
    EXPECT_TRUE(read_result.ok);
    EXPECT_EQ(output[0], 10);
    EXPECT_EQ(output[1], 20);
    EXPECT_EQ(read_result.pages.size(), 1u);
    EXPECT_TRUE(read_result.pages.front().resolved_from_tlb);
    const TlbEntry* entry = find_tlb_entry(unit, 0x1000);
    EXPECT_TRUE(entry != nullptr);
    EXPECT_TRUE(entry->accessed);
    EXPECT_FALSE(entry->dirty);
    EXPECT_EQ(read_result.pages.front().global_address.high(), 0u);

    const std::uint8_t input[2] = {7, 8};
    AccessResult write_result = unit.write(0x1000, input, sizeof(input));
    EXPECT_TRUE(write_result.ok);
    EXPECT_EQ(memory.data()[0x1000], 7);
    EXPECT_EQ(memory.data()[0x1001], 8);
    entry = find_tlb_entry(unit, 0x1000);
    EXPECT_TRUE(entry->accessed);
    EXPECT_TRUE(entry->dirty);
    EXPECT_EQ(unit.processor_status().cpl, 3);
}

void test_cross_page_access_checks_each_page_and_copies_segments() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x1000, 3, 2));
    unit.add_tlb_entry(make_tlb_entry(0x2000, 0x2000, 3, 2));

    for (std::size_t i = 0; i < 8; ++i) {
        memory.data()[0x1FFE + i] = static_cast<std::uint8_t>(100 + i);
    }

    std::uint8_t output[8] = {};
    AccessResult result = unit.read(0x1FFE, output, 8);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.pages.size(), 2u);
    EXPECT_EQ(result.pages[0].byte_count, 2u);
    EXPECT_EQ(result.pages[1].byte_count, 6u);
    EXPECT_EQ(result.pages[0].physical_address, 0x1FFEULL);
    EXPECT_EQ(result.pages[1].physical_address, 0x2000ULL);
    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(output[i], static_cast<std::uint8_t>(100 + i));
    }

    const std::uint8_t input[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    result = unit.write(0x1FFE, input, 8);
    EXPECT_TRUE(result.ok);
    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(memory.data()[0x1FFE + i], input[i]);
    }
    EXPECT_TRUE(find_tlb_entry(unit, 0x1000)->dirty);
    EXPECT_TRUE(find_tlb_entry(unit, 0x2000)->dirty);
}

void test_failed_cross_page_write_rolls_back_all_metadata_and_data() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x1000, 3, 2));
    unit.add_tlb_entry(make_tlb_entry(0x2000, 0x2000, 3, 0));  // R only.

    const std::uint8_t input[8] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11, 0x22};
    AccessResult result = unit.write(0x1FFE, input, sizeof(input));
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.fault.code),
              static_cast<int>(FaultCode::AccessRightDenied));
    EXPECT_EQ(result.fault.address, 0x2000ULL);

    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(memory.data()[0x1FFE + i], 0);
    }
    const TlbEntry* first = find_tlb_entry(unit, 0x1000);
    const TlbEntry* second = find_tlb_entry(unit, 0x2000);
    EXPECT_TRUE(first != nullptr && second != nullptr);
    EXPECT_FALSE(first->accessed);
    EXPECT_FALSE(first->dirty);
    EXPECT_FALSE(second->accessed);
    EXPECT_FALSE(second->dirty);
    EXPECT_EQ(unit.tlb().size(), 2u);
    EXPECT_EQ(unit.processor_status().cpl, 3);
}

void test_failed_vhpt_walk_does_not_install_tlb_or_set_a() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.regions()[0].vhpt_enabled = true;

    VhptEntry first;
    first.format = VhptFormat::Short;
    first.region = 0;
    first.rid = 0;
    first.virtual_base = 0x1000;
    first.translation = make_tlb_entry(0x1000, 0x1000, 3, 2);
    unit.add_vhpt_entry(first);

    VhptEntry second;
    second.format = VhptFormat::Short;
    second.region = 0;
    second.rid = 0;
    second.virtual_base = 0x2000;
    second.translation = make_tlb_entry(0x2000, 0x2000, 3, 0);
    unit.add_vhpt_entry(second);

    const std::uint8_t input[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    AccessResult result = unit.write(0x1FFE, input, sizeof(input));
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.fault.code),
              static_cast<int>(FaultCode::AccessRightDenied));
    EXPECT_EQ(unit.tlb().size(), 0u);
    EXPECT_FALSE(unit.vhpt().entries()[0].translation.accessed);
    EXPECT_FALSE(unit.vhpt().entries()[1].translation.accessed);
}

void test_pkr_missing_conflict_and_disable_bits() {
    ProtectionUnit unit(1U << 16);
    unit.set_cpl(3);
    unit.set_protection_keys_enabled(true);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x1000, 3, 2, 0xABCDEF));
    unit.add_tlb_entry(make_tlb_entry(0x2000, 0x2000, 3, 3, 0xABCDEF));

    std::uint8_t output = 0;
    AccessResult missing = unit.read(0x1000, &output, 1);
    EXPECT_FALSE(missing.ok);
    EXPECT_EQ(static_cast<int>(missing.fault.code),
              static_cast<int>(FaultCode::KeyMissing));
    EXPECT_EQ(missing.fault.protection_key, 0xABCDEFu);
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);

    ProtectionKeyRegister pkr0;
    pkr0.valid = true;
    pkr0.key = 0xABCDEF;
    unit.protection_keys()[0] = pkr0;
    ProtectionKeyRegister pkr1 = pkr0;
    unit.protection_keys()[1] = pkr1;

    AccessResult conflict = unit.read(0x1000, &output, 1);
    EXPECT_FALSE(conflict.ok);
    EXPECT_EQ(static_cast<int>(conflict.fault.code),
              static_cast<int>(FaultCode::KeyConflict));
    EXPECT_EQ(conflict.fault.pkr_index, 0);
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);

    unit.protection_keys()[1].valid = false;
    unit.protection_keys()[0].read_disabled = true;
    AccessResult read_denied = unit.read(0x1000, &output, 1);
    EXPECT_FALSE(read_denied.ok);
    EXPECT_EQ(static_cast<int>(read_denied.fault.code),
              static_cast<int>(FaultCode::KeyReadDenied));
    EXPECT_EQ(read_denied.fault.pkr_index, 0);

    unit.protection_keys()[0].read_disabled = false;
    unit.protection_keys()[0].write_disabled = true;
    const std::uint8_t value = 1;
    AccessResult write_denied = unit.write(0x1000, &value, 1);
    EXPECT_FALSE(write_denied.ok);
    EXPECT_EQ(static_cast<int>(write_denied.fault.code),
              static_cast<int>(FaultCode::KeyWriteDenied));

    unit.protection_keys()[0].write_disabled = false;
    unit.protection_keys()[0].execute_disabled = true;
    AccessResult exec_denied = unit.fetch(0x2000);
    EXPECT_FALSE(exec_denied.ok);
    EXPECT_EQ(static_cast<int>(exec_denied.fault.code),
              static_cast<int>(FaultCode::KeyExecuteDenied));
    EXPECT_FALSE(find_tlb_entry(unit, 0x2000)->accessed);

    unit.protection_keys()[0].execute_disabled = false;
    AccessResult exec_ok = unit.fetch(0x2000);
    EXPECT_TRUE(exec_ok.ok);
    EXPECT_TRUE(find_tlb_entry(unit, 0x2000)->accessed);

    output = 0;
    AccessResult read_ok = unit.read(0x1000, &output, 1);
    EXPECT_TRUE(read_ok.ok);
    EXPECT_TRUE(find_tlb_entry(unit, 0x1000)->accessed);
}

struct GateFixture {
    VectorMemory memory{1U << 16};
    ProtectionUnit unit{memory};

    GateFixture(std::uint8_t cpl, std::uint8_t pl, std::uint8_t ar) {
        unit.set_cpl(cpl);
        unit.add_tlb_entry(make_tlb_entry(0x1000, 0x3000, pl, ar));
    }
};

void test_epc_successful_controlled_elevation() {
    GateFixture fixture(3, 0, 7);
    EpcResult result = fixture.unit.epc_enter(0x1000, 0);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.previous_cpl, 3);
    EXPECT_EQ(result.cpl, 0);
    EXPECT_EQ(fixture.unit.processor_status().cpl, 0);
    const TlbEntry* gate = find_tlb_entry(fixture.unit, 0x1000);
    EXPECT_TRUE(gate != nullptr);
    EXPECT_TRUE(gate->accessed);
    EXPECT_EQ(result.gate.entry.access_rights, 7);

    GateFixture partial(3, 3, 7);
    EpcResult partial_result = partial.unit.epc_enter(0x1000, 2);
    EXPECT_TRUE(partial_result.ok);
    EXPECT_EQ(partial_result.cpl, 2);
    EXPECT_EQ(partial.unit.processor_status().cpl, 2);
}

void test_epc_rejects_demotion_wrong_gate_and_speculation() {
    GateFixture demotion(3, 0, 7);
    EpcResult demotion_result = demotion.unit.epc_enter(0x1000, 3);
    EXPECT_FALSE(demotion_result.ok);
    EXPECT_EQ(static_cast<int>(demotion_result.fault.code),
              static_cast<int>(FaultCode::EpcDemotion));
    EXPECT_EQ(demotion.unit.processor_status().cpl, 3);
    EXPECT_FALSE(find_tlb_entry(demotion.unit, 0x1000)->accessed);

    GateFixture wrong_ar(3, 0, 1);
    EpcResult wrong_ar_result = wrong_ar.unit.epc_enter(0x1000, 0);
    EXPECT_FALSE(wrong_ar_result.ok);
    EXPECT_EQ(static_cast<int>(wrong_ar_result.fault.code),
              static_cast<int>(FaultCode::EpcNotGate));
    EXPECT_EQ(wrong_ar.unit.processor_status().cpl, 3);
    EXPECT_FALSE(find_tlb_entry(wrong_ar.unit, 0x1000)->accessed);

    GateFixture bad_pl(1, 2, 7);
    EpcResult pl_result = bad_pl.unit.epc_enter(0x1000, 0);
    EXPECT_FALSE(pl_result.ok);
    EXPECT_EQ(static_cast<int>(pl_result.fault.code),
              static_cast<int>(FaultCode::EpcPrivilegeCheckFailed));
    EXPECT_EQ(bad_pl.unit.processor_status().cpl, 1);
    EXPECT_FALSE(find_tlb_entry(bad_pl.unit, 0x1000)->accessed);

    GateFixture speculative_psr(3, 0, 7);
    speculative_psr.unit.set_speculative(true);
    EpcResult speculative_result = speculative_psr.unit.epc_enter(0x1000, 0);
    EXPECT_FALSE(speculative_result.ok);
    EXPECT_EQ(static_cast<int>(speculative_result.fault.code),
              static_cast<int>(FaultCode::SpeculativeEpc));
    EXPECT_EQ(speculative_psr.unit.processor_status().cpl, 3);

    GateFixture speculative_request(3, 0, 7);
    EpcRequest request{0x1000, 0, true, 1};
    EpcResult request_result = speculative_request.unit.epc_enter(request);
    EXPECT_FALSE(request_result.ok);
    EXPECT_EQ(static_cast<int>(request_result.fault.code),
              static_cast<int>(FaultCode::SpeculativeEpc));
    EXPECT_EQ(speculative_request.unit.processor_status().cpl, 3);

    GateFixture invalid_target(3, 0, 7);
    EpcResult invalid_target_result = invalid_target.unit.epc_enter(0x1000, 4);
    EXPECT_FALSE(invalid_target_result.ok);
    EXPECT_EQ(static_cast<int>(invalid_target_result.fault.code),
              static_cast<int>(FaultCode::InvalidPrivilegeLevel));
}

void test_epc_cross_page_gate_is_validated_page_by_page() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.set_cpl(3);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x4000, 0, 7));
    unit.add_tlb_entry(make_tlb_entry(0x2000, 0x5000, 0, 1));

    EpcResult result = unit.epc_enter(0x1FFC, 0, false, 8);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.fault.code),
              static_cast<int>(FaultCode::EpcNotGate));
    EXPECT_EQ(unit.processor_status().cpl, 3);
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);
    EXPECT_FALSE(find_tlb_entry(unit, 0x2000)->accessed);

    unit.tlb().clear();
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x4000, 0, 7));
    unit.add_tlb_entry(make_tlb_entry(0x2000, 0x5000, 0, 7));
    EpcResult valid_cross = unit.epc_enter(0x1FFC, 0, false, 8);
    EXPECT_TRUE(valid_cross.ok);
    EXPECT_EQ(unit.processor_status().cpl, 0);
    EXPECT_TRUE(find_tlb_entry(unit, 0x1000)->accessed);
    EXPECT_TRUE(find_tlb_entry(unit, 0x2000)->accessed);
}

void test_epc_gate_uses_protection_keys() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.set_cpl(3);
    unit.set_protection_keys_enabled(true);
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x3000, 0, 7, 0x123456));

    EpcResult missing_key = unit.epc_enter(0x1000, 0);
    EXPECT_FALSE(missing_key.ok);
    EXPECT_EQ(static_cast<int>(missing_key.fault.code),
              static_cast<int>(FaultCode::KeyMissing));
    EXPECT_EQ(unit.processor_status().cpl, 3);
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);

    ProtectionKeyRegister pkr{};
    pkr.valid = true;
    pkr.key = 0x123456;
    pkr.execute_disabled = true;
    unit.protection_keys()[0] = pkr;

    EpcResult execute_denied = unit.epc_enter(0x1000, 0);
    EXPECT_FALSE(execute_denied.ok);
    EXPECT_EQ(static_cast<int>(execute_denied.fault.code),
              static_cast<int>(FaultCode::KeyExecuteDenied));
    EXPECT_EQ(execute_denied.fault.pkr_index, 0);
    EXPECT_EQ(unit.processor_status().cpl, 3);
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);

    unit.protection_keys()[0].execute_disabled = false;
    EpcResult allowed = unit.epc_enter(0x1000, 0);
    EXPECT_TRUE(allowed.ok);
    EXPECT_EQ(unit.processor_status().cpl, 0);
    EXPECT_TRUE(find_tlb_entry(unit, 0x1000)->accessed);
}

void test_64bit_wrap_is_blocked_before_translation() {
    ProtectionUnit unit;
    AccessResult result = unit.authorize(UINT64_MAX, 16, AccessType::Read);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.fault.code),
              static_cast<int>(FaultCode::AddressWrap));
    EXPECT_EQ(unit.tlb().size(), 0u);

    std::uint8_t buffer[4] = {};
    AccessResult write_result = unit.write(UINT64_MAX - 1, buffer, 8);
    EXPECT_FALSE(write_result.ok);
    EXPECT_EQ(static_cast<int>(write_result.fault.code),
              static_cast<int>(FaultCode::AddressWrap));
}

void test_cross_region_frame_alias_is_blocked() {
    VectorMemory memory(1U << 16);
    ProtectionUnit unit(memory);
    unit.regions()[0] = make_region_register(0, 4096, false);
    unit.regions()[1] = make_region_register(1, 4096, false);

    const std::uint64_t region_one_address = std::uint64_t{1} << 61 | 0x1000;
    unit.add_tlb_entry(make_tlb_entry(0x1000, 0x5000, 3, 3, 0, 0));
    unit.add_tlb_entry(make_tlb_entry(region_one_address, 0x5000, 3, 3, 0, 1));

    std::uint8_t output[1] = {};
    AccessResult result = unit.read(0x1000, output, 1);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.fault.code),
              static_cast<int>(FaultCode::FrameAlias));
    EXPECT_FALSE(find_tlb_entry(unit, 0x1000)->accessed);
    EXPECT_FALSE(find_tlb_entry(unit, region_one_address)->accessed);

    unit.set_alias_policy(AliasPolicy::Disabled);
    AccessResult allowed = unit.read(0x1000, output, 1);
    EXPECT_TRUE(allowed.ok);
    EXPECT_TRUE(find_tlb_entry(unit, 0x1000)->accessed);
}

void test_short_and_long_vhpt_formats_and_codecs() {
    VectorMemory short_memory(1U << 16);
    ProtectionUnit short_unit(short_memory);
    short_unit.regions()[0].vhpt_enabled = true;
    const TlbEntry short_pte = make_tlb_entry(0x1000, 0x4000, 3, 2);
    VhptEntry short_entry;
    short_entry.format = VhptFormat::Short;
    short_entry.region = 0;
    short_entry.rid = 0;
    short_entry.virtual_base = 0x1000;
    short_entry.translation = short_pte;
    short_entry.raw_words[0] = encode_short_vhpt_word(short_pte);
    short_unit.add_vhpt_entry(short_entry);
    short_memory.data()[0x4000] = 31;
    short_memory.data()[0x4001] = 32;

    std::uint8_t output[2] = {};
    AccessResult short_result = short_unit.read(0x1000, output, 2);
    EXPECT_TRUE(short_result.ok);
    EXPECT_EQ(output[0], 31);
    EXPECT_EQ(output[1], 32);
    EXPECT_EQ(short_result.pages.front().vhpt_format, VhptFormat::Short);
    EXPECT_EQ(short_unit.tlb().size(), 1u);
    EXPECT_TRUE(short_unit.tlb().entries().front().accessed);

    VectorMemory long_memory(1U << 16);
    ProtectionUnit long_unit(long_memory);
    long_unit.regions()[0].vhpt_enabled = true;
    TlbEntry long_pte = make_tlb_entry(0x2000, 0x6000, 3, 1);
    long_pte.protection_key = 0x123456;
    VhptEntry long_entry;
    long_entry.format = VhptFormat::Long;
    long_entry.region = 0;
    long_entry.rid = 0;
    long_entry.virtual_base = 0x2000;
    long_entry.translation = long_pte;
    long_entry.raw_words = encode_long_vhpt(long_pte);
    long_unit.add_vhpt_entry(long_entry);
    long_memory.data()[0x6000] = 41;

    std::uint8_t long_output = 0;
    AccessResult long_result = long_unit.read(0x2000, &long_output, 1);
    EXPECT_TRUE(long_result.ok);
    EXPECT_EQ(long_output, 41);
    EXPECT_EQ(long_result.pages.front().vhpt_format, VhptFormat::Long);
    EXPECT_EQ(long_unit.tlb().size(), 1u);

    TlbEntry original = make_tlb_entry(0x1000, 0x1234000, 2, 5, 0xABCDEF, 0x123456);
    const std::uint64_t short_word = encode_short_vhpt_word(original);
    TlbEntry decoded_short{};
    EXPECT_TRUE(decode_short_vhpt_word(short_word, 0x1000, 0x123456, 0, decoded_short));
    EXPECT_EQ(decoded_short.pl, 2);
    EXPECT_EQ(decoded_short.access_rights, 5);
    EXPECT_EQ(decoded_short.protection_key, 0xABCDEFu);
    EXPECT_EQ(decoded_short.physical_base, 0x1234000ULL);
    EXPECT_EQ(decoded_short.rid, 0x123456u);

    TlbEntry long_original = make_tlb_entry(0x3000, 0x123456789000ULL, 1, 3, 0x000001);
    const auto long_words = encode_long_vhpt(long_original);
    TlbEntry decoded_long{};
    EXPECT_TRUE(decode_long_vhpt(long_words[0], long_words[1], 0x3000, 0, 0, decoded_long));
    EXPECT_EQ(decoded_long.physical_base, 0x123456789000ULL);
    EXPECT_EQ(decoded_long.pl, 1);
    EXPECT_EQ(decoded_long.access_rights, 3);
}

void test_large_page_geometry_is_supported_by_authorize() {
    ProtectionUnit unit;
    unit.add_tlb_entry(make_tlb_entry(0x10000000ULL, 0x10000000ULL, 3, 3, 0, 0, 28));
    AccessResult result = unit.authorize(0x10000000ULL + 0x1234, 1, AccessType::Read);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.pages.size(), 1u);
    EXPECT_EQ(result.pages.front().page_size, 256ULL * 1024ULL * 1024ULL);
    EXPECT_EQ(result.pages.front().page_virtual_base, 0x10000000ULL);
    EXPECT_EQ(result.pages.front().physical_address, 0x10001234ULL);
}

}  // namespace

struct TestCase {
    const char* name;
    void (*function)();
};

int main() {
    const std::vector<TestCase> tests = {
        {"global-address-and-page-geometry", test_global_address_and_page_geometry},
        {"tlb-read-write-a-d", test_tlb_read_write_updates_a_and_d},
        {"cross-page-success", test_cross_page_access_checks_each_page_and_copies_segments},
        {"cross-page-rollback", test_failed_cross_page_write_rolls_back_all_metadata_and_data},
        {"vhpt-miss-atomicity", test_failed_vhpt_walk_does_not_install_tlb_or_set_a},
        {"pkr-missing-conflict-disable", test_pkr_missing_conflict_and_disable_bits},
        {"epc-success-gate", test_epc_successful_controlled_elevation},
        {"epc-rejection-gate", test_epc_rejects_demotion_wrong_gate_and_speculation},
        {"epc-cross-page-gate", test_epc_cross_page_gate_is_validated_page_by_page},
        {"epc-gate-pkr", test_epc_gate_uses_protection_keys},
        {"address-wrap-blocked", test_64bit_wrap_is_blocked_before_translation},
        {"cross-region-frame-alias", test_cross_region_frame_alias_is_blocked},
        {"short-long-vhpt-codecs", test_short_and_long_vhpt_formats_and_codecs},
        {"large-page-256m", test_large_page_geometry_is_supported_by_authorize},
    };

    for (const TestCase& test : tests) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        std::cout << "[ COMPLETED ] " << test.name << '\n';
    }

    std::cout << "\nChecks: " << g_check_count << ", failures: " << g_failure_count << '\n';
    if (g_failure_count == 0) {
        std::cout << "All ia64_memory tests passed.\n";
        return 0;
    }
    std::cerr << "ia64_memory test suite failed.\n";
    return 1;
}
