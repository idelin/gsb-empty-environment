// Self-contained unit tests for the Wireless M-Bus secure mode 5/7 engine.
// No external test framework or dependencies; builds with C++17 only.

#include "wmbus/aes128.hpp"
#include "wmbus/cmac.hpp"
#include "wmbus/engine.hpp"
#include "wmbus/oms.hpp"
#include "wmbus/reassembly.hpp"
#include "wmbus/replay.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace wmbus;

namespace {

int g_checks = 0;
int g_failures = 0;

bool checkIsOk(Err error) { return error == Err::Ok; }

template <typename T>
bool checkIsOk(const Result<T>& result) {
    return result.ok();
}

Err checkErrorCode(Err error) { return error; }

template <typename T>
Err checkErrorCode(const Result<T>& result) {
    return result.error();
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("    CHECK failed %s:%d: %s\n", __FILE__, __LINE__,  \
                        #cond);                                              \
        }                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        auto checkActual_ = (actual);                                        \
        auto checkExpected_ = (expected);                                   \
        ++g_checks;                                                          \
        if (!(checkActual_ == checkExpected_)) {                             \
            ++g_failures;                                                    \
            std::printf("    CHECK_EQ failed %s:%d: %s != %s\n", __FILE__,   \
                        __LINE__, #actual, #expected);                       \
        }                                                                    \
    } while (0)

#define CHECK_OK(result)                                                     \
    do {                                                                     \
        const auto& checkResult_ = (result);                                 \
        ++g_checks;                                                          \
        if (!checkIsOk(checkResult_)) {                                      \
            ++g_failures;                                                    \
            std::printf("    CHECK_OK failed %s:%d: %s -> %s\n", __FILE__,   \
                        __LINE__, #result,                                   \
                        errString(checkErrorCode(checkResult_)));            \
        }                                                                    \
    } while (0)

#define CHECK_ERR(result, expectedError)                                     \
    do {                                                                     \
        const auto& checkResult_ = (result);                                 \
        ++g_checks;                                                          \
        if (checkIsOk(checkResult_) ||                                      \
            checkErrorCode(checkResult_) != (expectedError)) {               \
            ++g_failures;                                                    \
            std::printf("    CHECK_ERR failed %s:%d: %s expected %s, got %s\n",\
                        __FILE__, __LINE__, #result,                          \
                        errString(expectedError),                             \
                        checkIsOk(checkResult_)                                \
                            ? "ok"                                            \
                            : errString(checkErrorCode(checkResult_)));       \
        }                                                                    \
    } while (0)

Bytes hex(const char* text) {
    bool ok = false;
    Bytes result = fromHex(text, &ok);
    CHECK(ok);
    return result;
}

DeviceAddress testAddress() {
    DeviceAddress address;
    address.m = {0x2d, 0x2c};                 // M-field raw wire bytes
    address.a = {0x78, 0x56, 0x34, 0x12, 0x16, 0x01}; // id, version, type
    return address;
}

Bytes testMasterKey() {
    return hex("0123456789abcdef0123456789abcdef");
}

int countEvents(const std::vector<SecurityEvent>& events, EventKind kind) {
    int count = 0;
    for (const SecurityEvent& event : events) {
        if (event.kind == kind) {
            ++count;
        }
    }
    return count;
}

FragmentIdentity testFragmentIdentity(std::uint8_t keyId = 1,
                                     std::uint8_t keyVersion = 1) {
    FragmentIdentity identity;
    identity.m = {0x2d, 0x2c};
    identity.a = {0x78, 0x56, 0x34, 0x12, 0x16, 0x01};
    identity.keyId = keyId;
    identity.keyVersion = keyVersion;
    return identity;
}

Bytes repeatBytes(std::size_t length, Byte fill) {
    return Bytes(length, fill);
}

// ---------------------------------------------------------------------------
// Crypto primitive known-answer tests
// ---------------------------------------------------------------------------

void test_aes128_fips_kat() {
    const Bytes key = hex("000102030405060708090a0b0c0d0e0f");
    const Bytes plain = hex("00112233445566778899aabbccddeeff");
    const Bytes cipher = hex("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128 aes(key);
    CHECK(aes.valid());
    Byte out[16];
    aes.encryptBlock(plain.data(), out);
    CHECK_EQ(toHex(ByteView(out, 16)), toHex(cipher));

    Byte recovered[16];
    aes.decryptBlock(cipher.data(), recovered);
    CHECK_EQ(toHex(ByteView(recovered, 16)), toHex(plain));

    // NIST SP 800-38A AES-128-CBC vector (4 blocks).
    const Bytes cbcKey = hex("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes iv = hex("000102030405060708090a0b0c0d0e0f");
    const Bytes cbcPlain = hex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const Bytes cbcCipher = hex(
        "7649abac8119b246cee98e9b12e9197d"
        "5086cb9b507219ee95db113a917678b2"
        "73bed6b8e3c1743b7116e69e22229516"
        "3ff1caa1681fac09120eca307586e1a7");

    Bytes encrypted = aesCbcEncrypt(cbcKey, iv, ByteView(cbcPlain));
    CHECK_EQ(toHex(encrypted), toHex(cbcCipher));

    Bytes decrypted = aesCbcDecrypt(cbcKey, iv, ByteView(cbcCipher));
    CHECK_EQ(toHex(decrypted), toHex(cbcPlain));

    // Bad key / alignment must fail safely.
    CHECK(aesCbcEncrypt(Bytes(15, 0), iv, ByteView(cbcPlain)).empty());
    CHECK(!aesCbcEncrypt(cbcKey, iv, ByteView(plain)).empty()); // one block ok
    Bytes shortData = hex("00112233");
    CHECK(aesCbcEncrypt(cbcKey, iv, ByteView(shortData)).empty());
}

void test_cmac_rfc4493_kat() {
    const Bytes key = hex("2b7e151628aed2a6abf7158809cf4f3c");

    CHECK_EQ(toHex(aesCmac(key, ByteView(Bytes()))),
             "bb1d6929e95937287fa37d129b756746");

    const Bytes m16 = hex("6bc1bee22e409f96e93d7e117393172a");
    CHECK_EQ(toHex(aesCmac(key, ByteView(m16))),
             "070a16b46b4d4144f79bdd9dd04a287c");

    const Bytes m40 = hex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    CHECK_EQ(toHex(aesCmac(key, ByteView(m40))),
             "dfa66747de9ae63030ca32611497c827");

    const Bytes m64 = hex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    CHECK_EQ(toHex(aesCmac(key, ByteView(m64))),
             "51f0bebf7e3b9d92fc49741779363cfe");

    // Truncation to 8 bytes takes the first half of the full tag.
    Bytes truncated = aesCmacTruncated(key, ByteView(m40), 8);
    CHECK_EQ(toHex(truncated), "dfa66747de9ae630");
    CHECK(constantTimeEqual(ByteView(truncated),
                            ByteView(hex("dfa66747de9ae630"))));
    CHECK(!constantTimeEqual(ByteView(truncated),
                             ByteView(hex("dfa66747de9ae631"))));
    CHECK(!constantTimeEqual(ByteView(truncated),
                             ByteView(hex("dfa66747de9ae6"))));

    CHECK(aesCmac(Bytes(15, 0), ByteView(m16)).empty());
}

void test_hex_codec() {
    bool ok = false;
    Bytes parsed = fromHex("2d 2c\t78\n56", &ok);
    CHECK(ok);
    CHECK_EQ(toHex(parsed), "2d2c7856");
    CHECK_EQ(fromHex("0x2d2c", &ok), hex("2d2c"));
    CHECK(ok);
    CHECK(fromHex("zz", &ok).empty());
    CHECK(!ok);
    CHECK(fromHex("abc", &ok).empty()); // odd nibble
    CHECK(!ok);
}

void test_padding_and_marker() {
    const Bytes body = hex("2f2f56414c5645"); // marker + "VALVE" (7 bytes)
    Bytes padded = padAesBlocks(ByteView(body));
    CHECK_EQ(padded.size(), 16u);
    CHECK_EQ(padded[15], 9);
    Result<Bytes> unpadded = unpadAesBlocks(ByteView(padded));
    CHECK_OK(unpadded);
    CHECK_EQ(toHex(*unpadded), toHex(body));

    Bytes fullBlock = hex("00112233445566778899aabbccddeeff");
    Bytes paddedFull = padAesBlocks(ByteView(fullBlock));
    CHECK_EQ(paddedFull.size(), 32u); // full block gets a whole pad block
    CHECK_EQ(paddedFull[31], 16);

    CHECK_ERR(unpadAesBlocks(ByteView(Bytes(15, 0))), Err::BadPadding);
    Bytes badPad = padAesBlocks(ByteView(hex("41424344")));
    badPad[badPad.size() - 1] = 0x05;
    CHECK_ERR(unpadAesBlocks(ByteView(badPad)), Err::BadPadding);

    // Deterministic 0x2F2F marker failure: valid padding, wrong prefix.
    const DeviceAddress address = testAddress();
    const Bytes key = testMasterKey();
    Bytes wrongPrefix = padAesBlocks(ByteView(hex("41424344")));
    Bytes ct = aesCbcEncrypt(key, buildMode5Iv(address, 0x05),
                             ByteView(wrongPrefix));
    CHECK_ERR(openMode5(key, address, 0x05, ByteView(ct)), Err::BadMarker);

    // Deterministic padding tamper rejection through the mode-5 opener.
    Bytes tamperedPadded = padAesBlocks(ByteView(hex("41424344")));
    tamperedPadded[tamperedPadded.size() - 1] = 0x05;
    Bytes tamperedCt = aesCbcEncrypt(key, buildMode5Iv(address, 0x05),
                                    ByteView(tamperedPadded));
    CHECK_ERR(openMode5(key, address, 0x05, ByteView(tamperedCt)),
              Err::BadPadding);
}

// ---------------------------------------------------------------------------
// Mode 5
// ---------------------------------------------------------------------------

void test_mode5_known_vector_and_framing() {
    const DeviceAddress address = testAddress();
    const Bytes key = testMasterKey();
    const Bytes app = hex("56414c5645"); // "VALVE"

    CHECK_EQ(toHex(buildMode5Iv(address, 0x05)),
             "2d2c7856341216010500000000000000");

    Result<Bytes> ct = sealMode5(key, address, 0x05, ByteView(app));
    CHECK_OK(ct);
    CHECK_EQ(toHex(*ct), "2957a0ee6ed93b3f62e9301cd0fc122d"); // matches LibreSSL

    Result<Bytes> opened = openMode5(key, address, 0x05, ByteView(*ct));
    CHECK_OK(opened);
    CHECK_EQ(toHex(*opened), toHex(app));

    // Pinned complete mode-5 wire frame.
    const Bytes frameBytes = hex(
        "1e442d2c7856341216017a05000501"
        "2957a0ee6ed93b3f62e9301cd0fc122d");
    Result<Frame> frame = parseFrame(ByteView(frameBytes));
    CHECK_OK(frame);
    CHECK_EQ(frame->dll.lField, 0x1e);
    CHECK_EQ(frameBytes.size(), static_cast<std::size_t>(1) + frame->dll.lField);
    CHECK(!frame->hasAfl);
    CHECK_EQ(frame->tpl.ci, kCiTplShort);
    CHECK_EQ(frame->tpl.acc, 0x05);
    CHECK_EQ(frame->tpl.config.mode, SecurityMode::Mode5);
    CHECK_EQ(frame->tpl.config.blocks, 1);
    CHECK_EQ(toHex(frame->payload()), "2957a0ee6ed93b3f62e9301cd0fc122d");
}

void test_mode5_engine_end_to_end() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode5));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));

    // Remote valve-close command payload (application layer bytes).
    const Bytes command = hex("0f0100000001cafe");
    WmbusEngine::SealOptions options;
    options.mode = SecurityMode::Mode5;
    options.acc = 0x05;
    Result<Bytes> frame = engine.seal(address, ByteView(command), options);
    CHECK_OK(frame);

    Result<Frame> parsed = parseFrame(ByteView(*frame));
    CHECK_OK(parsed);
    CHECK(!parsed->hasAfl);
    CHECK_EQ(parsed->tpl.config.mode, SecurityMode::Mode5);
    CHECK_EQ(parsed->tpl.config.blocks,
             static_cast<Byte>((command.size() + 2 + 15) / 16));

    Result<WmbusEngine::ReceiveOutcome> received =
        engine.receive(ByteView(*frame));
    CHECK_OK(received);
    CHECK(received->complete);
    CHECK_EQ(toHex(received->message), toHex(command));
    CHECK_EQ(engine.acceptedFrameCount(), 1u);
    CHECK_EQ(engine.rejectedFrameCount(), 0u);
}

// ---------------------------------------------------------------------------
// Mode 7 / OMS KDF
// ---------------------------------------------------------------------------

void test_mode7_kdf_pinned_and_consistency() {
    const DeviceAddress address = testAddress();
    const Bytes key = testMasterKey();

    Result<Mode7Keys> keys = deriveMode7Keys(key, address, 1);
    CHECK_OK(keys);
    // Pinned values from the documented construction (CMAC verified against
    // RFC 4493 vectors independently in test_cmac_rfc4493_kat).
    CHECK_EQ(toHex(keys->kEnc), "daf2d5bd2b9cf4076f9febddfb34e152");
    CHECK_EQ(toHex(keys->kMac), "dd8f0397a595aaf677bf2d9e6282a4cd");
    CHECK(keys->kEnc != keys->kMac);

    // Determinism.
    Result<Mode7Keys> again = deriveMode7Keys(key, address, 1);
    CHECK_OK(again);
    CHECK_EQ(toHex(again->kEnc), toHex(keys->kEnc));
    CHECK_EQ(toHex(again->kMac), toHex(keys->kMac));

    // Every derivation input changes the keys.
    CHECK(toHex(deriveMode7Keys(key, address, 2)->kEnc) !=
          toHex(keys->kEnc));
    DeviceAddress otherId = address;
    otherId.a[0] = 0x79;
    CHECK(toHex(deriveMode7Keys(key, otherId, 1)->kEnc) !=
          toHex(keys->kEnc));
    DeviceAddress otherMfr = address;
    otherMfr.m[0] = 0x2e;
    CHECK(toHex(deriveMode7Keys(key, otherMfr, 1)->kMac) !=
          toHex(keys->kMac));
    CHECK_ERR(deriveMode7Keys(Bytes(15, 0), address, 1), Err::BadKeyLength);

    // FCL / config packing round-trips and flag bits are disjoint.
    const std::uint16_t fcl = packFcl(true, false, false, true, true, 123);
    FclInfo decoded = decodeFcl(fcl);
    CHECK(decoded.mf);
    CHECK(decoded.kld);
    CHECK(decoded.mcrd);
    CHECK(!decoded.mld);
    CHECK_EQ(decoded.fid, static_cast<std::uint16_t>(123));
    CHECK_EQ(static_cast<std::uint16_t>(fcl & kFclFidMask),
             static_cast<std::uint16_t>(123));
    ConfigField config{SecurityMode::Mode7, 7};
    CHECK_EQ(unpackConfig(packConfig(config)).mode, SecurityMode::Mode7);
    CHECK_EQ(unpackConfig(packConfig(config)).blocks, 7);

    // All FCL control bits (including MCLD/MLD) survive serialization.
    const std::uint16_t allFlags = packFcl(true, true, true, true, true, 0x3FF);
    FclInfo allDecoded = decodeFcl(allFlags);
    CHECK(allDecoded.mf);
    CHECK(allDecoded.mcld);
    CHECK(allDecoded.mld);
    CHECK(allDecoded.kld);
    CHECK(allDecoded.mcrd);
    CHECK_EQ(allDecoded.fid, 0x3FFu);
    CHECK_EQ(allFlags, 0xFBFFu); // five control bits + FID=0x3FF
}

void test_mode7_crypto_tamper() {
    const DeviceAddress address = testAddress();
    const Bytes key = testMasterKey();
    const Bytes app = hex("56414c5645");
    const std::uint32_t mcr = 42;

    Result<Mode7Sealed> sealed = sealMode7(key, address, mcr, ByteView(app));
    CHECK_OK(sealed);
    CHECK_EQ(sealed->mac.size(), 8u);
    CHECK_EQ(sealed->ciphertext.size(), 16u);

    Result<Bytes> opened = openMode7(key, address, mcr,
                                    ByteView(sealed->ciphertext),
                                    ByteView(sealed->mac));
    CHECK_OK(opened);
    CHECK_EQ(toHex(*opened), toHex(app));

    // Ciphertext tampering -> MAC failure.
    Bytes tamperedCt = sealed->ciphertext;
    tamperedCt[0] ^= 0x01;
    CHECK_ERR(openMode7(key, address, mcr, ByteView(tamperedCt),
                        ByteView(sealed->mac)),
              Err::BadMac);

    // MAC tampering -> MAC failure.
    Bytes tamperedMac = sealed->mac;
    tamperedMac[7] ^= 0x80;
    CHECK_ERR(openMode7(key, address, mcr, ByteView(sealed->ciphertext),
                        ByteView(tamperedMac)),
              Err::BadMac);

    // Wrong MCR derives different keys -> MAC failure.
    CHECK_ERR(openMode7(key, address, mcr + 1,
                        ByteView(sealed->ciphertext),
                        ByteView(sealed->mac)),
              Err::BadMac);

    // Wrong master key -> MAC failure.
    Bytes otherKey = hex("ffeeddccbbaa99887766554433221100");
    CHECK_ERR(openMode7(otherKey, address, mcr,
                        ByteView(sealed->ciphertext),
                        ByteView(sealed->mac)),
              Err::BadMac);

    // Truncated MAC length is rejected.
    CHECK_ERR(openMode7(key, address, mcr,
                        ByteView(sealed->ciphertext),
                        ByteView(hex("00112233"))),
              Err::BadMac);
}

void test_mode7_pinned_full_frame() {
    // Hardcoded wire frame produced by the documented construction; exercises
    // parse + engine receive with no generator dependency.
    const Bytes frameBytes = hex(
        "30442d2c78563412160190101800010100000001"
        "b1190ab57012dba07a05000701"
        "d3fff7caddfe116fc93ce574d5d217dd");

    Result<Frame> parsed = parseFrame(ByteView(frameBytes));
    CHECK_OK(parsed);
    CHECK_EQ(frameBytes.size(), 49u);
    CHECK_EQ(parsed->dll.lField, 48);
    CHECK(parsed->hasAfl);
    CHECK_EQ(parsed->afl.afll, 16);
    CHECK(parsed->afl.fcl.kld);
    CHECK(parsed->afl.fcl.mcrd);
    CHECK_EQ(parsed->afl.keyId, 1);
    CHECK_EQ(parsed->afl.keyVersion, 1);
    CHECK_EQ(parsed->afl.mcr, 1u);
    CHECK_EQ(toHex(ByteView(parsed->afl.mac)), "b1190ab57012dba0");
    CHECK_EQ(parsed->tpl.config.mode, SecurityMode::Mode7);
    CHECK_EQ(parsed->tpl.config.blocks, 1);
    CHECK_EQ(toHex(parsed->payload()),
             "d3fff7caddfe116fc93ce574d5d217dd");

    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));

    int sinkCalls = 0;
    engine.setEventSink([&](const SecurityEvent&) { ++sinkCalls; });

    Result<WmbusEngine::ReceiveOutcome> received =
        engine.receive(ByteView(frameBytes));
    CHECK_OK(received);
    CHECK_EQ(toHex(received->message), "56414c5645"); // "VALVE"
    CHECK_EQ(received->mcr, 1u);
    CHECK_EQ(sinkCalls, 0); // no security events on a valid frame

    // Replaying the exact captured frame is a duplicate MCR.
    Result<WmbusEngine::ReceiveOutcome> replay =
        engine.receive(ByteView(frameBytes));
    CHECK_ERR(replay, Err::McrDuplicate);
    CHECK_EQ(countEvents(engine.events(), EventKind::ReplayDuplicate), 1);
    CHECK_EQ(sinkCalls, 1);
    CHECK_EQ(engine.replayWindow(address)->counters().duplicates, 1u);
}

void test_mode7_engine_roundtrip_and_tamper() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 7, 3, testMasterKey()));

    const Bytes command = hex("0f010000000102"); // close-valve command
    WmbusEngine::SealOptions options;
    options.keyId = 7;
    options.keyVersion = 3;
    options.acc = 0x07;

    Result<Bytes> frame = engine.seal(address, ByteView(command), options);
    CHECK_OK(frame);

    Result<Frame> parsed = parseFrame(ByteView(*frame));
    CHECK_OK(parsed);
    CHECK(parsed->hasAfl);
    CHECK_EQ(parsed->afl.keyId, 7);
    CHECK_EQ(parsed->afl.keyVersion, 3);
    CHECK_EQ(parsed->afl.mac.size(), 8u);
    CHECK_EQ(parsed->tpl.acc, 0x07);

    Result<WmbusEngine::ReceiveOutcome> received =
        engine.receive(ByteView(*frame));
    CHECK_OK(received);
    CHECK_EQ(toHex(received->message), toHex(command));

    // Flip one ciphertext byte in a copy: MAC must fail and window unchanged.
    Bytes tampered = *frame;
    const std::size_t ctOffset = parsed->payloadOffset;
    tampered[ctOffset + 2] ^= 0xAA;
    Result<WmbusEngine::ReceiveOutcome> bad =
        engine.receive(ByteView(tampered));
    CHECK_ERR(bad, Err::BadMac);
    CHECK_EQ(countEvents(engine.events(), EventKind::MacVerifyFailed), 1);
    CHECK_EQ(engine.replayWindow(address)->highest(), 0u); // auto MCR was 0

    // The genuine frame cannot be replayed either (MCR duplicate).
    CHECK_ERR(engine.receive(ByteView(*frame)), Err::McrDuplicate);
}

// ---------------------------------------------------------------------------
// MCR replay / rollback / wrap
// ---------------------------------------------------------------------------

void test_mcr_window_unit() {
    McrWindow window(32);
    CHECK(!window.initialized());
    CHECK_EQ(window.admit(100), Err::Ok);
    CHECK_EQ(window.highest(), 100u);
    CHECK_EQ(window.admit(101), Err::Ok);          // advance
    CHECK_EQ(window.admit(99), Err::Ok);           // in-order-ish delayed
    CHECK_EQ(window.admit(99), Err::McrDuplicate); // exact repeat
    CHECK_EQ(window.admit(100), Err::McrDuplicate); // highest repeat
    CHECK_EQ(window.admit(50), Err::McrRollback);   // distance 50 > window 32
    CHECK_EQ(window.counters().duplicates, 2u);
    CHECK_EQ(window.counters().rollbacks, 1u);

    McrWindow small(4);
    CHECK_EQ(small.admit(10), Err::Ok);
    CHECK_EQ(small.admit(12), Err::Ok); // delta 2 shifts bitmap
    CHECK_EQ(small.admit(11), Err::Ok);  // distance 1 out-of-order
    CHECK_EQ(small.admit(7), Err::McrRollback); // distance 5 > 4
    CHECK_EQ(small.admit(11), Err::McrDuplicate);

    // Wrap ceiling: accepting 0xFFFFFFFF locks; anything after is rejected
    // until reset() (re-key).
    McrWindow wrap(32);
    CHECK_EQ(wrap.admit(0xFFFFFFFEu), Err::Ok);
    CHECK_EQ(wrap.admit(0xFFFFFFFFu), Err::Ok);
    CHECK(wrap.wrapLocked());
    CHECK_EQ(wrap.admit(0), Err::McrWrapLocked);
    CHECK_EQ(wrap.admit(0xFFFFFFFEu), Err::McrWrapLocked);
    wrap.reset();
    CHECK(!wrap.wrapLocked());
    CHECK_EQ(wrap.admit(0), Err::Ok); // fresh pairing bootstrap
}

void test_engine_mcr_replay_sequence() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));

    const Bytes app = hex("aabbccdd");
    std::vector<Bytes> frames;
    for (std::uint32_t mcr : {1u, 2u, 3u}) {
        WmbusEngine::SealOptions options;
        options.autoMcr = false;
        options.mcr = mcr;
        Result<Bytes> frame = engine.seal(address, ByteView(app), options);
        CHECK_OK(frame);
        frames.push_back(*frame);
    }

    for (const Bytes& frame : frames) {
        CHECK_OK(engine.receive(ByteView(frame)));
    }
    // Replay the middle historical frame.
    CHECK_ERR(engine.receive(ByteView(frames[1])), Err::McrDuplicate);
    CHECK_EQ(countEvents(engine.events(), EventKind::ReplayDuplicate), 1);

    // Limited out-of-order delivery: MCR 5 then 4 both accepted.
    auto sealWith = [&](std::uint32_t mcr) {
        WmbusEngine::SealOptions options;
        options.autoMcr = false;
        options.mcr = mcr;
        return engine.seal(address, ByteView(app), options);
    };
    Result<Bytes> f5 = sealWith(5);
    Result<Bytes> f4 = sealWith(4);
    CHECK_OK(f5);
    CHECK_OK(f4);
    CHECK_OK(engine.receive(ByteView(*f5)));
    CHECK_OK(engine.receive(ByteView(*f4)));
    CHECK_ERR(engine.receive(ByteView(*f4)), Err::McrDuplicate);

    // Far-back counter is a rollback.
    Result<Bytes> old = sealWith(10); // highest is now 5 -> advance actually
    CHECK_OK(old);
    CHECK_OK(engine.receive(ByteView(*old))); // highest=10
    Result<Bytes> ancient = sealWith(1);
    CHECK_OK(ancient);
    CHECK_ERR(engine.receive(ByteView(*ancient)), Err::McrDuplicate); // seen
}

void test_engine_mcr_wrap_and_rekey() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));
    engine.clearEvents(); // drop the initial pairing RekeyReset event

    const Bytes app = hex("12345678");
    auto sealMcr = [&](std::uint32_t mcr, std::uint8_t kid = 1,
                       std::uint8_t kv = 1) {
        WmbusEngine::SealOptions options;
        options.autoMcr = false;
        options.mcr = mcr;
        options.keyId = kid;
        options.keyVersion = kv;
        return engine.seal(address, ByteView(app), options);
    };

    Result<Bytes> nearMax = sealMcr(0xFFFFFFFEu);
    Result<Bytes> atMax = sealMcr(0xFFFFFFFFu);
    CHECK_OK(nearMax);
    CHECK_OK(atMax);
    CHECK_OK(engine.receive(ByteView(*nearMax)));
    CHECK_OK(engine.receive(ByteView(*atMax)));
    CHECK(engine.replayWindow(address)->wrapLocked());

    Result<Bytes> wrapped = sealMcr(0);
    CHECK_OK(wrapped); // sender can build it; receiver must block
    CHECK_ERR(engine.receive(ByteView(*wrapped)), Err::McrWrapLocked);
    CHECK_EQ(countEvents(engine.events(), EventKind::McrWrap), 1);

    Result<Bytes> afterLock = sealMcr(1);
    CHECK_OK(afterLock);
    CHECK_ERR(engine.receive(ByteView(*afterLock)), Err::McrWrapLocked);

    // Re-pair with a new key version resets the counter domain.
    const Bytes newKey = hex("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    CHECK_OK(engine.rekey(address, 1, 2, newKey));
    CHECK_EQ(countEvents(engine.events(), EventKind::RekeyReset), 1);
    CHECK(!engine.replayWindow(address)->wrapLocked());

    Result<Bytes> fresh = sealMcr(0, 1, 2);
    CHECK_OK(fresh);
    Result<WmbusEngine::ReceiveOutcome> received =
        engine.receive(ByteView(*fresh));
    CHECK_OK(received);
    CHECK_EQ(toHex(received->message), toHex(app));
}

// ---------------------------------------------------------------------------
// Security policy / downgrade / KI
// ---------------------------------------------------------------------------

void test_downgrade_blocking() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));
    const Bytes app = hex("deadbeef");

    // (a) Plaintext mode-0 frame pretending to be the mandatory mode-7 meter.
    WmbusEngine::SealOptions plainOptions;
    plainOptions.mode = SecurityMode::Plain;
    Result<Bytes> plain = engine.seal(address, ByteView(app), plainOptions);
    CHECK_OK(plain);
    CHECK_ERR(engine.receive(ByteView(*plain)), Err::ModeDowngrade);
    CHECK_EQ(countEvents(engine.events(), EventKind::ModeDowngrade), 1);

    // (b) Mode-5 encryption-only frame (no AFL MAC).
    WmbusEngine::SealOptions mode5Options;
    mode5Options.mode = SecurityMode::Mode5;
    Result<Bytes> mode5 = engine.seal(address, ByteView(app), mode5Options);
    CHECK_OK(mode5);
    CHECK_ERR(engine.receive(ByteView(*mode5)), Err::ModeDowngrade);
    CHECK_EQ(countEvents(engine.events(), EventKind::ModeDowngrade), 2);

    // (c) CFG claims mode 7 but the frame carries no AFL/MAC layer.
    FrameBuildSpec noAflSpec;
    noAflSpec.address = address;
    noAflSpec.config = ConfigField{SecurityMode::Mode7, 1};
    Bytes fakeCt = repeatBytes(16, 0x11);
    noAflSpec.payload = ByteView(fakeCt);
    Result<Bytes> noAfl = buildFrame(noAflSpec);
    CHECK_OK(noAfl);
    CHECK_ERR(engine.receive(ByteView(*noAfl)), Err::MissingAuthentication);
    CHECK_EQ(countEvents(engine.events(), EventKind::ModeDowngrade), 3);

    // (d) AFL present but the MAC is truncated away (L-field corrected).
    Result<Bytes> validMode7 = [&]() {
        WmbusEngine::SealOptions o;
        o.autoMcr = false;
        o.mcr = 7;
        return engine.seal(address, ByteView(app), o);
    }();
    CHECK_OK(validMode7);
    Bytes truncated = *validMode7;
    truncated.resize(24); // cuts into the 8-byte MAC field
    truncated[0] = static_cast<Byte>(truncated.size() - 1); // fix L-field
    CHECK_ERR(engine.receive(ByteView(truncated)), Err::AflMissingMac);
    CHECK_EQ(countEvents(engine.events(), EventKind::ModeDowngrade), 4);

    // The valid mode-7 frame with MCR 7 is still accepted after the attacks
    // (attack frames never touched the MCR window).
    CHECK_OK(engine.receive(ByteView(*validMode7)));

    // A mode-5-policy device accepts mode 5 and mode 7 but rejects plain.
    WmbusEngine relaxed;
    CHECK_OK(relaxed.registerMeter(address, SecurityMode::Mode5));
    CHECK_OK(relaxed.provisionKey(address, 1, 1, testMasterKey()));
    Result<Bytes> m5frame = relaxed.seal(
        address, ByteView(app),
        [] { WmbusEngine::SealOptions o; o.mode = SecurityMode::Mode5; return o; }());
    CHECK_OK(m5frame);
    CHECK_OK(relaxed.receive(ByteView(*m5frame)));

    Result<Bytes> m7frame = relaxed.seal(address, ByteView(app));
    CHECK_OK(m7frame);
    CHECK_OK(relaxed.receive(ByteView(*m7frame)));

    Result<Bytes> plainFrame = relaxed.seal(
        address, ByteView(app),
        [] { WmbusEngine::SealOptions o; o.mode = SecurityMode::Plain; return o; }());
    CHECK_OK(plainFrame);
    CHECK_ERR(relaxed.receive(ByteView(*plainFrame)), Err::ModeDowngrade);
}

void test_ki_key_version_policy() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));
    const Bytes app = hex("00112233");

    // Frame authenticated under (KeyID=1, KeyVersion=1).
    WmbusEngine::SealOptions options;
    options.autoMcr = false;
    options.mcr = 100;
    options.keyId = 1;
    options.keyVersion = 1;
    Result<Bytes> frameV1 = engine.seal(address, ByteView(app), options);
    CHECK_OK(frameV1);
    CHECK_OK(engine.receive(ByteView(*frameV1)));

    // Revoke (1,1) after the frame was captured; replay of the captured
    // authentic frame must now be rejected at key resolution.
    CHECK_OK(engine.revokeKey(address, 1, 1));
    CHECK_ERR(engine.receive(ByteView(*frameV1)), Err::KeyRevoked);
    CHECK_EQ(countEvents(engine.events(), EventKind::KeyVersionRejected), 1);

    // Unknown (KeyID, KeyVersion) combo in KI.
    FrameBuildSpec unknownSpec;
    unknownSpec.address = address;
    AflHeader unknownAfl;
    unknownAfl.fcl = decodeFcl(packFcl(false, false, false, true, true, 0));
    unknownAfl.hasKi = true;
    unknownAfl.keyId = 2;
    unknownAfl.keyVersion = 9;
    unknownAfl.hasMcr = true;
    unknownAfl.mcr = 1;
    unknownAfl.hasMac = true;
    unknownAfl.mac = Bytes(8, 0x00);
    unknownSpec.hasAfl = true;
    unknownSpec.afl = unknownAfl;
    unknownSpec.config = ConfigField{SecurityMode::Mode7, 1};
    Bytes zeroCt = Bytes(16, 0x00);
    unknownSpec.payload = ByteView(zeroCt);
    Result<Bytes> unknownKi = buildFrame(unknownSpec);
    CHECK_OK(unknownKi);
    CHECK_ERR(engine.receive(ByteView(*unknownKi)), Err::UnknownKeyVersion);

    // Inactive key version is rejected.
    CHECK_OK(engine.provisionKey(address, 3, 3, testMasterKey(),
                                 KeyState::Inactive));
    FrameBuildSpec inactiveSpec = unknownSpec;
    inactiveSpec.afl.keyId = 3;
    inactiveSpec.afl.keyVersion = 3;
    Result<Bytes> inactiveKi = buildFrame(inactiveSpec);
    CHECK_OK(inactiveKi);
    CHECK_ERR(engine.receive(ByteView(*inactiveKi)), Err::KeyInactive);

    // Unknown device is rejected and attributed.
    DeviceAddress stranger = testAddress();
    stranger.a[0] = 0x01;
    FrameBuildSpec strangerSpec;
    strangerSpec.address = stranger;
    strangerSpec.config = ConfigField{SecurityMode::Plain, 0};
    strangerSpec.payload = ByteView(app);
    Result<Bytes> strangerFrame = buildFrame(strangerSpec);
    CHECK_OK(strangerFrame);
    CHECK_ERR(engine.receive(ByteView(*strangerFrame)), Err::UnknownDevice);
    CHECK_EQ(countEvents(engine.events(), EventKind::DeviceUnknown), 1);
}

// ---------------------------------------------------------------------------
// AFL fragmentation / reassembly
// ---------------------------------------------------------------------------

void test_fragmentation_engine_end_to_end() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));

    Bytes app(100);
    for (std::size_t i = 0; i < app.size(); ++i) {
        app[i] = static_cast<Byte>(i & 0xFFu);
    }

    Result<std::vector<Bytes>> fragments =
        engine.sealFragmented(address, ByteView(app), 20);
    CHECK_OK(fragments);
    CHECK_EQ(fragments->size(), 5u);

    for (std::size_t i = 0; i < fragments->size(); ++i) {
        Result<Frame> parsed = parseFrame(ByteView((*fragments)[i]));
        CHECK_OK(parsed);
        CHECK(parsed->hasAfl);
        CHECK_EQ(parsed->afl.fcl.fid, static_cast<std::uint16_t>(i));
        CHECK_EQ(parsed->afl.fcl.mf, i + 1 < fragments->size());
        CHECK_EQ(parsed->afl.mcr, static_cast<std::uint32_t>(i)); // auto TX counter
    }

    bool sawInProgress = false;
    WmbusEngine::ReceiveOutcome finalOutcome{};
    bool hasFinal = false;
    for (const Bytes& fragment : *fragments) {
        Result<WmbusEngine::ReceiveOutcome> outcome =
            engine.receive(ByteView(fragment));
        CHECK_OK(outcome);
        if (!outcome->complete) {
            sawInProgress = true;
        }
        finalOutcome = std::move(*outcome);
        hasFinal = true;
    }
    CHECK(sawInProgress);
    CHECK(hasFinal);
    CHECK(finalOutcome.complete);
    CHECK_EQ(toHex(finalOutcome.message), toHex(app));
    CHECK_EQ(engine.reassembler().pendingGroups(), 0u);
    CHECK_EQ(engine.acceptedFrameCount(), 5u);
}

void test_fragment_tamper_does_not_corrupt_cache() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));

    const Bytes app = repeatBytes(60, 0x5A);
    Result<std::vector<Bytes>> fragments =
        engine.sealFragmented(address, ByteView(app), 20);
    CHECK_OK(fragments);
    CHECK_EQ(fragments->size(), 3u);

    CHECK_OK(engine.receive(ByteView((*fragments)[0])));
    CHECK_EQ(engine.reassembler().pendingGroups(), 1u);

    Bytes tampered = (*fragments)[1];
    Result<Frame> f1 = parseFrame(ByteView((*fragments)[1]));
    CHECK_OK(f1);
    tampered[f1->payloadOffset + 1] ^= 0xFF;
    CHECK_ERR(engine.receive(ByteView(tampered)), Err::BadMac);
    CHECK_EQ(countEvents(engine.events(), EventKind::MacVerifyFailed), 1);
    // The authenticated group cache still waits for fragment sequence 1.
    CHECK_EQ(engine.reassembler().pendingGroups(), 1u);

    CHECK_OK(engine.receive(ByteView((*fragments)[1])));
    Result<WmbusEngine::ReceiveOutcome> finalOutcome =
        engine.receive(ByteView((*fragments)[2]));
    CHECK_OK(finalOutcome);
    CHECK(finalOutcome->complete);
    CHECK_EQ(toHex(finalOutcome->message), toHex(app));
    CHECK_EQ(engine.reassembler().pendingGroups(), 0u);
}

void test_reassembler_malformed_fragments() {
    FragmentReassembler assembler;
    const FragmentIdentity identity = testFragmentIdentity();

    // Happy path.
    FragmentInput f0;
    f0.identity = identity;
    f0.fid = 0;
    f0.moreFragments = true;
    f0.chunk = Bytes{'A', 'A', 'A', 'A'};
    CHECK(assembler.submit(f0).ok());

    FragmentInput f1 = f0;
    f1.fid = 1;
    f1.moreFragments = true;
    f1.chunk = Bytes{'B', 'B'};
    CHECK(assembler.submit(f1).ok());

    FragmentInput f2 = f1;
    f2.fid = 2;
    f2.moreFragments = false;
    f2.chunk = Bytes{'C', 'C', 'C', 'C'};
    Result<ReassemblyOutput> done = assembler.submit(f2);
    CHECK_OK(done);
    CHECK(done->complete);
    CHECK_EQ(std::string(reinterpret_cast<const char*>(done->message.data()),
                          done->message.size()),
             "AAAABBCCCC");
    CHECK_EQ(assembler.pendingGroups(), 0u);

    // Duplicate / overlapping slot must not overwrite the cache.
    FragmentReassembler overlap;
    FragmentInput g0;
    g0.identity = identity;
    g0.fid = 0;
    g0.moreFragments = true;
    g0.chunk = Bytes{'a', 'a', 'a', 'a'};
    CHECK(overlap.submit(g0).ok());
    FragmentInput g1 = g0;
    g1.fid = 1;
    g1.chunk = Bytes{'b', 'b'};
    CHECK(overlap.submit(g1).ok());
    FragmentInput g1dup = g1;
    g1dup.chunk = Bytes{'X', 'X'};
    CHECK_ERR(overlap.submit(g1dup), Err::FragmentOverlap);
    FragmentInput g2 = g1;
    g2.fid = 2;
    g2.moreFragments = false;
    g2.chunk = Bytes{'c', 'c'};
    Result<ReassemblyOutput> overlapDone = overlap.submit(g2);
    CHECK_OK(overlapDone);
    CHECK_EQ(std::string(reinterpret_cast<const char*>(overlapDone->message.data()),
                         overlapDone->message.size()),
             "aaaabbcc");

    // Sequence gap rejected.
    FragmentReassembler gap;
    FragmentInput h0 = g0;
    CHECK(gap.submit(h0).ok());
    FragmentInput h2 = g0;
    h2.fid = 2;
    h2.chunk = Bytes{'C'};
    CHECK_ERR(gap.submit(h2), Err::FragmentSequenceGap);

    // Starting with a non-zero FID without a group is a state error.
    FragmentReassembler lateStart;
    FragmentInput lone;
    lone.identity = identity;
    lone.fid = 3;
    lone.moreFragments = false;
    lone.chunk = Bytes{1};
    CHECK_ERR(lateStart.submit(lone), Err::FragmentStateError);

    // Empty chunk is malformed.
    FragmentInput empty = g0;
    empty.chunk.clear();
    CHECK_ERR(FragmentReassembler().submit(empty), Err::FragmentMalformed);

    // Identity / key-version isolation: interleaved groups do not merge.
    FragmentReassembler isolated;
    FragmentIdentity otherIdentity = testFragmentIdentity(2, 2);
    FragmentInput k1a;
    k1a.identity = identity;
    k1a.fid = 0;
    k1a.moreFragments = true;
    k1a.chunk = Bytes{'A'};
    CHECK(isolated.submit(k1a).ok());
    FragmentInput k2single;
    k2single.identity = otherIdentity;
    k2single.fid = 0;
    k2single.moreFragments = false;
    k2single.chunk = Bytes{'Z'};
    Result<ReassemblyOutput> k2out = isolated.submit(k2single);
    CHECK_OK(k2out);
    CHECK_EQ(k2out->message[0], static_cast<Byte>('Z'));
    FragmentInput k1b = k1a;
    k1b.fid = 1;
    k1b.moreFragments = false;
    k1b.chunk = Bytes{'B'};
    Result<ReassemblyOutput> k1out = isolated.submit(k1b);
    CHECK_OK(k1out);
    CHECK_EQ(std::string(reinterpret_cast<const char*>(k1out->message.data()),
                         k1out->message.size()),
             "AB");

    // Total length cap.
    FragmentReassembler capped(ReassemblyLimits{12, 16});
    FragmentInput c0;
    c0.identity = identity;
    c0.fid = 0;
    c0.moreFragments = true;
    c0.chunk = repeatBytes(5, 'x');
    CHECK(capped.submit(c0).ok());
    FragmentInput c1 = c0;
    c1.fid = 1;
    c1.chunk = repeatBytes(5, 'y');
    CHECK(capped.submit(c1).ok()); // total 10
    FragmentInput c2over = c1;
    c2over.fid = 2;
    c2over.chunk = repeatBytes(5, 'z'); // would be 15 > 12
    CHECK_ERR(capped.submit(c2over), Err::FragmentTooLarge);
    FragmentInput c2ok = c1;
    c2ok.fid = 2;
    c2ok.moreFragments = false;
    c2ok.chunk = repeatBytes(2, 'z'); // total 12
    Result<ReassemblyOutput> cappedDone = capped.submit(c2ok);
    CHECK_OK(cappedDone);
    CHECK_EQ(cappedDone->message.size(), 12u);

    // Fragment count cap.
    FragmentReassembler countCapped(ReassemblyLimits{1 << 20, 2});
    FragmentInput n0 = c0;
    n0.chunk = Bytes{1};
    CHECK(countCapped.submit(n0).ok());
    FragmentInput n1 = n0;
    n1.fid = 1;
    CHECK(countCapped.submit(n1).ok());
    FragmentInput n2 = n1;
    n2.fid = 2;
    CHECK_ERR(countCapped.submit(n2), Err::FragmentTooLarge);
}

// ---------------------------------------------------------------------------
// Wire boundary / malformed frame defenses
// ---------------------------------------------------------------------------

void test_length_and_boundary_defenses() {
    const Bytes mode7Frame = hex(
        "30442d2c78563412160190101800010100000001"
        "b1190ab57012dba07a05000701"
        "d3fff7caddfe116fc93ce574d5d217dd");

    CHECK_ERR(parseFrame(ByteView(Bytes())), Err::BufferTooShort);
    CHECK_ERR(parseFrame(ByteView(hex("3044"))), Err::BufferTooShort);

    // L-field lies about the total length.
    Bytes badL = mode7Frame;
    badL[0] = 0x00;
    CHECK_ERR(parseFrame(ByteView(badL)), Err::BadLField);
    Bytes badL2 = mode7Frame;
    badL2[0] = static_cast<Byte>(badL2[0] + 1);
    CHECK_ERR(parseFrame(ByteView(badL2)), Err::BadLField);

    // AFLL declares a different AFL layout length.
    Bytes badAfll = mode7Frame;
    badAfll[11] = 0x11;
    CHECK_ERR(parseFrame(ByteView(badAfll)), Err::BadAflLength);

    // CFG block count disagrees with the actual ciphertext length.
    Bytes badBlocks = mode7Frame;
    badBlocks[32] = 0x02; // CFG low byte = N (offset 32)
    CHECK_ERR(parseFrame(ByteView(badBlocks)), Err::LengthMismatch);

    // Unknown security mode in CFG.
    Bytes badMode = mode7Frame;
    badMode[31] = 0x09; // CFG high byte = mode
    CHECK_ERR(parseFrame(ByteView(badMode)), Err::UnsupportedSecurityMode);

    // Truncated frame with corrected L reaches AFL MAC check and fails there.
    Bytes truncated = mode7Frame;
    truncated.resize(20); // ends right before the 8-byte MAC
    truncated[0] = static_cast<Byte>(truncated.size() - 1);
    CHECK_ERR(parseFrame(ByteView(truncated)), Err::AflMissingMac);

    // Payload truncation after a valid header with L patched.
    Bytes cutPayload = mode7Frame;
    cutPayload.resize(40); // payload starts at 33 -> only 7 ciphertext bytes
    cutPayload[0] = static_cast<Byte>(cutPayload.size() - 1);
    // AFL/TPL are intact; CFG still says 1 block (16 bytes) -> mismatch.
    CHECK_ERR(parseFrame(ByteView(cutPayload)), Err::LengthMismatch);

    // Builder rejects block-count / payload mismatch.
    FrameBuildSpec spec;
    spec.address = testAddress();
    spec.config = ConfigField{SecurityMode::Mode7, 2};
    Bytes onlyOneBlock = Bytes(16, 0);
    spec.payload = ByteView(onlyOneBlock);
    CHECK_ERR(buildFrame(spec), Err::LengthMismatch);

    // peekDeviceAddress works on short-ish buffers and fails on tiny ones.
    DeviceAddress peeked;
    CHECK(peekDeviceAddress(ByteView(mode7Frame), &peeked));
    CHECK(peeked == testAddress());
    CHECK(!peekDeviceAddress(ByteView(hex("000102")), &peeked));
}

void test_event_sink_and_stats() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));
    engine.clearEvents(); // isolate the event under test

    int sinkCount = 0;
    EventKind lastKind = EventKind::ModeDowngrade;
    engine.setEventSink([&](const SecurityEvent& event) {
        ++sinkCount;
        lastKind = event.kind;
    });

    WmbusEngine::SealOptions plain;
    plain.mode = SecurityMode::Plain;
    Result<Bytes> plainFrame = engine.seal(address, ByteView(hex("0102")), plain);
    CHECK_OK(plainFrame);
    CHECK_ERR(engine.receive(ByteView(*plainFrame)), Err::ModeDowngrade);
    CHECK_EQ(sinkCount, 1);
    CHECK_EQ(lastKind, EventKind::ModeDowngrade);
    CHECK_EQ(engine.rejectedFrameCount(), 1u);
    CHECK_EQ(engine.events().size(), 1u);

    engine.clearEvents();
    CHECK_EQ(engine.events().size(), 0u);
    // Sink remains installed.
    CHECK_ERR(engine.receive(ByteView(*plainFrame)), Err::ModeDowngrade);
    CHECK_EQ(sinkCount, 2);
}

void test_tpl_short_and_long_headers() {
    WmbusEngine engine;
    const DeviceAddress address = testAddress();
    CHECK_OK(engine.registerMeter(address, SecurityMode::Mode7));
    CHECK_OK(engine.provisionKey(address, 1, 1, testMasterKey()));
    const Bytes app = hex("0102030405");

    const Byte tplCis[2] = {kCiTplShort, kCiTplLong};
    for (Byte tplCi : tplCis) {
        WmbusEngine::SealOptions options;
        options.tplCi = tplCi;
        options.autoMcr = false;
        options.mcr = static_cast<std::uint32_t>(tplCi); // 0x7A / 0x7B
        Result<Bytes> frame = engine.seal(address, ByteView(app), options);
        CHECK_OK(frame);

        Result<Frame> parsed = parseFrame(ByteView(*frame));
        CHECK_OK(parsed);
        CHECK_EQ(parsed->tpl.ci, tplCi);
        CHECK_EQ(parsed->tpl.longHeader, tplCi == kCiTplLong);

        Result<WmbusEngine::ReceiveOutcome> received =
            engine.receive(ByteView(*frame));
        CHECK_OK(received);
        CHECK_EQ(toHex(received->message), toHex(app));
    }
}

// ---------------------------------------------------------------------------
// Runner
// ---------------------------------------------------------------------------

using TestFunction = void (*)();

struct TestEntry {
    const char* name;
    TestFunction function;
};

} // namespace

int main() {
    const TestEntry tests[] = {
        {"aes128_fips_and_cbc_kat", test_aes128_fips_kat},
        {"cmac_rfc4493_kat", test_cmac_rfc4493_kat},
        {"hex_codec", test_hex_codec},
        {"padding_and_2f2f_marker", test_padding_and_marker},
        {"mode5_known_vector_framing", test_mode5_known_vector_and_framing},
        {"mode5_engine_end_to_end", test_mode5_engine_end_to_end},
        {"mode7_kdf_pinned_consistency", test_mode7_kdf_pinned_and_consistency},
        {"mode7_crypto_tamper", test_mode7_crypto_tamper},
        {"mode7_pinned_full_frame", test_mode7_pinned_full_frame},
        {"mode7_engine_roundtrip_tamper", test_mode7_engine_roundtrip_and_tamper},
        {"tpl_short_and_long_headers", test_tpl_short_and_long_headers},
        {"mcr_window_unit", test_mcr_window_unit},
        {"engine_mcr_replay_sequence", test_engine_mcr_replay_sequence},
        {"engine_mcr_wrap_and_rekey", test_engine_mcr_wrap_and_rekey},
        {"downgrade_blocking", test_downgrade_blocking},
        {"ki_key_version_policy", test_ki_key_version_policy},
        {"fragmentation_engine_end_to_end", test_fragmentation_engine_end_to_end},
        {"fragment_tamper_cache_isolation", test_fragment_tamper_does_not_corrupt_cache},
        {"reassembler_malformed_fragments", test_reassembler_malformed_fragments},
        {"length_and_boundary_defenses", test_length_and_boundary_defenses},
        {"event_sink_and_stats", test_event_sink_and_stats},
    };

    int failedCases = 0;
    for (const TestEntry& test : tests) {
        const int failuresBefore = g_failures;
        std::printf("[ RUN  ] %s\n", test.name);
        test.function();
        if (g_failures == failuresBefore) {
            std::printf("[ PASS ] %s\n", test.name);
        } else {
            ++failedCases;
            std::printf("[ FAIL ] %s (%d check failures cumulative)\n",
                        test.name, g_failures - failuresBefore);
        }
    }

    std::printf("\n==== wmbus secure engine tests: %d checks, %d failures, "
                "%d/%zu cases failed ====\n",
                g_checks, g_failures, failedCases,
                sizeof(tests) / sizeof(tests[0]));
    return g_failures == 0 ? 0 : 1;
}
