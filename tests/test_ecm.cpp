#include "helpers.hpp"
#include "test_framework.hpp"

#include "bissca/biss_messages.hpp"
#include "bissca/ca_host.hpp"

using namespace bissca;
using namespace bissca_test;
using namespace bissca_test::helpers;

TEST_CASE("ecm decrypts even/odd control words with valid ESW") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes cwEven = makeCw(0x10);
    Bytes cwOdd = makeCw(0x20);

    Bytes ecm = installEcm(host, /*cp=*/1, VIDEO_PID, cwEven, cwOdd, 11);
    ParsedEcm parsed = parseEcm(ecm);
    CHECK_EQ(parsed.cp, static_cast<uint32_t>(1));
    CHECK_EQ(parsed.pid, VIDEO_PID);
    CHECK_EQ(parsed.ivEven.size(), static_cast<size_t>(16));
    CHECK_EQ(parsed.cwEvenEnc.size(), static_cast<size_t>(32));

    EcmKeys keys = deriveEcmKeys(testEsw());
    CHECK(verifyEcmMac(ecm, parsed, keys));
    DecryptedCws cws = decryptEcmCws(parsed, keys);
    CHECK_BYTES_EQ(cws.cwEven, cwEven);
    CHECK_BYTES_EQ(cws.cwOdd, cwOdd);

    const PidCryptoState* state = host.vault().find(VIDEO_PID);
    CHECK(state != nullptr);
    CHECK(state->hasAcceptedCp);
    CHECK_EQ(state->lastAcceptedCp, static_cast<uint32_t>(1));
    CHECK_BYTES_EQ(state->cwEven, cwEven);
    CHECK_BYTES_EQ(state->cwOdd, cwOdd);
}

TEST_CASE("ecm hmac integrity rejects tampered messages") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes cwEven = makeCw(0x31);
    Bytes cwOdd = makeCw(0x32);
    Bytes ecm = installEcm(host, 1, VIDEO_PID, cwEven, cwOdd, 22);

    Bytes tamperedCw = ecm;
    tamperedCw[60] ^= 0x01; // inside an encrypted CW envelope / authenticated prefix
    CHECK_THROWS_CODE(host.processEcm(tamperedCw), ErrorCode::EcmMacFailed);

    Bytes tamperedMac = ecm;
    tamperedMac.back() ^= 0xFF;
    CHECK_THROWS_CODE(host.processEcm(tamperedMac), ErrorCode::EcmMacFailed);

    Bytes tamperedCp = ecm;
    tamperedCp[12] ^= 0x01; // CP field at body offset 0 -> message offset 12
    CHECK_THROWS_CODE(host.processEcm(tamperedCp), ErrorCode::EcmMacFailed);

    // State unchanged after rejected ECMs.
    const PidCryptoState* state = host.vault().find(VIDEO_PID);
    CHECK_EQ(state->lastAcceptedCp, static_cast<uint32_t>(1));
}

TEST_CASE("ecm cp must be strictly monotonic and replays are rejected") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes cwE1 = makeCw(0x40);
    Bytes cwO1 = makeCw(0x41);
    Bytes ecmCp1 = installEcm(host, 1, VIDEO_PID, cwE1, cwO1, 31);

    Bytes cwE2 = makeCw(0x42);
    Bytes cwO2 = makeCw(0x43);
    Bytes ecmCp2 = installEcm(host, 2, VIDEO_PID, cwE2, cwO2, 32);
    CHECK_BYTES_EQ(host.vault().find(VIDEO_PID)->cwEven, cwE2);

    // Exact replay of the previous ECM (same CP) is rejected.
    CHECK_THROWS_CODE(host.processEcm(ecmCp2), ErrorCode::EcmCpReplay);
    // Replay of an expired crypto-period ECM is rejected.
    CHECK_THROWS_CODE(host.processEcm(ecmCp1), ErrorCode::EcmCpReplay);

    // Equal CP via a freshly built message is also a replay.
    Rng duplicateRng(999);
    Bytes duplicate = buildEcm(testEsw(), EcmPlaintext{2, VIDEO_PID, cwE2, cwO2},
                                 duplicateRng);
    CHECK_THROWS_CODE(host.processEcm(duplicate), ErrorCode::EcmCpReplay);

    // A strictly greater CP advances the schedule.
    Bytes cwE3 = makeCw(0x44);
    Bytes cwO3 = makeCw(0x45);
    Bytes ecmCp3 = installEcm(host, 3, VIDEO_PID, cwE3, cwO3, 33);
    CHECK_EQ(host.vault().find(VIDEO_PID)->lastAcceptedCp, static_cast<uint32_t>(3));
    CHECK_BYTES_EQ(host.vault().find(VIDEO_PID)->cwOdd, cwO3);

    // Old CP after advance stays rejected (expired period replay attack).
    CHECK_THROWS_CODE(host.processEcm(ecmCp2), ErrorCode::EcmCpReplay);
    CHECK_THROWS_CODE(host.processEcm(ecmCp1), ErrorCode::EcmCpReplay);
    (void)ecmCp3;
}

TEST_CASE("ecm pid routing binding is enforced") {
    CaHost host = provisionedHost({VIDEO_PID, FOREIGN_PID});
    Rng ecmRng(41);
    Bytes ecmForVideo = buildEcm(testEsw(),
                                 EcmPlaintext{1, VIDEO_PID, makeCw(0x50), makeCw(0x51)},
                                 ecmRng, /*ecmSeq=*/1);

    // Delivered on the routing context of a different PID.
    CHECK_THROWS_CODE(host.processEcm(ecmForVideo, FOREIGN_PID), ErrorCode::EcmPidMismatch);
    // Without an expected context the embedded PID is authoritative and installs.
    EcmAcceptance accepted = host.processEcm(ecmForVideo);
    CHECK_EQ(accepted.pid, VIDEO_PID);
    CHECK(host.vault().find(VIDEO_PID) != nullptr);
    CHECK(host.vault().find(FOREIGN_PID) == nullptr);
}

TEST_CASE("ecm before emm or with wrong esw is rejected") {
    ReceiverConfig config{fixtures::receiver(), fixtures::privateKey()};
    CaHost fresh(std::move(config), {VIDEO_PID});
    Rng freshRng(1);
    Bytes ecm = buildEcm(testEsw(), EcmPlaintext{1, VIDEO_PID, makeCw(1), makeCw(2)},
                         freshRng);
    CHECK_THROWS_CODE(fresh.processEcm(ecm), ErrorCode::NoSessionKey);

    CaHost host = provisionedHost({VIDEO_PID});
    Bytes wrongEsw = fromHex("00000000000000000000000000000001");
    Rng foreignRng(7);
    Bytes foreignEcm =
        buildEcm(wrongEsw, EcmPlaintext{1, VIDEO_PID, makeCw(0x60), makeCw(0x61)},
                 foreignRng);
    CHECK_THROWS_CODE(host.processEcm(foreignEcm), ErrorCode::EcmMacFailed);
}

TEST_CASE("ecm malformed structure is rejected") {
    CaHost host = provisionedHost({VIDEO_PID});
    Bytes ecm = installEcm(host, 1, VIDEO_PID, makeCw(0x70), makeCw(0x71), 51);

    Bytes badMagic = ecm;
    badMagic[0] = 'X';
    CHECK_THROWS_CODE(host.processEcm(badMagic), ErrorCode::BadMagic);

    Bytes shortMsg(8, 0x42);
    CHECK_THROWS_CODE(host.processEcm(shortMsg), ErrorCode::MessageTooShort);

    Bytes garbageHeader(20, 0x42); // magic 0x4242, version 0x42
    CHECK_THROWS_CODE(host.processEcm(garbageHeader), ErrorCode::BadMagic);

    Bytes truncated = ecm;
    truncated.resize(ecm.size() - 10);
    CHECK_THROWS_CODE(host.processEcm(truncated), ErrorCode::LengthMismatch);
}
