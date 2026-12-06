#include "sh4_mmu/sh4_mmu.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace sh4mmu;

namespace {

constexpr u8 TEST_ASID = 0x21;
int g_check_count = 0;

void report_check_failure(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "CHECK failed: %s at %s:%d\n", expression, file, line);
    std::abort();
}

#define CHECK(expression)                                                                          \
    do {                                                                                           \
        ++g_check_count;                                                                           \
        if (!(expression)) report_check_failure(#expression, __FILE__, __LINE__);                  \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        ++g_check_count;                                                                           \
        auto check_actual = (actual);                                                              \
        auto check_expected = (expected);                                                         \
        if (!(check_actual == check_expected)) {                                                  \
            std::fprintf(stderr, "CHECK_EQ failed: %s != %s at %s:%d\n", #actual, #expected,      \
                         __FILE__, __LINE__);                                                      \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

size_t add_utlb_mapping(MmuEngine& engine, u32 virtual_address, u32 physical_base,
                        PageSizeCode page_size, u8 protection = 3, bool shared = false,
                        bool dirty = true, u8 asid = TEST_ASID) {
    const u32 pteh = pteh_for_virtual_address(virtual_address, asid);
    const u32 ptel = make_ptel(physical_base, page_size, protection, shared, true, false, dirty);
    return engine.add_utlb(pteh, ptel);
}

size_t add_itlb_mapping(MmuEngine& engine, u32 virtual_address, u32 physical_base,
                        PageSizeCode page_size, u8 protection = 3, bool shared = false,
                        bool dirty = true, u8 asid = TEST_ASID) {
    const u32 pteh = pteh_for_virtual_address(virtual_address, asid);
    const u32 ptel = make_ptel(physical_base, page_size, protection, shared, true, false, dirty);
    return engine.add_itlb(pteh, ptel);
}

void fill_burst(std::array<u8, STORE_QUEUE_BURST_BYTES>& burst, u8 seed) {
    for (std::size_t index = 0; index < burst.size(); ++index) {
        burst[index] = static_cast<u8>(seed + static_cast<u8>(index));
    }
}

class FailSecondWriteMemory final : public IPhysicalMemory {
public:
    FailSecondWriteMemory(u32 base_address, std::size_t size, u32 fail_address)
        : backing_(base_address, size), fail_address_(fail_address) {}

    bool read_physical(u32 address, void* destination, std::size_t length, Fault* fault) override {
        return backing_.read_physical(address, destination, length, fault);
    }

    bool write_physical(u32 address, const void* source, std::size_t length, Fault* fault) override {
        if (address == fail_address_ && length == 4) {
            if (fault != nullptr) {
                *fault = Fault{FaultCode::PhysicalMemoryFault, address, static_cast<u32>(length),
                               address, -1, {}, "injected second-segment write failure"};
            }
            return false;
        }
        return backing_.write_physical(address, source, length, fault);
    }

    u8* data() noexcept { return backing_.data(); }

private:
    FlatPhysicalMemory backing_;
    u32 fail_address_;
};

void test_four_page_sizes() {
    FlatPhysicalMemory memory(0x00000000u, 4u * 1024u * 1024u);
    MmuEngine engine(&memory);
    engine.set_at(true);
    engine.set_asid(TEST_ASID);

    const struct Case {
        PageSizeCode size;
        u32 virtual_base;
        u32 physical_base;
        u8 payload_seed;
    } cases[] = {
        {PageSizeCode::OneKiloByte, 0x00001000u, 0x00010000u, 0x10},
        {PageSizeCode::FourKiloByte, 0x00002000u, 0x00020000u, 0x20},
        {PageSizeCode::SixtyFourKiloByte, 0x00010000u, 0x00100000u, 0x30},
        {PageSizeCode::OneMegaByte, 0x00200000u, 0x00300000u, 0x40},
    };

    for (const Case& test_case : cases) {
        add_utlb_mapping(engine, test_case.virtual_base, test_case.physical_base, test_case.size);

        const u32 page_bytes = page_size_bytes(test_case.size);
        const u32 virtual_address = test_case.virtual_base + page_bytes - 4u;
        const u32 physical_address = test_case.physical_base + page_bytes - 4u;
        const u8 payload[4] = {
            test_case.payload_seed,
            static_cast<u8>(test_case.payload_seed + 1),
            static_cast<u8>(test_case.payload_seed + 2),
            static_cast<u8>(test_case.payload_seed + 3),
        };

        WriteOutcome write_outcome = engine.write(virtual_address, payload, sizeof(payload),
                                                  Privilege::User, TEST_ASID);
        CHECK(write_outcome.ok);
        if (!write_outcome.ok) {
            std::fprintf(stderr, "page-size write fault: %s\n", write_outcome.fault.message.c_str());
        }

        for (std::size_t index = 0; index < sizeof(payload); ++index) {
            CHECK_EQ(memory.data()[physical_address + index], payload[index]);
        }

        Translation translation = engine.translate_data(virtual_address, Privilege::User, TEST_ASID);
        CHECK(translation.ok);
        CHECK_EQ(translation.page_size, test_case.size);
        CHECK_EQ(translation.physical_address, physical_address);

        ReadOutcome read_outcome = engine.read(virtual_address, sizeof(payload), Privilege::User,
                                               TEST_ASID);
        CHECK(read_outcome.ok);
        CHECK_EQ(read_outcome.data.size(), sizeof(payload));
        CHECK(std::memcmp(read_outcome.data.data(), payload, sizeof(payload)) == 0);
    }
}

void test_asid_shared_and_single_virtual() {
    FlatPhysicalMemory memory(0x00000000u, 1024u * 1024u);
    MmuEngine engine(&memory);
    engine.set_at(true);

    constexpr u32 virtual_address = 0x00004000u;
    constexpr u32 physical_base = 0x00030000u;
    add_utlb_mapping(engine, virtual_address, physical_base, PageSizeCode::FourKiloByte, 3, false,
                     true, 0x10);

    Translation wrong_asid = engine.translate_data(virtual_address, Privilege::User, 0x20);
    CHECK(!wrong_asid.ok);
    CHECK_EQ(wrong_asid.fault.code, FaultCode::TlbMiss);

    Translation matching_asid = engine.translate_data(virtual_address, Privilege::User, 0x10);
    CHECK(matching_asid.ok);
    CHECK_EQ(matching_asid.physical_address, physical_base);

    engine.set_sv(true);
    Translation single_virtual = engine.translate_data(virtual_address, Privilege::User, 0x99);
    CHECK(single_virtual.ok);

    engine.set_sv(false);
    engine.utlb_entry(0).ptel |= PTEL_SH;
    Translation shared = engine.translate_data(virtual_address, Privilege::User, 0x99);
    CHECK(shared.ok);
}

void test_multi_hit_in_utlb_and_itlb() {
    FlatPhysicalMemory memory(0x00000000u, 4u * 1024u * 1024u);
    MmuEngine engine(&memory);
    engine.set_at(true);

    constexpr u32 virtual_address = 0x00005000u;
    const u32 pteh = pteh_for_virtual_address(virtual_address, TEST_ASID);
    engine.add_utlb(pteh, make_ptel(0x00040000u, PageSizeCode::FourKiloByte, 3));
    engine.add_utlb(pteh, make_ptel(0x00041000u, PageSizeCode::FourKiloByte, 3));
    engine.add_itlb(pteh, make_ptel(0x00042000u, PageSizeCode::FourKiloByte, 3));
    engine.add_itlb(pteh, make_ptel(0x00043000u, PageSizeCode::FourKiloByte, 3));

    Translation data_translation = engine.translate_data(virtual_address, Privilege::User, TEST_ASID);
    CHECK(!data_translation.ok);
    CHECK_EQ(data_translation.fault.code, FaultCode::TlbMultiHit);
    CHECK_EQ(data_translation.match_count, 2);
    CHECK_EQ(data_translation.fault.tlb_indices.size(), 2u);

    const u8 payload[4] = {0x01, 0x02, 0x03, 0x04};
    WriteOutcome data_write = engine.write(virtual_address, payload, sizeof(payload),
                                           Privilege::User, TEST_ASID);
    CHECK(!data_write.ok);
    CHECK_EQ(data_write.fault.code, FaultCode::TlbMultiHit);

    Translation instruction_translation =
        engine.translate_instruction(virtual_address, Privilege::User, TEST_ASID);
    CHECK(!instruction_translation.ok);
    CHECK_EQ(instruction_translation.fault.code, FaultCode::TlbMultiHit);
    CHECK_EQ(instruction_translation.match_count, 2);

    ReadOutcome fetch = engine.fetch(virtual_address, 2, Privilege::User, TEST_ASID);
    CHECK(!fetch.ok);
    CHECK_EQ(fetch.fault.code, FaultCode::TlbMultiHit);
}

void test_privilege_boundary_permissions_and_dirty() {
    FlatPhysicalMemory memory(0x00000000u, 1024u * 1024u);
    MmuEngine engine(&memory);
    engine.set_at(true);

    const u8 payload[4] = {0xA5, 0x5A, 0x0F, 0xF0};
    WriteOutcome kernel_write = engine.write(KERNEL_ADDRESS_BASE, payload, sizeof(payload),
                                            Privilege::User, 0);
    CHECK(!kernel_write.ok);
    CHECK_EQ(kernel_write.fault.code, FaultCode::KernelAddressViolation);

    ReadOutcome kernel_read = engine.read(KERNEL_ADDRESS_BASE, sizeof(payload), Privilege::User, 0);
    CHECK(!kernel_read.ok);
    CHECK_EQ(kernel_read.fault.code, FaultCode::KernelAddressViolation);

    WriteOutcome supervisor_without_tlb =
        engine.write(KERNEL_ADDRESS_BASE, payload, sizeof(payload), Privilege::Supervisor, 0);
    CHECK(!supervisor_without_tlb.ok);
    CHECK_EQ(supervisor_without_tlb.fault.code, FaultCode::TlbMiss);

    MmuEngine read_only_engine(&memory);
    read_only_engine.set_at(true);
    constexpr u32 read_only_va = 0x00007000u;
    constexpr u32 read_only_pa = 0x00060000u;
    add_utlb_mapping(read_only_engine, read_only_va, read_only_pa, PageSizeCode::FourKiloByte, 1);
    memory.data()[read_only_pa] = 0x77;

    ReadOutcome read_only_read =
        read_only_engine.read(read_only_va, 1, Privilege::User, TEST_ASID);
    CHECK(read_only_read.ok);
    CHECK_EQ(read_only_read.data[0], 0x77);

    WriteOutcome read_only_write = read_only_engine.write(read_only_va, payload, sizeof(payload),
                                                          Privilege::User, TEST_ASID);
    CHECK(!read_only_write.ok);
    CHECK_EQ(read_only_write.fault.code, FaultCode::PermissionDenied);
    CHECK_EQ(memory.data()[read_only_pa], 0x77);

    MmuEngine dirty_engine(&memory);
    dirty_engine.set_at(true);
    constexpr u32 dirty_va = 0x00008000u;
    constexpr u32 dirty_pa = 0x00070000u;
    const size_t dirty_index = add_utlb_mapping(dirty_engine, dirty_va, dirty_pa,
                                                 PageSizeCode::FourKiloByte, 3, false, false);
    memory.data()[dirty_pa] = 0xAB;

    WriteOutcome initial_write = dirty_engine.write(dirty_va, payload, sizeof(payload),
                                                    Privilege::User, TEST_ASID);
    CHECK(!initial_write.ok);
    CHECK_EQ(initial_write.fault.code, FaultCode::InitialWriteFault);
    CHECK_EQ(memory.data()[dirty_pa], 0xAB);

    dirty_engine.utlb_entry(dirty_index).ptel |= PTEL_D;
    WriteOutcome retry_write = dirty_engine.write(dirty_va, payload, sizeof(payload),
                                                   Privilege::User, TEST_ASID);
    CHECK(retry_write.ok);
    CHECK(std::memcmp(memory.data() + dirty_pa, payload, sizeof(payload)) == 0);

    MmuEngine supervisor_pr_engine(&memory);
    supervisor_pr_engine.set_at(true);
    constexpr u32 supervisor_va = 0x00009000u;
    constexpr u32 supervisor_pa = 0x00080000u;
    add_utlb_mapping(supervisor_pr_engine, supervisor_va, supervisor_pa,
                     PageSizeCode::FourKiloByte, 2);

    WriteOutcome user_denied = supervisor_pr_engine.write(supervisor_va, payload, sizeof(payload),
                                                           Privilege::User, TEST_ASID);
    CHECK(!user_denied.ok);
    CHECK_EQ(user_denied.fault.code, FaultCode::PermissionDenied);

    WriteOutcome supervisor_allowed =
        supervisor_pr_engine.write(supervisor_va, payload, sizeof(payload), Privilege::Supervisor,
                                    TEST_ASID);
    CHECK(supervisor_allowed.ok);
    CHECK(std::memcmp(memory.data() + supervisor_pa, payload, sizeof(payload)) == 0);
}

void test_sqmd_privilege_isolation() {
    MmuEngine engine;
    engine.set_sqmd(true);

    const u8 payload[4] = {0x10, 0x20, 0x30, 0x40};
    WriteOutcome user_write = engine.write(STORE_QUEUE_BASE, payload, sizeof(payload),
                                           Privilege::User, 0);
    CHECK(!user_write.ok);
    CHECK_EQ(user_write.fault.code, FaultCode::StoreQueuePrivilegeViolation);
    CHECK(!engine.queue_dirty(0));

    WriteOutcome user_end_write =
        engine.write(STORE_QUEUE_END, payload, 1, Privilege::User, 0);
    CHECK(!user_end_write.ok);
    CHECK_EQ(user_end_write.fault.code, FaultCode::StoreQueuePrivilegeViolation);
    CHECK(!engine.queue_dirty(1));

    WriteOutcome supervisor_write = engine.write(STORE_QUEUE_BASE, payload, sizeof(payload),
                                                 Privilege::Supervisor, 0);
    CHECK(supervisor_write.ok);
    CHECK(engine.queue_dirty(0));
    CHECK_EQ(engine.queue_bytes(0)[0], payload[0]);
    CHECK_EQ(engine.queue_bytes(0)[3], payload[3]);

    engine.set_sqmd(false);
    WriteOutcome user_allowed = engine.write(STORE_QUEUE_BASE, payload, sizeof(payload),
                                             Privilege::User, 0);
    CHECK(user_allowed.ok);
    CHECK(engine.queue_dirty(0));
}

void test_pref_at_zero_uses_qacr_and_protection() {
    FlatPhysicalMemory memory(0x20000000u, 64u * 1024u);
    MmuEngine engine(&memory);
    engine.write_qacr(0, 0x04u);
    engine.write_qacr(1, 0x04u);
    CHECK_EQ(engine.qacr_raw(0), 0x04u);
    CHECK_EQ(engine.qacr(0).physical_area_base(), 0x20000000u);
    CHECK_EQ(engine.qacr(1).physical_area_base(), 0x20000000u);

    std::array<u8, STORE_QUEUE_BURST_BYTES> burst{};
    fill_burst(burst, 0x60);

    PrefetchOutcome pref0 = engine.execute_pref(0xE0000000u, Privilege::User, 0, burst.data());
    CHECK(pref0.ok);
    CHECK_EQ(pref0.queue_index, 0);
    CHECK_EQ(pref0.physical_target, 0x20000000u);
    CHECK_EQ(pref0.bytes, STORE_QUEUE_BURST_BYTES);
    CHECK(std::memcmp(memory.data(), burst.data(), burst.size()) == 0);

    PrefetchOutcome pref1 = engine.execute_pref(0xE1000000u, Privilege::User, 0, burst.data());
    CHECK(pref1.ok);
    CHECK_EQ(pref1.queue_index, 1);
    CHECK_EQ(pref1.physical_target, 0x20000000u);

    engine.add_protected_physical_range(0x20000000u, 0x20000020u);
    PrefetchOutcome protected_pref =
        engine.execute_pref(0xE0000000u, Privilege::User, 0, burst.data());
    CHECK(!protected_pref.ok);
    CHECK_EQ(protected_pref.fault.code, FaultCode::StoreQueueProtectionViolation);
    CHECK_EQ(protected_pref.fault.physical_address, 0x20000000u);

    engine.clear_protected_physical_ranges();
    engine.clear_store_queues();
    const u8 queue_payload[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    WriteOutcome queue_fill = engine.write(0xE0000000u, queue_payload, sizeof(queue_payload),
                                            Privilege::User, 0);
    CHECK(queue_fill.ok);
    CHECK(engine.queue_dirty(0));

    PrefetchOutcome queue_pref = engine.execute_pref(0xE0000000u, Privilege::User, 0, nullptr);
    CHECK(queue_pref.ok);
    CHECK_EQ(queue_pref.physical_target, 0x20000000u);
    CHECK(std::memcmp(memory.data(), queue_payload, sizeof(queue_payload)) == 0);
    CHECK(!engine.queue_dirty(0));
}

void test_pref_at_one_uses_utlb_write_permission() {
    FlatPhysicalMemory memory(0x00000000u, 4u * 1024u * 1024u);
    MmuEngine engine(&memory);
    engine.set_at(true);
    engine.set_asid(TEST_ASID);
    add_utlb_mapping(engine, STORE_QUEUE_BASE, 0x00080000u, PageSizeCode::FourKiloByte, 3);

    std::array<u8, STORE_QUEUE_BURST_BYTES> burst{};
    fill_burst(burst, 0x80);

    PrefetchOutcome success =
        engine.execute_pref(STORE_QUEUE_BASE, Privilege::User, TEST_ASID, burst.data());
    CHECK(success.ok);
    CHECK_EQ(success.physical_target, 0x00080000u);
    CHECK(std::memcmp(memory.data() + 0x00080000u, burst.data(), burst.size()) == 0);

    MmuEngine read_only_engine(&memory);
    read_only_engine.set_at(true);
    add_utlb_mapping(read_only_engine, STORE_QUEUE_BASE, 0x00090000u,
                     PageSizeCode::FourKiloByte, 1);
    PrefetchOutcome read_only =
        read_only_engine.execute_pref(STORE_QUEUE_BASE, Privilege::User, TEST_ASID, burst.data());
    CHECK(!read_only.ok);
    CHECK_EQ(read_only.fault.code, FaultCode::PermissionDenied);
    CHECK_EQ(memory.data()[0x00090000u], 0);

    MmuEngine dirty_engine(&memory);
    dirty_engine.set_at(true);
    add_utlb_mapping(dirty_engine, STORE_QUEUE_BASE, 0x000A0000u,
                     PageSizeCode::FourKiloByte, 3, false, false);
    PrefetchOutcome dirty =
        dirty_engine.execute_pref(STORE_QUEUE_BASE, Privilege::User, TEST_ASID, burst.data());
    CHECK(!dirty.ok);
    CHECK_EQ(dirty.fault.code, FaultCode::InitialWriteFault);
    CHECK_EQ(memory.data()[0x000A0000u], 0);
}

void test_cross_page_split_and_rollback() {
    FlatPhysicalMemory memory(0x00000000u, 4u * 1024u * 1024u);
    MmuEngine success_engine(&memory);
    success_engine.set_at(true);

    constexpr u32 crossing_va = 0x00010FFCu;
    add_utlb_mapping(success_engine, 0x00010000u, 0x00100000u, PageSizeCode::FourKiloByte, 3,
                     false, true, 0x44);
    add_utlb_mapping(success_engine, 0x00011000u, 0x00110000u, PageSizeCode::FourKiloByte, 3,
                     false, true, 0x44);

    const u8 payload[8] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11};
    WriteOutcome cross_write =
        success_engine.write(crossing_va, payload, sizeof(payload), Privilege::User, 0x44);
    CHECK(cross_write.ok);
    for (std::size_t index = 0; index < 4; ++index) {
        CHECK_EQ(memory.data()[0x00100FFCu + index], payload[index]);
        CHECK_EQ(memory.data()[0x00110000u + index], payload[4 + index]);
    }

    FlatPhysicalMemory denied_memory(0x00000000u, 4u * 1024u * 1024u);
    for (std::size_t index = 0; index < 4; ++index) {
        denied_memory.data()[0x00100FFCu + index] = 0x11;
        denied_memory.data()[0x00110000u + index] = 0x22;
    }

    MmuEngine denied_engine(&denied_memory);
    denied_engine.set_at(true);
    add_utlb_mapping(denied_engine, 0x00010000u, 0x00100000u, PageSizeCode::FourKiloByte, 3,
                     false, true, 0x44);
    add_utlb_mapping(denied_engine, 0x00011000u, 0x00110000u, PageSizeCode::FourKiloByte, 1,
                     false, true, 0x44);

    WriteOutcome denied_cross =
        denied_engine.write(crossing_va, payload, sizeof(payload), Privilege::User, 0x44);
    CHECK(!denied_cross.ok);
    CHECK_EQ(denied_cross.fault.code, FaultCode::PermissionDenied);
    for (std::size_t index = 0; index < 4; ++index) {
        CHECK_EQ(denied_memory.data()[0x00100FFCu + index], 0x11);
        CHECK_EQ(denied_memory.data()[0x00110000u + index], 0x22);
    }

    FailSecondWriteMemory rollback_memory(0x00000000u, 4u * 1024u * 1024u, 0x00110000u);
    for (std::size_t index = 0; index < 4; ++index) {
        rollback_memory.data()[0x00100FFCu + index] = 0x33;
        rollback_memory.data()[0x00110000u + index] = 0x44;
    }

    MmuEngine rollback_engine(&rollback_memory);
    rollback_engine.set_at(true);
    add_utlb_mapping(rollback_engine, 0x00010000u, 0x00100000u, PageSizeCode::FourKiloByte, 3,
                     false, true, 0x44);
    add_utlb_mapping(rollback_engine, 0x00011000u, 0x00110000u, PageSizeCode::FourKiloByte, 3,
                     false, true, 0x44);

    WriteOutcome rollback_write =
        rollback_engine.write(crossing_va, payload, sizeof(payload), Privilege::User, 0x44);
    CHECK(!rollback_write.ok);
    CHECK_EQ(rollback_write.fault.code, FaultCode::TransactionRolledBack);
    for (std::size_t index = 0; index < 4; ++index) {
        CHECK_EQ(rollback_memory.data()[0x00100FFCu + index], 0x33);
        CHECK_EQ(rollback_memory.data()[0x00110000u + index], 0x44);
    }
}

void test_itlb_fetch_and_ti_invalidation() {
    FlatPhysicalMemory memory(0x00000000u, 1024u * 1024u);
    memory.data()[0x00050000u] = 0x01;
    memory.data()[0x00050001u] = 0x20;

    MmuEngine engine(&memory);
    engine.set_at(true);
    add_itlb_mapping(engine, 0x00006000u, 0x00050000u, PageSizeCode::FourKiloByte, 3);

    ReadOutcome fetch = engine.fetch(0x00006000u, 2, Privilege::User, TEST_ASID);
    CHECK(fetch.ok);
    CHECK_EQ(fetch.data.size(), 2u);
    CHECK_EQ(fetch.data[0], 0x01);
    CHECK_EQ(fetch.data[1], 0x20);

    add_utlb_mapping(engine, 0x0000A000u, 0x000A0000u, PageSizeCode::FourKiloByte, 3);
    add_itlb_mapping(engine, 0x0000B000u, 0x000B0000u, PageSizeCode::FourKiloByte, 3);

    engine.write_mmucr(MMUCR_AT | MMUCR_TI | MMUCR_SQMD);
    CHECK_EQ(engine.mmucr(), MMUCR_AT | MMUCR_SQMD);
    CHECK(engine.at_enabled());
    CHECK(engine.sqmd_enabled());

    Translation utlb_after_ti =
        engine.translate_data(0x0000A000u, Privilege::User, TEST_ASID);
    CHECK(!utlb_after_ti.ok);
    CHECK_EQ(utlb_after_ti.fault.code, FaultCode::TlbMiss);

    Translation itlb_after_ti =
        engine.translate_instruction(0x0000B000u, Privilege::User, TEST_ASID);
    CHECK(!itlb_after_ti.ok);
    CHECK_EQ(itlb_after_ti.fault.code, FaultCode::TlbMiss);

    CHECK_EQ(std::string(fault_code_name(FaultCode::TlbMultiHit)), "TLB_MULTI_HIT");
    CHECK_EQ(std::string(fault_code_name(FaultCode::InitialWriteFault)), "INITIAL_PAGE_WRITE");

    MmuEngine mode_engine;
    CHECK_EQ(mode_engine.current_privilege(), Privilege::User);
    mode_engine.write_status_register(SR_MD);
    CHECK(mode_engine.supervisor_mode());
    CHECK_EQ(mode_engine.current_privilege(), Privilege::Supervisor);
    mode_engine.set_supervisor_mode(false);
    CHECK(!mode_engine.supervisor_mode());
    CHECK_EQ(mode_engine.current_privilege(), Privilege::User);

    Translation direct_kernel =
        mode_engine.translate_data(KERNEL_ADDRESS_BASE, Privilege::User, 0);
    CHECK(!direct_kernel.ok);
    CHECK_EQ(direct_kernel.fault.code, FaultCode::KernelAddressViolation);

    Translation direct_low = mode_engine.translate_data(0x00001000u, Privilege::User, 0);
    CHECK(direct_low.ok);
    CHECK_EQ(direct_low.physical_address, 0x00001000u);
}

} // namespace

int main() {
    test_four_page_sizes();
    test_asid_shared_and_single_virtual();
    test_multi_hit_in_utlb_and_itlb();
    test_privilege_boundary_permissions_and_dirty();
    test_sqmd_privilege_isolation();
    test_pref_at_zero_uses_qacr_and_protection();
    test_pref_at_one_uses_utlb_write_permission();
    test_cross_page_split_and_rollback();
    test_itlb_fetch_and_ti_invalidation();

    std::printf("All SH-4A MMU/SQ tests passed: %d assertions\n", g_check_count);
    return 0;
}
