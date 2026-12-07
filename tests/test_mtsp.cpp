#include "parisc20/protection.hpp"
#include "test_framework.hpp"

using namespace parisc20;

TEST_CASE(mtsp_sr5_to_sr7_blocked_at_nonzero_privilege) {
    SpaceUnit unit;

    for (unsigned sr = 5; sr <= 7; ++sr) {
        for (unsigned pl = 1; pl <= kMaxPrivilegeLevel; ++pl) {
            CHECK_EQ(unit.mtsp(sr, 0xDEADu,
                               static_cast<PrivilegeLevel>(pl)),
                     TrapCode::PrivilegedSrWrite);
            CHECK_EQ(unit.space_register(sr), 0u); // untouched on denial
        }
    }
}

TEST_CASE(mtsp_sr5_to_sr7_allowed_at_privilege_zero) {
    SpaceUnit unit;

    for (unsigned sr = 5; sr <= 7; ++sr) {
        CHECK_EQ(unit.mtsp(sr, 0xBEEFu, PrivilegeLevel::Kernel),
                 TrapCode::Ok);
        CHECK_EQ(unit.space_register(sr), 0xBEEFu);
    }
}

TEST_CASE(mtsp_sr0_to_sr4_allowed_at_user_privilege) {
    SpaceUnit unit;

    for (unsigned sr = 0; sr <= 4; ++sr) {
        CHECK_EQ(unit.mtsp(sr, 0x100u + sr, PrivilegeLevel::User),
                 TrapCode::Ok);
        CHECK_EQ(unit.space_register(sr), 0x100u + sr);
    }
}

TEST_CASE(mtsp_invalid_index_and_privilege) {
    SpaceUnit unit;
    CHECK_EQ(unit.mtsp(8, 0x1u, PrivilegeLevel::Kernel),
             TrapCode::InvalidSpaceRegister);
    CHECK_EQ(unit.mtsp(0, 0x1u, static_cast<PrivilegeLevel>(4)),
             TrapCode::InvalidPrivilegeLevel);
}

TEST_CASE(access_rights_encode_decode_roundtrip) {
    for (std::uint8_t type = 0; type <= 7; ++type) {
        for (std::uint8_t pl1 = 0; pl1 <= 3; ++pl1) {
            for (std::uint8_t pl2 = pl1; pl2 <= 3; ++pl2) {
                AccessRights rights{type, pl1, pl2};
                const std::uint8_t raw = rights.encode();
                CHECK(raw <= kArMask);
                const AccessRights decoded = AccessRights::decode(raw);
                CHECK_EQ(decoded.type, type);
                CHECK_EQ(decoded.pl1, pl1);
                CHECK_EQ(decoded.pl2, pl2);
                CHECK(decoded.valid());
            }
        }
    }
}

TEST_CASE(access_rights_invalid_when_pl1_exceeds_pl2) {
    AccessRights rights{3, 3, 1};
    CHECK(!rights.valid());
    CHECK((AccessRights{0, 0, 0}.valid()));
}

TEST_CASE(access_rights_type_permissions) {
    // Type encoding of the r/w/x mask: 0 none, 1 r, 2 rw, 3 rwx; gateway
    // types 4..7 mirror none, r, rw, rwx for normal access semantics.
    AccessRights none{0, 0, 3};
    AccessRights read_only{1, 0, 3};
    AccessRights read_write{2, 0, 3};
    AccessRights rwx{3, 0, 3};

    CHECK(!none.permits(AccessType::Read));
    CHECK(read_only.permits(AccessType::Read));
    CHECK(!read_only.permits(AccessType::Write));
    CHECK(read_write.permits(AccessType::Write));
    CHECK(!read_write.permits(AccessType::Execute));
    CHECK(rwx.permits(AccessType::Execute));

    AccessRights gateway_read{5, 0, 3};
    CHECK(gateway_read.is_gateway());
    CHECK(gateway_read.permits(AccessType::Read));
    CHECK(!gateway_read.permits(AccessType::Write));
}

TEST_CASE(end_to_end_synthesize_tlb_and_arbitrate) {
    SpaceUnit space;
    space.set_space_register(2, 0x5000u);

    ProtectionUnit mmu;
    mmu.set_psw_p(true);

    TlbEntry entry;
    entry.space_id = 0x5000u;
    entry.page_base = 0x0;
    entry.page_size = 4096;
    entry.aid = 0x77u;
    entry.rights = AccessRights{2, 0, 3}; // rw, PL window 0..3
    mmu.install_tlb(entry);
    mmu.set_pid(1, PidSlot{0x77u, true}); // matching slot, write disabled

    // Explicit SR2 selection, then full TLB + PID arbitration.
    GlobalVirtualAddress gva{};
    const std::uint64_t offset = 0x40ull;
    CHECK_EQ(space.synthesize(offset, true, 2, gva), TrapCode::Ok);
    CHECK_EQ(gva.space_id, 0x5000u);

    CHECK(mmu.check(gva, AccessType::Read, PrivilegeLevel::User).allowed());
    CHECK_EQ(mmu.check(gva, AccessType::Write, PrivilegeLevel::User).trap,
             TrapCode::WriteDisabled);

    // Clearing the write-disable bit lifts the override without rebinding.
    mmu.set_pid(1, PidSlot{0x77u, false});
    CHECK(mmu.check(gva, AccessType::Write, PrivilegeLevel::User).allowed());
}
