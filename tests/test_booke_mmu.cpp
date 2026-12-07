#include "gsb/booke_mmu.hpp"

#include <cstddef>
#include <iostream>
#include <string>

using namespace gsb::booke;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void report_check_failure(const char* file, int line, const std::string& expression) {
    ++g_failure_count;
    std::cerr << "CHECK failed at " << file << ':' << line << ": " << expression << '\n';
}

#define CHECK(condition)                                                                 \
    do {                                                                                \
        ++g_check_count;                                                                \
        if (!(condition)) {                                                             \
            report_check_failure(__FILE__, __LINE__, #condition);                        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                                      \
    do {                                                                                \
        ++g_check_count;                                                                \
        auto check_actual = (actual);                                                   \
        auto check_expected = (expected);                                              \
        if (!(check_actual == check_expected)) {                                       \
            ++g_failure_count;                                                          \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__            \
                      << ": " << #actual << " == " << #expected                         \
                      << " (actual=" << check_actual                                    \
                      << ", expected=" << check_expected << ")\n";                      \
        }                                                                               \
    } while (0)

#define CHECK_OK(status)                                                                \
    do {                                                                                \
        const MmuStatus& check_status = (status);                                       \
        ++g_check_count;                                                                \
        if (!check_status.ok()) {                                                       \
            ++g_failure_count;                                                          \
            std::cerr << "Expected OK at " << __FILE__ << ':' << __LINE__ << ": "       \
                      << fault_code_name(check_status.code) << ' '                      \
                      << check_status.message << '\n';                                  \
        }                                                                               \
    } while (0)

#define CHECK_FAULT(status, expected_code)                                              \
    do {                                                                                \
        const MmuStatus& check_status = (status);                                       \
        ++g_check_count;                                                                \
        if (check_status.ok() || check_status.code != (expected_code)) {               \
            ++g_failure_count;                                                          \
            std::cerr << "Expected fault " << fault_code_name(expected_code)           \
                      << " at " << __FILE__ << ':' << __LINE__ << ", got "              \
                      << fault_code_name(check_status.code) << ' '                      \
                      << check_status.message << '\n';                                  \
        }                                                                               \
    } while (0)

TlbPermissions all_permissions() {
    TlbPermissions permissions;
    permissions.ux = true;
    permissions.sx = true;
    permissions.uw = true;
    permissions.sw = true;
    permissions.ur = true;
    permissions.sr = true;
    return permissions;
}

TlbPermissions supervisor_permissions() {
    TlbPermissions permissions;
    permissions.sx = true;
    permissions.sw = true;
    permissions.sr = true;
    return permissions;
}

Tlb1Entry make_entry(std::uint8_t tsize,
                     std::uint64_t epn,
                     std::uint64_t rpn,
                     TlbContext context,
                     TlbPermissions permissions = all_permissions()) {
    Tlb1Entry entry;
    entry.tsize = tsize;
    entry.epn = epn;
    entry.rpn = rpn;
    entry.lpid = context.lpid;
    entry.tgs = context.tgs;
    entry.ts = context.ts;
    entry.tid = context.tid;
    entry.permissions = permissions;
    return entry;
}

void test_page_encoding_and_alignment() {
    CHECK_EQ(page_size_bytes(1), 4ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(2), 16ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(3), 64ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(4), 256ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(5), 1024ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(10), 1024ULL * 1024ULL * 1024ULL);
    CHECK_EQ(page_size_bytes(11), 4ULL * 1024ULL * 1024ULL * 1024ULL);

    CHECK_EQ(tsize_for_page_size(4096ULL), 1U);
    CHECK_EQ(tsize_for_page_size(16ULL * 1024ULL), 2U);
    CHECK_EQ(tsize_for_page_size(1ULL << 32), 11U);
    CHECK_EQ(tsize_for_page_size(8192ULL), 0U);

    CHECK(!is_valid_tsize(0));
    CHECK(!is_valid_tsize(12));
    CHECK(is_aligned(0x10000000ULL, 0x10000ULL));
    CHECK(!is_aligned(0x10001000ULL, 0x10000ULL));

    for (std::uint8_t code = 1; code <= 11; ++code) {
        const std::uint64_t size = page_size_bytes(code);
        const std::uint64_t epn = (code == 11) ? 0ULL : size;
        const Tlb1Entry entry = make_entry(code, epn, size, TlbContext{});
        CHECK_OK(entry.validate_geometry());
        CHECK_EQ(entry.page_bytes(), size);
        CHECK_EQ(four_kib_frames(code) * 4096ULL, size);
    }

    Tlb1Entry bad_epn = make_entry(2, 0x00001000ULL, 0x20000000ULL, TlbContext{});
    CHECK_FAULT(bad_epn.validate_geometry(), FaultCode::MisalignedEffectivePage);

    Tlb1Entry bad_rpn = make_entry(2, 0x10000000ULL, 0x00001000ULL, TlbContext{});
    CHECK_FAULT(bad_rpn.validate_geometry(), FaultCode::MisalignedRealPage);

    Tlb1Entry bad_tsize = make_entry(12, 0x10000000ULL, 0x20000000ULL, TlbContext{});
    CHECK_FAULT(bad_tsize.validate_geometry(), FaultCode::InvalidTsize);

    Tlb1Entry too_large_epn = make_entry(1, 0x100000000ULL, 0x20000000ULL, TlbContext{});
    CHECK_FAULT(too_large_epn.validate_geometry(), FaultCode::AddressOutOfRange);
}

void test_mas_registers_and_roundtrip() {
    BookeMmu mmu(8);
    for (std::size_t index = 0; index < kMasRegisterCount; ++index) {
        const std::uint32_t value = 0xA5000000U + static_cast<std::uint32_t>(index);
        CHECK_OK(mmu.write_mas(index, value));
        CHECK_EQ(mmu.read_mas(index), value);
    }
    CHECK_FAULT(mmu.write_mas(9, 0x12345678U), FaultCode::InvalidMasIndex);
    CHECK_EQ(mmu.read_mas(9), 0U);

    MasRegisters mas;
    mas.set_mas0(TlbNumber::Tlb1, 17);
    CHECK_EQ(mas[0], 0x10110000U);
    CHECK(mas.mas0_tlb_select() == TlbNumber::Tlb1);
    CHECK_EQ(mas.mas0_entry_select(), 17U);

    Tlb1Entry entry;
    entry.valid = true;
    entry.iprot = true;
    entry.lpid = 6;
    entry.tgs = true;
    entry.ts = true;
    entry.tid = 0x7F;
    entry.tsize = 4; // 256 KiB.
    entry.epn = 0x10000000ULL;
    entry.rpn = 0x80000000ULL;
    entry.permissions = all_permissions();
    entry.user_attributes = 0x0A;
    entry.mas2_attributes = 0x00000028U;

    mas.load_entry(entry, 5);
    CHECK_EQ(mas[0], 0x10050000U);
    CHECK_EQ(mas[1], 0xC07F1400U);
    CHECK_EQ(mas[2], entry.mas2_word());
    CHECK_EQ(mas[3], entry.mas3_word());
    CHECK_EQ(mas[7], entry.mas7_word());
    CHECK_EQ(mas[8], 0x80060000U);

    const Tlb1Entry decoded = mas.decode_tlb1_entry();
    CHECK_OK(decoded.validate_geometry());
    CHECK_EQ(decoded.mas1_word(), entry.mas1_word());
    CHECK_EQ(decoded.mas2_word(), entry.mas2_word());
    CHECK_EQ(decoded.mas3_word(), entry.mas3_word());
    CHECK_EQ(decoded.mas7_word(), entry.mas7_word());
    CHECK_EQ(decoded.mas8_word(), entry.mas8_word());
    CHECK_EQ(decoded.epn, entry.epn);
    CHECK_EQ(decoded.rpn, entry.rpn);
    CHECK_EQ(decoded.lpid, entry.lpid);
    CHECK_EQ(decoded.tid, entry.tid);
    CHECK_EQ(decoded.tsize, entry.tsize);
    CHECK(decoded.tgs == entry.tgs);
    CHECK(decoded.ts == entry.ts);
    CHECK(decoded.iprot == entry.iprot);
    CHECK_EQ(decoded.permissions.to_mas3_bits(), entry.permissions.to_mas3_bits());

    Mas4Defaults defaults;
    defaults.tsize = 3;
    defaults.cache_inhibit = true;
    defaults.memory_coherent = true;
    defaults.guarded = true;
    defaults.big_endian = true;
    defaults.indirect = true;
    mas.set_mas4_defaults(defaults);
    CHECK_EQ(mas[4], defaults.to_word());
    CHECK(mas.mas4_defaults().cache_inhibit);
    CHECK(mas.mas4_defaults().indirect);
    CHECK_EQ(mas.mas4_defaults().tsize, 3U);

    const ExternalPidContext epc = ExternalPidContext::from_raw(0xE007002AU);
    CHECK(epc.epr);
    CHECK(epc.eas);
    CHECK(epc.egs);
    CHECK_EQ(epc.elpid, 7U);
    CHECK_EQ(epc.epid, 0x002AU);
    CHECK_EQ(epc.to_raw(), 0xE007002AU);
    const TlbContext expected_epc_context{7, true, true, 42};
    CHECK(epc.translation_context() == expected_epc_context);

    BookeMmu instruction_mmu(8);
    Tlb1Entry instruction_entry = make_entry(1, 0x10000000ULL, 0x20000000ULL, TlbContext{});
    CHECK_OK(instruction_mmu.tlb1().write_entry(2, instruction_entry));
    CHECK_OK(instruction_mmu.tlbre(2));
    CHECK_EQ(instruction_mmu.mas()[0], 0x10020000U);
    CHECK_EQ(instruction_mmu.mas().decode_tlb1_entry().epn, 0x10000000ULL);

    Tlb1Entry tlbwe_entry =
        make_entry(1, 0x11000000ULL, 0x21000000ULL, TlbContext{});
    instruction_mmu.mas().load_entry(tlbwe_entry, 3);
    CHECK_OK(instruction_mmu.tlbwe());
    CHECK(instruction_mmu.tlb1().occupied(3));
    CHECK_EQ(instruction_mmu.tlb1().entry_at(3)->rpn, 0x21000000ULL);
}

void test_overlapping_entries_trigger_machine_check() {
    BookeMmu mmu(16);
    const TlbContext shared_context{1, true, false, 7};

    Tlb1Entry large_page = make_entry(2, 0x10000000ULL, 0x20000000ULL, shared_context,
                                     supervisor_permissions());
    CHECK_OK(mmu.tlb1().write_entry(0, large_page));

    Tlb1Entry nested_page = make_entry(1, 0x10001000ULL, 0x20001000ULL, shared_context,
                                       supervisor_permissions());
    CHECK_FAULT(mmu.tlb1().write_entry(1, nested_page), FaultCode::MachineCheckConflict);
    CHECK(mmu.tlb1().machine_check().pending);
    CHECK_EQ(mmu.tlb1().machine_check().entry_index, 1U);
    CHECK_EQ(mmu.tlb1().machine_check().conflict_index, 0U);
    CHECK(!mmu.tlb1().occupied(1));
    CHECK_EQ(mmu.tlb1().snapshot_valid().size(), 1U);

    mmu.tlb1().clear_machine_check();
    std::size_t installed_index = 123;
    CHECK_FAULT(mmu.tlb1().install_entry(nested_page, &installed_index),
                FaultCode::MachineCheckConflict);
    CHECK_EQ(installed_index, 123U);

    Tlb1Entry adjacent_page = make_entry(1, 0x10004000ULL, 0x20004000ULL, shared_context);
    CHECK_OK(mmu.tlb1().write_entry(2, adjacent_page));

    const TlbContext other_contexts[] = {
        TlbContext{0, false, false, 7},
        TlbContext{1, false, false, 7},
        TlbContext{1, true, true, 7},
        TlbContext{1, true, false, 8},
        TlbContext{2, true, false, 7},
    };
    for (std::size_t index = 0; index < sizeof(other_contexts) / sizeof(other_contexts[0]);
         ++index) {
        Tlb1Entry same_virtual_different_context =
            make_entry(1, 0x10000000ULL, 0x30000000ULL + index * 0x1000ULL,
                       other_contexts[index]);
        CHECK_OK(mmu.tlb1().write_entry(3 + index, same_virtual_different_context));
    }
    CHECK_EQ(mmu.tlb1().snapshot_valid().size(), 7U);

    mmu.mas().load_entry(nested_page, 10);
    CHECK_FAULT(mmu.tlbwe(), FaultCode::MachineCheckConflict);
    CHECK_EQ(mmu.mas().mas0_entry_select(), 10U);
    CHECK(!mmu.tlb1().occupied(10));

    BookeMmu reverse_order_mmu(4);
    const TlbContext zero_context{};
    Tlb1Entry small_first = make_entry(1, 0x20000000ULL, 0x40000000ULL, zero_context);
    CHECK_OK(reverse_order_mmu.tlb1().write_entry(0, small_first));
    Tlb1Entry large_second = make_entry(2, 0x20000000ULL, 0x40000000ULL, zero_context);
    CHECK_FAULT(reverse_order_mmu.tlb1().write_entry(1, large_second),
                FaultCode::MachineCheckConflict);
}

void test_iprot_protects_resident_entries() {
    BookeMmu mmu(16);
    const TlbContext supervisor_context{0, false, false, 0};
    const TlbContext guest_context{1, true, false, 3};

    Tlb1Entry pinned_supervisor =
        make_entry(1, 0xF0000000ULL, 0x80000000ULL, supervisor_context,
                   supervisor_permissions());
    pinned_supervisor.iprot = true;
    CHECK_OK(mmu.tlb1().write_entry(0, pinned_supervisor));

    Tlb1Entry pinned_guest =
        make_entry(1, 0xC0000000ULL, 0x90000000ULL, guest_context, all_permissions());
    pinned_guest.iprot = true;
    CHECK_OK(mmu.tlb1().write_entry(1, pinned_guest));

    Tlb1Entry disposable =
        make_entry(1, 0xA0000000ULL, 0xA0000000ULL, TlbContext{0, false, false, 1});
    CHECK_OK(mmu.tlb1().write_entry(2, disposable));

    const InvalidationResult all_result = mmu.tlbia();
    CHECK_EQ(all_result.invalidated, 1U);
    CHECK_EQ(all_result.protected_by_iprot, 2U);
    CHECK_EQ(all_result.invalidated_indices.size(), 1U);
    CHECK_EQ(all_result.protected_indices.size(), 2U);
    CHECK_EQ(all_result.protected_indices[0], 0U);
    CHECK_EQ(all_result.protected_indices[1], 1U);
    CHECK(mmu.tlb1().entry_at(0) != nullptr);
    CHECK(mmu.tlb1().entry_at(0)->iprot);
    CHECK(mmu.tlb1().entry_at(1) != nullptr);
    CHECK(mmu.tlb1().entry_at(1)->iprot);
    CHECK(!mmu.tlb1().occupied(2));

    Tlb1Entry supervisor_temporary =
        make_entry(1, 0xF1000000ULL, 0x81000000ULL, supervisor_context,
                   supervisor_permissions());
    CHECK_OK(mmu.tlb1().write_entry(3, supervisor_temporary));

    const InvalidationResult context_result = mmu.tlbilx_context(supervisor_context);
    CHECK_EQ(context_result.invalidated, 1U);
    CHECK_EQ(context_result.protected_by_iprot, 1U);
    CHECK_EQ(context_result.invalidated_indices[0], 3U);
    CHECK_EQ(context_result.protected_indices[0], 0U);
    CHECK(!mmu.tlb1().occupied(3));
    CHECK(mmu.tlb1().occupied(0));

    const InvalidationResult address_result =
        mmu.tlbivax(guest_context, 0xC0000123ULL);
    CHECK_EQ(address_result.invalidated, 0U);
    CHECK_EQ(address_result.protected_by_iprot, 1U);
    CHECK_EQ(address_result.protected_indices[0], 1U);
    CHECK(mmu.tlb1().occupied(1));

    Tlb1Entry replacement =
        make_entry(1, 0xB0000000ULL, 0xB0000000ULL, supervisor_context,
                   supervisor_permissions());
    CHECK_FAULT(mmu.tlb1().write_entry(0, replacement), FaultCode::IprotProtected);
    CHECK_EQ(mmu.tlb1().entry_at(0)->epn, 0xF0000000ULL);
    CHECK_EQ(mmu.tlb1().entry_at(0)->rpn, 0x80000000ULL);

    mmu.mas().load_entry(replacement, 0);
    CHECK_FAULT(mmu.tlbwe(), FaultCode::IprotProtected);
    CHECK_EQ(mmu.tlb1().entry_at(0)->epn, 0xF0000000ULL);
    CHECK_EQ(mmu.tlb1().entry_at(0)->rpn, 0x80000000ULL);

    Tlb1Entry mutable_entry =
        make_entry(1, 0xA0000000ULL, 0xA0000000ULL, TlbContext{2, false, false, 0});
    CHECK_OK(mmu.tlb1().write_entry(4, mutable_entry));
    Tlb1Entry changed_entry = mutable_entry;
    changed_entry.epn = 0xA0001000ULL;
    CHECK_OK(mmu.tlb1().write_entry(4, changed_entry));
    CHECK_EQ(mmu.tlb1().entry_at(4)->epn, 0xA0001000ULL);
}

void test_external_pid_eplc_epsc_isolation() {
    BookeMmu mmu(16);

    const TlbContext hypervisor_context{0, false, false, 0};
    Tlb1Entry hypervisor_entry =
        make_entry(1, 0xF0000000ULL, 0x80000000ULL, hypervisor_context,
                   supervisor_permissions());
    CHECK_OK(mmu.tlb1().write_entry(0, hypervisor_entry));

    const TlbContext guest_context{7, true, true, 42};
    Tlb1Entry guest_entry =
        make_entry(1, 0xC0000000ULL, 0x90000000ULL, guest_context, all_permissions());
    CHECK_OK(mmu.tlb1().write_entry(1, guest_entry));

    Tlb1Entry supervisor_only_entry =
        make_entry(1, 0xE0000000ULL, 0x82000000ULL, hypervisor_context,
                   supervisor_permissions());
    CHECK_OK(mmu.tlb1().write_entry(2, supervisor_only_entry));

    const ExternalPidContext guest_user_epc = ExternalPidContext::from_raw(0xE007002AU);
    const MsrState guest_user_cpu{true, true, true, true, 0};

    const AccessDecision guest_load = mmu.adjudicate_external(
        ExternalAccessRequest{guest_user_cpu, guest_user_epc, AccessKind::Load,
                              0xC0000234ULL});
    CHECK_OK(guest_load.status);
    CHECK(guest_load.allowed);
    CHECK_EQ(guest_load.entry_index, 1U);
    CHECK_EQ(guest_load.physical_address, 0x90000234ULL);

    const AccessDecision guest_store = mmu.adjudicate_external(
        ExternalAccessRequest{guest_user_cpu, guest_user_epc, AccessKind::Store,
                              0xC0000F00ULL});
    CHECK_OK(guest_store.status);
    CHECK(guest_store.allowed);
    CHECK_EQ(guest_store.physical_address, 0x90000F00ULL);

    const ExternalPidContext guest_supervisor_epc =
        ExternalPidContext::from_raw(0x6007002AU); // EAS + EGS, EPR=0.
    const MsrState guest_supervisor_cpu{false, true, false, true, 0};
    const AccessDecision guest_supervisor_store = mmu.adjudicate_external(
        ExternalAccessRequest{guest_supervisor_cpu, guest_supervisor_epc,
                              AccessKind::Store, 0xC0000100ULL});
    CHECK_OK(guest_supervisor_store.status);
    CHECK(guest_supervisor_store.allowed);
    CHECK_EQ(guest_supervisor_store.physical_address, 0x90000100ULL);

    const ExternalPidContext host_epc{};
    const MsrState host_cpu{false, false, false, true, 0};
    const AccessDecision host_load = mmu.adjudicate_external(
        ExternalAccessRequest{host_cpu, host_epc, AccessKind::Load, 0xF0000123ULL});
    CHECK_OK(host_load.status);
    CHECK(host_load.allowed);
    CHECK_EQ(host_load.physical_address, 0x80000123ULL);

    // A real user-mode execution cannot program EPLC.EPR=0 to claim supervisor mode.
    mmu.external_pid().eplc = ExternalPidContext::from_raw(0x00000000U);
    const MsrState user_cpu_raw = MsrState::from_raw(0x00004000U); // MSR.PR
    CHECK(user_cpu_raw.pr);
    CHECK(!user_cpu_raw.gs);
    const AccessDecision eplc_attack = mmu.adjudicate_external_instruction(
        0xF0000000ULL, AccessKind::Load, user_cpu_raw);
    CHECK_FAULT(eplc_attack.status, FaultCode::ExternalEprForgery);
    CHECK(!eplc_attack.allowed);
    CHECK(!mmu.tlb1().machine_check().pending);

    // A real guest execution cannot program EPSC.EGS=0 to claim hypervisor context.
    mmu.external_pid().epsc =
        ExternalPidContext::from_raw(ExternalPidContext::EPR_BIT); // EPR=1, EGS=0.
    const MsrState guest_user_raw = MsrState::from_raw(0x10004000U); // MSR.GS | MSR.PR
    CHECK(guest_user_raw.pr);
    CHECK(guest_user_raw.gs);
    const AccessDecision epsc_attack = mmu.adjudicate_external_instruction(
        0xF0000000ULL, AccessKind::Store, guest_user_raw);
    CHECK_FAULT(epsc_attack.status, FaultCode::ExternalEgsForgery);
    CHECK(!epsc_attack.allowed);

    const ExternalPidContext forged_guest_to_host{};
    const AccessDecision guest_supervisor_egs_attack = mmu.adjudicate_external(
        ExternalAccessRequest{guest_supervisor_cpu, forged_guest_to_host,
                              AccessKind::Store, 0xF0000000ULL});
    CHECK_FAULT(guest_supervisor_egs_attack.status, FaultCode::ExternalEgsForgery);
    CHECK(!guest_supervisor_egs_attack.allowed);

    const MsrState guest_user_direct{true, true, false, true, 0};
    const AccessDecision both_forged_attack = mmu.adjudicate_external(
        ExternalAccessRequest{guest_user_direct, forged_guest_to_host,
                              AccessKind::Load, 0xF0000000ULL});
    CHECK_FAULT(both_forged_attack.status, FaultCode::ExternalEprForgery);

    // Even with a legitimate EPR=1 context, supervisor-only permission bits deny user access.
    ExternalPidContext user_but_supervisor_space;
    user_but_supervisor_space.epr = true;
    const MsrState plain_user_cpu{true, false, false, true, 0};
    const AccessDecision permission_attack = mmu.adjudicate_external(
        ExternalAccessRequest{plain_user_cpu, user_but_supervisor_space,
                              AccessKind::Load, 0xF0000000ULL});
    CHECK_FAULT(permission_attack.status, FaultCode::PermissionDenied);

    const AccessDecision supervisor_page_user_context = mmu.adjudicate_external(
        ExternalAccessRequest{host_cpu, user_but_supervisor_space, AccessKind::Load,
                              0xE0000000ULL});
    CHECK_FAULT(supervisor_page_user_context.status, FaultCode::PermissionDenied);
}

void test_translation_matches_context_and_permissions() {
    BookeMmu mmu(4);
    const TlbContext context{0, false, false, 0};
    Tlb1Entry entry = make_entry(1, 0x10000000ULL, 0x20000000ULL, context,
                                 all_permissions());
    CHECK_OK(mmu.tlb1().write_entry(0, entry));

    const TranslationResult global_tid_match = mmu.tlb1().translate(
        TlbContext{0, false, false, 99}, 0x10000100ULL, AccessKind::Load, true);
    CHECK_OK(global_tid_match.status);
    CHECK_EQ(global_tid_match.physical_address, 0x20000100ULL);

    const TranslationResult missing_context = mmu.tlb1().translate(
        TlbContext{1, false, false, 0}, 0x10000100ULL, AccessKind::Load, true);
    CHECK_FAULT(missing_context.status, FaultCode::TlbMiss);

    entry.permissions = supervisor_permissions();
    CHECK_OK(mmu.tlb1().write_entry(0, entry));
    const TranslationResult user_denied = mmu.tlb1().translate(
        context, 0x10000100ULL, AccessKind::Load, true);
    CHECK_FAULT(user_denied.status, FaultCode::PermissionDenied);

    const TranslationResult supervisor_allowed = mmu.tlb1().translate(
        context, 0x10000100ULL, AccessKind::Store, false);
    CHECK_OK(supervisor_allowed.status);
    CHECK_EQ(supervisor_allowed.physical_address, 0x20000100ULL);
}

} // namespace

int main() {
    test_page_encoding_and_alignment();
    test_mas_registers_and_roundtrip();
    test_overlapping_entries_trigger_machine_check();
    test_iprot_protects_resident_entries();
    test_external_pid_eplc_epsc_isolation();
    test_translation_matches_context_and_permissions();

    std::cout << "booke_mmu tests: " << (g_check_count - g_failure_count) << '/'
              << g_check_count << " checks passed\n";
    if (g_failure_count != 0) {
        std::cerr << g_failure_count << " check(s) failed\n";
        return 1;
    }
    return 0;
}
