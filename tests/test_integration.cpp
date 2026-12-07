#include "helpers.hpp"
#include "test_framework.hpp"

#include "bissca/ca_host.hpp"

using namespace bissca;
using namespace bissca_test;
using namespace bissca_test::helpers;

// Full attacker/host lifecycle on one gateway instance:
// EMM -> ESW -> ECM(CP=1) -> alternating even/odd TS frames -> CP rotation
// -> replay/downgrade/reserved/cross-PID attacks -> revoked EMM on a second host.
TEST_CASE("end to end biss-ca authorization and descrambling lifecycle") {
    CaHost host = provisionedHost({VIDEO_PID, FOREIGN_PID});
    CHECK(host.hasSessionKey());

    Bytes cwE1 = makeCw(0x11);
    Bytes cwO1 = makeCw(0x22);
    Bytes ecm1 = installEcm(host, 1, VIDEO_PID, cwE1, cwO1, 201);

    // Seamless parity switching on a realistic mix of packet layouts.
    const Bytes af7(7, 0x00);
    for (int i = 0; i < 8; ++i) {
        bool even = (i & 1) == 0;
        size_t len = (i % 2 == 0) ? 184 : 176;
        const Bytes* af = (len == 176) ? &af7 : nullptr;
        Bytes plain = patternPayload(len, static_cast<uint8_t>(0x40 + i));
        Bytes wire = scrambledPacket(VIDEO_PID, even ? 2 : 3,
                                     static_cast<uint8_t>(i), plain, af,
                                     even ? cwE1 : cwO1);
        PacketResult r = host.processPacket(wire);
        CHECK(r.scrambled);
        CHECK_EQ(r.parity, static_cast<uint8_t>(even ? 0 : 1));
        CHECK_BYTES_EQ(r.payload, plain);
    }

    // CP rotation with fresh CWs.
    Bytes cwE2 = makeCw(0x33);
    Bytes cwO2 = makeCw(0x44);
    Bytes ecm2 = installEcm(host, 2, VIDEO_PID, cwE2, cwO2, 202);
    Bytes rotated = patternPayload(184, 0x99);
    CHECK_BYTES_EQ(host.processPacket(scrambledPacket(VIDEO_PID, 2, 0, rotated,
                                                       nullptr, cwE2)).payload,
                   rotated);
    CHECK_BYTES_EQ(host.processPacket(scrambledPacket(VIDEO_PID, 3, 1, rotated,
                                                       nullptr, cwO2)).payload,
                   rotated);

    // Attacks against the live gateway.
    CHECK_THROWS_CODE(host.processEcm(ecm1), ErrorCode::EcmCpReplay);
    CHECK_THROWS_CODE(host.processEcm(ecm2), ErrorCode::EcmCpReplay);
    CHECK_THROWS_CODE(host.processPacket(plainPacket(VIDEO_PID, 0, 0,
                                                     patternPayload(184, 0))),
                      ErrorCode::CleartextDowngrade);
    CHECK_THROWS_CODE(host.processPacket(plainPacket(VIDEO_PID, 1, 0,
                                                     patternPayload(184, 0))),
                      ErrorCode::ReservedTsc);
    CHECK_THROWS_CODE(host.processPacket(scrambledPacket(FOREIGN_PID, 2, 0,
                                                         patternPayload(184, 1),
                                                         nullptr, cwE1)),
                      ErrorCode::NoKeyForPid);

    // A revoked EMM for this receiver latches a fresh gateway closed.
    CaHost revoked = provisionedHost({VIDEO_PID});
    Bytes bitmap(16, 0x00);
    bitmapSetBit(bitmap, fixtures::receiver().index);
    Rng rng(555);
    Bytes revokeEmm = buildEmm(fixtures::publicKey(), fixtures::receiver(), 900,
                               bitmap, testEsw(), rng);
    CHECK_THROWS_CODE(revoked.processEmm(revokeEmm), ErrorCode::ReceiverRevoked);
    CHECK(revoked.receiverRevoked());
    CHECK_THROWS_CODE(revoked.processPacket(plainPacket(VIDEO_PID, 2, 0,
                                                        patternPayload(184, 0))),
                      ErrorCode::ReceiverRevoked);
}
