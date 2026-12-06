// Minimal embeddable usage sketch: RPLV privilege isolation and atomic
// cross-page rollback, plus the guest DMW -> stage-2 rule.

#include <cstdio>
#include <cstring>

#include "la64_isol/engine.hpp"

using namespace la64iso;

static PteAttrs demoPte(u8 plv, bool rplv, bool dirty) {
    PteAttrs attrs;
    attrs.plv = plv;
    attrs.rplv = rplv;
    attrs.dirty = dirty;
    return attrs;
}

int main() {
    IsolationEngine engine(64u << 20);

    // 1) Super-admin context (PLV0) tries to touch a PLV3 user page whose
    //    PTE has RPLV=1 (exact privilege equality required).
    engine.setPlv(0);
    if (engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                          demoPte(3, true, true)) != MapStatus::Ok) {
        std::printf("map primary failed\n");
        return 2;
    }
    u8 byte = 0x5A;
    AccessResult rplv = engine.write(0x0010'0000ULL, &byte, 1);
    std::printf("RPLV PLV0->PLV3 write: %s (%s, ecode=%d)\n",
                rplv.ok ? "ALLOWED" : "BLOCKED", faultName(rplv.fault.kind),
                rplv.fault.ecode);

    // 2) Cross-page unaligned write where the second page is absent: the
    //    first page's staged bytes are rolled back atomically.
    IsolationEngine cross;
    cross.setPlv(0);
    cross.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, demoPte(0, false, true));
    cross.memory().fill(0x0020'0FF9ULL, 0xAA, 7);
    u8 payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    AccessResult crossResult = cross.write(0x0010'0FF9ULL, payload, 8);
    u8 restored[7] = {};
    cross.memory().readBytes(0x0020'0FF9ULL, restored, 7);
    const u8 expected[7] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};
    std::printf("Cross-page write: %s (%s); rollback=%llu; first-page bytes "
                "restored=%s\n",
                crossResult.ok ? "COMMITTED" : "ROLLED BACK",
                faultName(crossResult.fault.kind),
                static_cast<unsigned long long>(cross.rollbackCount()),
                std::memcmp(restored, expected, 7) == 0 ? "yes" : "no");

    // 3) Guest mode: a DMW hit still passes through the GID stage-2 table.
    IsolationEngine guest;
    guest.setPlv(3);
    guest.setGuest(true, 1);
    guest.setDmw(0, (9ULL << 60) | (1ULL << 3));  // VSEG=9, PLV3 enabled
    guest.mapStage2(1, 0x0040'0000ULL, 0x0050'0000ULL, demoPte(3, false, true));
    const u64 guestVa = 0x9000'0000'0040'0000ULL;
    AccessResult guestWrite = guest.write(guestVa, &byte, 1);
    std::printf("Guest DMW+stage2 write: %s, HPA=0x%llx\n",
                guestWrite.ok ? "ALLOWED" : "BLOCKED",
                static_cast<unsigned long long>(guestWrite.hpa));

    return (rplv.ok || crossResult.ok || !guestWrite.ok) ? 1 : 0;
}
