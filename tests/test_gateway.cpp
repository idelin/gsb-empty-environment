#include "parisc20/protection.hpp"
#include "test_framework.hpp"

using namespace parisc20;

namespace {

GlobalVirtualAddress gate_gva() {
    return GlobalVirtualAddress{0x3000u, 0x800ull};
}

TlbEntry make_gateway(std::uint8_t type, std::uint8_t pl1,
                      std::uint8_t pl2) {
    TlbEntry entry;
    entry.space_id = 0x3000u;
    entry.page_base = 0x0;
    entry.page_size = 4096;
    entry.aid = 0; // public so GATEWAY arbitration is independent of PID
    entry.rights = AccessRights{type, pl1, pl2};
    return entry;
}

} // namespace

TEST_CASE(gateway_elevates_inside_pl_window) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(/*type*/ 4, /*pl1*/ 1, /*pl2*/ 3));

    PrivilegeLevel target = PrivilegeLevel::User;
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::User, target),
             TrapCode::Ok);
    CHECK_EQ(target, PrivilegeLevel::PL1); // dropped from 3 to 1
}

TEST_CASE(gateway_accepts_each_pl_in_window) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(5, 1, 3));

    for (unsigned pl = 1; pl <= 3; ++pl) {
        PrivilegeLevel target = PrivilegeLevel::User;
        CHECK_EQ(mmu.gateway_enter(
                     gate_gva(), static_cast<PrivilegeLevel>(pl), target),
                 TrapCode::Ok);
        CHECK_EQ(target, PrivilegeLevel::PL1);
    }
}

TEST_CASE(gateway_rejects_privilege_above_pl1) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(4, 2, 3)); // window PL2..PL3

    PrivilegeLevel target = PrivilegeLevel::User;
    // PL0 and PL1 are numerically below PL1 of the gateway.
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::Kernel, target),
             TrapCode::GatewayPlWindowViolation);
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::PL1, target),
             TrapCode::GatewayPlWindowViolation);
}

TEST_CASE(gateway_rejects_privilege_below_pl2) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(4, 1, 2)); // window PL1..PL2

    PrivilegeLevel target = PrivilegeLevel::PL1;
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::User, target),
             TrapCode::GatewayPlWindowViolation);
    // Target must remain untouched on failure.
    CHECK_EQ(target, PrivilegeLevel::PL1);
}

TEST_CASE(gateway_equal_bounds_accepted) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(7, 2, 2)); // single-level window

    PrivilegeLevel target = PrivilegeLevel::User;
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::PL2, target),
             TrapCode::Ok);
    CHECK_EQ(target, PrivilegeLevel::PL2);
}

TEST_CASE(gateway_rejects_non_gateway_page) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    TlbEntry entry = make_gateway(3, 0, 3); // type 3 is not a gateway
    mmu.install_tlb(entry);

    PrivilegeLevel target = PrivilegeLevel::User;
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::User, target),
             TrapCode::GatewayNotType4_7);
}

TEST_CASE(gateway_miss_and_invalid_rights) {
    ProtectionUnit mmu;

    PrivilegeLevel target = PrivilegeLevel::User;
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::User, target),
             TrapCode::TlbMiss);

    TlbEntry bad = make_gateway(4, 3, 1); // PL1 > PL2 is malformed
    mmu.install_tlb(bad);
    CHECK_EQ(mmu.gateway_enter(gate_gva(), PrivilegeLevel::User, target),
             TrapCode::InvalidAccessRights);
}

TEST_CASE(gateway_ordinary_branch_cannot_elevate) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    mmu.install_tlb(make_gateway(4, 0, 3));

    // An ordinary branch / instruction fetch through the gateway is blocked.
    CHECK_EQ(mmu.ordinary_transfer(gate_gva(), PrivilegeLevel::User),
             TrapCode::GatewayOnNormalAccess);

    // The same page also rejects a plain Execute access via check().
    CHECK_EQ(mmu.check(gate_gva(), AccessType::Execute,
                       PrivilegeLevel::User)
                 .trap,
             TrapCode::GatewayOnNormalAccess);
}

TEST_CASE(gateway_ordinary_transfer_on_normal_page) {
    ProtectionUnit mmu;
    mmu.set_psw_p(false);
    TlbEntry entry = make_gateway(3, 0, 3); // executable non-gateway page
    mmu.install_tlb(entry);

    CHECK_EQ(mmu.ordinary_transfer(gate_gva(), PrivilegeLevel::User),
             TrapCode::Ok);

    // Privilege ceiling PL2 still applies to ordinary transfers.
    TlbEntry restricted = make_gateway(2, 0, 1); // PL ceiling 1, no execute
    restricted.space_id = 0x4000u;
    mmu.install_tlb(restricted);
    GlobalVirtualAddress other{0x4000u, 0x10ull};
    CHECK_EQ(mmu.ordinary_transfer(other, PrivilegeLevel::User),
             TrapCode::PrivilegeViolation);
}
