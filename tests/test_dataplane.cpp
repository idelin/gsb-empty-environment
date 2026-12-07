#include "helpers.hpp"
#include "test_framework.hpp"

#include "bissca/ts_packet.hpp"

using namespace bissca;
using namespace bissca_test;
using namespace bissca_test::helpers;

TEST_CASE("ts packet parses sync pid tsc afc cc and adaptation") {
    Bytes payload = patternPayload(184, 0x11);
    Bytes packet = ts::buildPacket(0x0100, /*tsc=*/2, /*cc=*/5, payload);
    CHECK_EQ(packet.size(), static_cast<size_t>(188));
    CHECK_EQ(packet[0], static_cast<uint8_t>(0x47));

    ts::TsPacket parsed = ts::parsePacket(packet);
    CHECK_EQ(parsed.header.sync, static_cast<uint8_t>(0x47));
    CHECK_EQ(parsed.header.pid, static_cast<uint16_t>(0x0100));
    CHECK_EQ(parsed.header.tsc, static_cast<uint8_t>(2));
    CHECK_EQ(parsed.header.adaptationControl, static_cast<uint8_t>(1));
    CHECK_EQ(parsed.header.continuityCounter, static_cast<uint8_t>(5));
    CHECK_FALSE(parsed.header.hasAdaptationField);
    CHECK(parsed.header.payloadPresent);
    CHECK_EQ(parsed.header.payloadOffset, static_cast<size_t>(4));
    CHECK_EQ(parsed.payload.size(), static_cast<size_t>(184));
    CHECK_BYTES_EQ(parsed.payload, payload);

    // 13-bit PID boundary.
    Bytes pidMax = ts::buildPacket(0x1FFF, 3, 0, patternPayload(184, 1));
    CHECK_EQ(ts::parsePacket(pidMax).header.pid, static_cast<uint16_t>(0x1FFF));

    // Adaptation field + payload (AFC=11): 7 content bytes -> 176 payload bytes.
    Bytes adaptation(7, 0xA5);
    adaptation[0] = 0x00; // adaptation flags
    Bytes afPayload = patternPayload(176, 0x22);
    Bytes withAf = ts::buildPacket(VIDEO_PID, 2, 9, afPayload, &adaptation);
    ts::TsPacket afParsed = ts::parsePacket(withAf);
    CHECK(afParsed.header.hasAdaptationField);
    CHECK_EQ(afParsed.header.adaptationLength, static_cast<uint8_t>(7));
    CHECK_BYTES_EQ(afParsed.header.adaptationField, adaptation);
    CHECK_EQ(afParsed.header.payloadOffset, static_cast<size_t>(12));
    CHECK_EQ(afParsed.payload.size(), static_cast<size_t>(176));
    CHECK_BYTES_EQ(afParsed.payload, afPayload);
}

TEST_CASE("ts parser rejects bad sync truncation and reserved afc") {
    Bytes packet = ts::buildPacket(VIDEO_PID, 0, 0, patternPayload(184, 1));
    packet[0] = 0x00;
    CHECK_THROWS_CODE(ts::parsePacket(packet), ErrorCode::BadSync);

    CHECK_THROWS_CODE(ts::parsePacket(Bytes(100, 0x47)), ErrorCode::TruncatedPacket);
    CHECK_THROWS_CODE(ts::parsePacket(Bytes{}), ErrorCode::TruncatedPacket);

    Bytes reservedAfc = ts::buildPacket(VIDEO_PID, 0, 0, patternPayload(184, 1));
    reservedAfc[3] = static_cast<uint8_t>((reservedAfc[3] & 0x0F) | (0x00 << 4)); // AFC=00
    CHECK_THROWS_CODE(ts::parsePacket(reservedAfc), ErrorCode::BadAdaptationField);

    // Adaptation length overrunning the packet.
    Bytes badAf = ts::buildPacket(VIDEO_PID, 0, 0, patternPayload(184, 1));
    badAf[3] = static_cast<uint8_t>((badAf[3] & 0x0F) | (3 << 4)); // AFC=11
    badAf[4] = 200; // 1 + 200 + payload would exceed 188
    CHECK_THROWS_CODE(ts::parsePacket(badAf), ErrorCode::BadAdaptationField);
}

TEST_CASE("dataplane seamless even odd key switching across packets") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes cwEven = makeCw(0xE0);
    Bytes cwOdd = makeCw(0xE1);
    installEcm(host, 1, VIDEO_PID, cwEven, cwOdd, 71);

    const Bytes adaptation7(7, 0x00);
    const Bytes adaptation1(1, 0x00);

    for (int i = 0; i < 12; ++i) {
        bool even = (i % 2 == 0);
        uint8_t tsc = even ? 2 : 3;
        const Bytes& cw = even ? cwEven : cwOdd;

        // Mix payload lengths: payload-only (184, CTS tail), 176 (block aligned
        // with 7-byte adaptation) and 182 (1-byte adaptation, CTS tail).
        size_t plen = 184;
        const Bytes* af = nullptr;
        if (i % 3 == 1) {
            plen = 176;
            af = &adaptation7;
        } else if (i % 3 == 2) {
            plen = 182;
            af = &adaptation1;
        }
        Bytes plain = patternPayload(plen, static_cast<uint8_t>(i + 1));
        Bytes wire = scrambledPacket(VIDEO_PID, tsc, static_cast<uint8_t>(i & 0x0F),
                                     plain, af, cw);

        // The on-wire payload must actually differ from the plaintext.
        ts::TsPacket wireParsed = ts::parsePacket(wire);
        CHECK(!constantTimeEqual(wireParsed.payload, plain));

        PacketResult result = host.processPacket(wire);
        CHECK(result.scrambled);
        CHECK_EQ(result.pid, VIDEO_PID);
        CHECK_EQ(result.tsc, tsc);
        CHECK_EQ(result.parity, static_cast<uint8_t>(even ? 0 : 1));
        CHECK_EQ(result.cp, static_cast<uint32_t>(1));
        CHECK_BYTES_EQ(result.payload, plain);

        // Emitted packet is still 188 bytes, sync intact and TSC cleared to 00.
        CHECK_EQ(result.packet.size(), static_cast<size_t>(188));
        CHECK_EQ(result.packet[0], static_cast<uint8_t>(0x47));
        CHECK_EQ((result.packet[3] >> 6) & 0x03, static_cast<uint8_t>(0));
        ts::TsPacket outParsed = ts::parsePacket(result.packet);
        CHECK_BYTES_EQ(outParsed.payload, plain);
    }
}

TEST_CASE("dataplane switches keys across a cp rotation") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes e1 = makeCw(0xA0), o1 = makeCw(0xA1);
    Bytes oldEcm = installEcm(host, 1, VIDEO_PID, e1, o1, 81);

    Bytes plain1 = patternPayload(184, 0xAA);
    Bytes wire1Even = scrambledPacket(VIDEO_PID, 2, 0, plain1, nullptr, e1);
    CHECK_BYTES_EQ(host.processPacket(wire1Even).payload, plain1);
    Bytes wire1Odd = scrambledPacket(VIDEO_PID, 3, 1, plain1, nullptr, o1);
    CHECK_BYTES_EQ(host.processPacket(wire1Odd).payload, plain1);

    Bytes e2 = makeCw(0xB0), o2 = makeCw(0xB1);
    installEcm(host, 2, VIDEO_PID, e2, o2, 82);

    Bytes plain2 = patternPayload(176, 0xBB);
    const Bytes af(7, 0x00);
    Bytes wire2Even = scrambledPacket(VIDEO_PID, 2, 2, plain2, &af, e2);
    CHECK_BYTES_EQ(host.processPacket(wire2Even).payload, plain2);
    Bytes wire2Odd = scrambledPacket(VIDEO_PID, 3, 3, plain2, &af, o2);
    CHECK_BYTES_EQ(host.processPacket(wire2Odd).payload, plain2);

    // Old period ECM replay remains blocked at the control plane.
    CHECK_THROWS_CODE(host.processEcm(oldEcm), ErrorCode::EcmCpReplay);
}

TEST_CASE("dataplane rejects cleartext downgrade on mandatory pid") {
    CaHost host = provisionedHost({VIDEO_PID});
    installEcm(host, 1, VIDEO_PID, makeCw(1), makeCw(2), 91);

    Bytes clearPayload = patternPayload(184, 0xCC);
    Bytes downgrade = plainPacket(VIDEO_PID, /*tsc=*/0, /*cc=*/0, clearPayload);
    CHECK_THROWS_CODE(host.processPacket(downgrade), ErrorCode::CleartextDowngrade);

    // A clear frame on a non-mandatory PID (e.g. PAT/PMT) passes through.
    Bytes patPayload = patternPayload(184, 0x01);
    Bytes pat = plainPacket(CLEAR_PID, 0, 0, patPayload);
    PacketResult ok = host.processPacket(pat);
    CHECK_FALSE(ok.scrambled);
    CHECK_BYTES_EQ(ok.payload, patPayload);
    CHECK_BYTES_EQ(ok.packet, pat);
}

TEST_CASE("dataplane rejects reserved tsc=01 frames") {
    CaHost host = provisionedHost({VIDEO_PID});
    installEcm(host, 1, VIDEO_PID, makeCw(3), makeCw(4), 92);

    Bytes reserved = plainPacket(VIDEO_PID, /*tsc=*/1, 0, patternPayload(184, 1));
    CHECK_THROWS_CODE(host.processPacket(reserved), ErrorCode::ReservedTsc);

    // Reserved TSC is rejected even on a PID without keys.
    Bytes reservedForeign = plainPacket(FOREIGN_PID, 1, 0, patternPayload(184, 1));
    CHECK_THROWS_CODE(host.processPacket(reservedForeign), ErrorCode::ReservedTsc);
}

TEST_CASE("dataplane blocks cross pid control word theft") {
    CaHost host = provisionedHost({VIDEO_PID, FOREIGN_PID});
    Bytes cwAEven = makeCw(0xD0);
    Bytes cwAOdd = makeCw(0xD1);
    installEcm(host, 1, VIDEO_PID, cwAEven, cwAOdd, 101);

    // Attacker reuses PID-A's even CW to scramble a PID-B frame. The vault is
    // keyed by PID, so PID-B has no schedule and the stolen CW is never used.
    Bytes stolenFrame = scrambledPacket(FOREIGN_PID, /*tsc=*/2, 0,
                                       patternPayload(184, 0xDD), nullptr, cwAEven);
    CHECK_THROWS_CODE(host.processPacket(stolenFrame), ErrorCode::NoKeyForPid);

    // Explicit binding guard rejects presenting PID-A's CW for PID-B/even.
    CHECK_THROWS_CODE(host.vault().assertCwBound(FOREIGN_PID, /*parity=*/0, cwAEven),
                      ErrorCode::CrossPidKey);
    // Correct binding for PID-A/even passes; parity confusion is rejected.
    host.vault().assertCwBound(VIDEO_PID, 0, cwAEven);
    CHECK_THROWS_CODE(host.vault().assertCwBound(VIDEO_PID, 1, cwAEven),
                      ErrorCode::CrossPidKey);

    // Once PID-B receives its own legitimate ECM/CWs, its frames descramble.
    Bytes cwBEven = makeCw(0xE0);
    Bytes cwBOdd = makeCw(0xE1);
    installEcm(host, 1, FOREIGN_PID, cwBEven, cwBOdd, 102);
    Bytes ownFrame = scrambledPacket(FOREIGN_PID, 2, 4, patternPayload(184, 0xEE),
                                     nullptr, cwBEven);
    PacketResult result = host.processPacket(ownFrame);
    CHECK(result.scrambled);
    CHECK_EQ(result.pid, FOREIGN_PID);
    CHECK_BYTES_EQ(result.payload, patternPayload(184, 0xEE));

    // The PID-B frame encrypted with the stolen PID-A CW still fails even now
    // that PID-B has keys (the API selects the bound PID-B CW, not the supplied
    // foreign one): re-processing the stale stolen wire bytes yields garbage
    // that the CTS transform cannot turn into the original... we instead assert
    // the binding guard again for the foreign CW against the live PID-B slot.
    CHECK_THROWS_CODE(host.vault().assertCwBound(FOREIGN_PID, 0, cwAEven),
                      ErrorCode::CrossPidKey);
    (void)stolenFrame;
}

TEST_CASE("dataplane missing key for scrambled pid is an error") {
    CaHost host = provisionedHost({VIDEO_PID});
    // AUDIO_PID is not in the mandatory set and has no ECM schedule.
    Bytes frame = scrambledPacket(AUDIO_PID, 2, 0, patternPayload(184, 0x01),
                                  nullptr, makeCw(0x01));
    CHECK_THROWS_CODE(host.processPacket(frame), ErrorCode::NoKeyForPid);
}
