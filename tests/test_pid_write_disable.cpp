#include "parisc20/protection.hpp"
#include "test_framework.hpp"

using namespace parisc20;

namespace {

TlbEntry make_entry(std::uint32_t aid, std::uint8_t type = 3) {
    TlbEntry entry;
    entry.space_id = 0x2000u;
    entry.page_base = 0x0;
    entry.page_size = 4096;
    entry.aid = aid;
    entry.rights = AccessRights{type, 0, 3}; // rwx within PL0..PL3
    return entry;
}

GlobalVirtualAddress gva() {
    return GlobalVirtualAddress{0x2000u, 0x100ull};
}

} // namespace

TEST_CASE(pid_write_disable_overrides_ar_write_permission) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u));
    mmu.set_pid(1, PidSlot{0x42u, true});

    // AR type 3 grants write, but the matched PID slot forbids it.
    const AccessResult write =
        mmu.check(gva(), AccessType::Write, PrivilegeLevel::User);
    CHECK_EQ(write.trap, TrapCode::WriteDisabled);
    CHECK_EQ(write.matched_pid, 1);

    // Reads and executes on the same slot remain allowed.
    const AccessResult read =
        mmu.check(gva(), AccessType::Read, PrivilegeLevel::User);
    CHECK(read.allowed());
    CHECK_EQ(read.matched_pid, 1);

    const AccessResult exec =
        mmu.check(gva(), AccessType::Execute, PrivilegeLevel::User);
    CHECK(exec.allowed());
}

TEST_CASE(pid_clear_write_disable_allows_write) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u));
    mmu.set_pid(2, PidSlot{0x42u, false});

    const AccessResult write =
        mmu.check(gva(), AccessType::Write, PrivilegeLevel::User);
    CHECK(write.allowed());
    CHECK_EQ(write.matched_pid, 2);
}

TEST_CASE(pid_aid_mismatch_denies_all_access) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u));
    mmu.set_pid(1, PidSlot{0x99u, false});

    CHECK_EQ(mmu.check(gva(), AccessType::Read, PrivilegeLevel::User).trap,
             TrapCode::AidMismatch);
    CHECK_EQ(mmu.check(gva(), AccessType::Write, PrivilegeLevel::User).trap,
             TrapCode::AidMismatch);
    CHECK_EQ(mmu.check(gva(), AccessType::Execute, PrivilegeLevel::User)
                 .trap,
             TrapCode::AidMismatch);
}

TEST_CASE(pid_public_aid_zero_bypasses_pid_array) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0u));
    // No PID slots configured at all, yet the public page is reachable.
    const AccessResult write =
        mmu.check(gva(), AccessType::Write, PrivilegeLevel::User);
    CHECK(write.allowed());
    CHECK_EQ(write.matched_pid, 0);
}

TEST_CASE(pid_zero_aid_slot_does_not_match) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u));
    mmu.set_pid(1, PidSlot{0u, false});
    mmu.set_pid(2, PidSlot{0x42u, false});

    const AccessResult result =
        mmu.check(gva(), AccessType::Read, PrivilegeLevel::User);
    CHECK(result.allowed());
    CHECK_EQ(result.matched_pid, 2);
}

TEST_CASE(pid_first_matching_slot_wins) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u));
    mmu.set_pid(1, PidSlot{0x42u, true});  // first match, write disabled
    mmu.set_pid(3, PidSlot{0x42u, false}); // later match, never reached

    const AccessResult write =
        mmu.check(gva(), AccessType::Write, PrivilegeLevel::User);
    CHECK_EQ(write.trap, TrapCode::WriteDisabled);
    CHECK_EQ(write.matched_pid, 1);
}

TEST_CASE(pid_checks_skipped_when_psw_p_clear) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_entry(0x42u));
    // Even with no matching PID slot and a write-disable slot present, the
    // disabled protection-identifier checks let the write through.
    mmu.set_pid(1, PidSlot{0x42u, true});

    const AccessResult write =
        mmu.check(gva(), AccessType::Write, PrivilegeLevel::User);
    CHECK(write.allowed());
    CHECK_EQ(write.matched_pid, 0);
}

TEST_CASE(pid_ar_write_denial_takes_precedence_over_pid) {
    ProtectionUnit mmu;
    mmu.set_psw_p(true);
    mmu.install_tlb(make_entry(0x42u, /*type*/ 1)); // read only
    mmu.set_pid(1, PidSlot{0x42u, false});

    CHECK_EQ(mmu.check(gva(), AccessType::Write, PrivilegeLevel::User).trap,
             TrapCode::TypeNotWritable);
    CHECK(mmu.check(gva(), AccessType::Read, PrivilegeLevel::User).allowed());
}
