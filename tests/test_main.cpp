#include "av2/cco.hpp"
#include "av2/crypto.hpp"
#include "av2/derivation.hpp"
#include "av2/frame.hpp"
#include "av2/set_key.hpp"
#include "av2/station.hpp"
#include "av2/wire.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void fail(const char* file, int line, const char* expression) {
    ++g_failures;
    std::cerr << file << ":" << line << ": CHECK failed: " << expression
              << "\n";
}

#define CHECK(expression)                                    \
    do {                                                     \
        ++g_checks;                                          \
        if (!(expression)) {                                 \
            fail(__FILE__, __LINE__, #expression);           \
        }                                                    \
    } while (false)

std::vector<std::uint8_t> hex(const char* text) {
    std::vector<std::uint8_t> result;
    while (*text != '\0') {
        while (*text == ' ' || *text == '\n' || *text == '\t') {
            ++text;
        }
        if (*text == '\0') {
            break;
        }
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        };
        const int high = nibble(text[0]);
        const int low = nibble(text[1]);
        if (high < 0 || low < 0) {
            std::cerr << "bad hex input\n";
            std::exit(2);
        }
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
        text += 2;
    }
    return result;
}

template <std::size_t N>
bool matches(const std::array<std::uint8_t, N>& value, const char* expected) {
    const auto parsed = hex(expected);
    return parsed.size() == N &&
           std::equal(value.begin(), value.end(), parsed.begin());
}

template <std::size_t N>
std::array<std::uint8_t, N> parseArray(const char* text) {
    const auto parsed = hex(text);
    std::array<std::uint8_t, N> value{};
    if (parsed.size() != N) {
        std::cerr << "wrong array length\n";
        std::exit(2);
    }
    std::memcpy(value.data(), parsed.data(), N);
    return value;
}

av2::Bytes makeSetKeyRequest(const av2::Nid& nid,
                             std::uint8_t keyType,
                             std::uint32_t myNonce,
                             std::uint32_t yourNonce,
                             std::uint16_t prn,
                             std::uint16_t pmn,
                             std::uint8_t eks,
                             const av2::Key128& key) {
    av2::SetKeyRequest request;
    request.keyType = keyType;
    request.myNonce = myNonce;
    request.yourNonce = yourNonce;
    request.prn = prn;
    request.pmn = pmn;
    request.nid = nid;
    request.newEks = eks;
    request.newKey = key;
    return av2::encodeSetKeyRequest(request);
}

void testSha256() {
    CHECK(matches(av2::sha256(nullptr, 0),
                  "e3b0c44298fc1c149afbf4c8996fb924"
                  "27ae41e4649b934ca495991b7852b855"));
    const std::uint8_t abc[] = {'a', 'b', 'c'};
    CHECK(matches(av2::sha256(abc, sizeof(abc)),
                  "ba7816bf8f01cfea414140de5dae2223"
                  "b00361a396177a9cb410ff61f20015ad"));

    const std::uint8_t longMessage[] =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(matches(av2::sha256(longMessage, sizeof(longMessage) - 1),
                  "248d6a61d20638b8e5c026930c3e6039"
                  "a33ce45964ff2167f6ecedd419db06c1"));

    av2::Sha256 incremental;
    const std::uint8_t first[] = {'a', 'b'};
    const std::uint8_t second[] = {'c'};
    incremental.update(first, sizeof(first));
    incremental.update(second, sizeof(second));
    CHECK(matches(incremental.finish(),
                  "ba7816bf8f01cfea414140de5dae2223"
                  "b00361a396177a9cb410ff61f20015ad"));
}

void testHmacSha256() {
    av2::Bytes key(20, 0x0B);
    const auto message = av2::toBytes("Hi There");
    CHECK(matches(av2::hmacSha256(key, message),
                  "b0344c61d8db38535ca8afceaf0bf12b"
                  "881dc200c9833da726e9376c2e32cff7"));

    const auto jefeKey = av2::toBytes("Jefe");
    const auto whats = av2::toBytes("what do ya want for nothing?");
    CHECK(matches(av2::hmacSha256(jefeKey, whats),
                  "5bdcc146bf60754e6a042426089575c7"
                  "5a003f089d2739839dec58b964ec3843"));

    av2::Bytes key2(20, 0xAA);
    av2::Bytes data(50, 0xDD);
    CHECK(matches(av2::hmacSha256(key2, data),
                  "773ea91e36800e46854db8ebd09181a7"
                  "2959098b3ef8c122d9635514ced565fe"));
}

void testPbkdf2() {
    const auto password = av2::toBytes("password");
    const auto salt = av2::toBytes("salt");

    const auto one = av2::pbkdf2HmacSha256(
        password.data(), password.size(), salt.data(), salt.size(), 1, 32);
    CHECK(one.size() == 32);
    const auto oneExpected =
        hex("120fb6cffcf8b32c43e7225256c4f837"
            "a86548c92ccc35480805987cb70be17b");
    CHECK(std::equal(one.begin(), one.end(), oneExpected.begin()));

    const auto two = av2::pbkdf2HmacSha256(
        password.data(), password.size(), salt.data(), salt.size(), 2, 32);
    const auto twoExpected =
        hex("ae4d0c95af6b46d32d0adff928f06dd0"
            "2a303f8ef3c251dfd6e2d85a95474c43");
    CHECK(std::equal(two.begin(), two.end(), twoExpected.begin()));

    const auto many = av2::pbkdf2HmacSha256(
        password.data(), password.size(), salt.data(), salt.size(), 4096, 32);
    const auto manyExpected =
        hex("c5e478d59288c841aa530db6845c4c8d"
            "962893a001ce4e11a4963873aa98134a");
    CHECK(std::equal(many.begin(), many.end(), manyExpected.begin()));
}

void testAes128() {
    const auto key = parseArray<16>("000102030405060708090a0b0c0d0e0f");
    const auto plain = parseArray<16>("00112233445566778899aabbccddeeff");
    const auto expected = parseArray<16>("69c4e0d86a7b0430d8cdb78070b4c55a");
    av2::Aes128 cipher(key);
    std::array<std::uint8_t, 16> encrypted{};
    std::array<std::uint8_t, 16> decrypted{};
    cipher.encryptBlock(plain.data(), encrypted.data());
    cipher.decryptBlock(expected.data(), decrypted.data());
    CHECK(std::equal(encrypted.begin(), encrypted.end(), expected.begin()));
    CHECK(std::equal(decrypted.begin(), decrypted.end(), plain.begin()));
}

void testAesCbc() {
    const auto key = parseArray<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = parseArray<16>("000102030405060708090a0b0c0d0e0f");
    const auto plain =
        hex("6bc1bee22e409f96e93d7e117393172a"
            "ae2d8a571e03ac9c9eb76fac45af8e51"
            "30c81c46a35ce411e5fbc1191a0a52ef"
            "f69f2445df4f9b17ad2b417be66c3710");
    const auto expected =
        hex("7649abac8119b246cee98e9b12e9197d"
            "5086cb9b507219ee95db113a917678b2"
            "73bed6b8e3c1743b7116e69e22229516"
            "3ff1caa1681fac09120eca307586e1a7");

    av2::Bytes ciphertext;
    CHECK(av2::aes128CbcEncryptPkcs7(key, iv, plain.data(), plain.size(),
                                     ciphertext));
    CHECK(ciphertext.size() == plain.size() + 16);
    CHECK(std::equal(expected.begin(), expected.end(), ciphertext.begin()));

    av2::Bytes recovered;
    CHECK(av2::aes128CbcDecryptPkcs7(key, iv, ciphertext.data(),
                                     ciphertext.size(),
                                     recovered) == av2::CbcStatus::Ok);
    CHECK(recovered == plain);

    av2::Aes128 blockCipher(key);
    std::array<std::uint8_t, 16> zeroBlock{};
    std::array<std::uint8_t, 16> crafted{};
    blockCipher.encryptBlock(zeroBlock.data(), crafted.data());
    const av2::Iv zeroIv{};
    av2::Bytes rejected;
    CHECK(av2::aes128CbcDecryptPkcs7(key, zeroIv, crafted.data(), crafted.size(),
                                     rejected) ==
          av2::CbcStatus::InvalidPadding);
    CHECK(rejected.empty());
}

void testDerivation() {
    const av2::Bytes salt = av2::toBytes("pair-wise-gsb");
    const av2::NetworkMaterial first =
        av2::deriveNetworkMaterial("correct horse battery staple", salt, 1000);
    const av2::NetworkMaterial second =
        av2::deriveNetworkMaterial("correct horse battery staple", salt, 1000);
    CHECK(std::equal(first.nmk.begin(), first.nmk.end(), second.nmk.begin()));
    CHECK(av2::nidEqual(first.nid, second.nid));
    CHECK(!av2::isZeroKey(first.nmk));
    CHECK(av2::nidReservedBitsClear(first.nid));
    CHECK((first.nid[6] & 0xC0U) == 0U);

    const av2::Nid rebound = av2::deriveNidFromNmk(first.nmk);
    CHECK(av2::nidEqual(rebound, first.nid));

    const av2::Key128 otherSalt =
        av2::deriveNmk("correct horse battery staple", av2::toBytes("other"),
                       1000);
    CHECK(!std::equal(first.nmk.begin(), first.nmk.end(), otherSalt.begin()));

    const av2::Key128 nek2 = av2::deriveNek(first.nmk, first.nid, 2);
    const av2::Key128 nek3 = av2::deriveNek(first.nmk, first.nid, 3);
    CHECK(!std::equal(nek2.begin(), nek2.end(), nek3.begin()));
    CHECK(!av2::isZeroKey(nek2));
}

void testSetKeyCodec() {
    av2::SetKeyRequest request;
    request.mmv = av2::kMmvAv2;
    request.keyType = 0;
    request.myNonce = 0x11223344U;
    request.yourNonce = 0x55667788U;
    request.prn = 0x1234U;
    request.pmn = 0x4321U;
    request.nid = parseArray<7>("1020304050603f");
    request.newEks = 3;
    request.newKey = parseArray<16>("000102030405060708090a0b0c0d0e0f");

    const av2::Bytes encoded = av2::encodeSetKeyRequest(request);
    CHECK(encoded.size() == av2::kSetKeyRequestSize);
    CHECK(encoded[0] == 0x02);
    CHECK(encoded[1] == 0x18 && encoded[2] == 0x00);
    CHECK(encoded[3] == 0x00);
    CHECK(encoded[4] == 0x44 && encoded[5] == 0x33 &&
          encoded[6] == 0x22 && encoded[7] == 0x11);
    CHECK(encoded[8] == 0x88 && encoded[9] == 0x77 &&
          encoded[10] == 0x66 && encoded[11] == 0x55);
    CHECK(encoded[12] == 0x34 && encoded[13] == 0x12);
    CHECK(encoded[14] == 0x21 && encoded[15] == 0x43);
    CHECK(encoded[16] == 0x10 && encoded[22] == 0x3f);
    CHECK(encoded[23] == 0x03 && encoded[24] == 0x00);

    av2::SetKeyRequest decoded;
    CHECK(av2::decodeSetKeyRequest(encoded, decoded) == av2::SetKeyStatus::Ok);
    CHECK(decoded.myNonce == request.myNonce);
    CHECK(decoded.yourNonce == request.yourNonce);
    CHECK(decoded.prn == request.prn);
    CHECK(decoded.pmn == request.pmn);
    CHECK(av2::nidEqual(decoded.nid, request.nid));
    CHECK(decoded.newEks == 0x03);
    CHECK(decoded.newKey[0] == 0x00 && decoded.newKey[15] == 0x0f);

    av2::SetKeyConfirm confirm;
    confirm.keyType = 0;
    confirm.myNonce = 0x55667788U;
    confirm.yourNonce = 0x11223344U;
    confirm.prn = 0x1234U;
    confirm.pmn = 0x4321U;
    confirm.nid = request.nid;
    confirm.newEks = 3;
    confirm.result = 0;
    const av2::Bytes cnf = av2::encodeSetKeyConfirm(confirm);
    CHECK(cnf.size() == av2::kSetKeyConfirmSize);
    CHECK(cnf[1] == 0x19 && cnf[2] == 0x00);
    CHECK(cnf[24] == 0);
    av2::SetKeyConfirm decodedCnf;
    CHECK(av2::decodeSetKeyConfirm(cnf, decodedCnf) == av2::SetKeyStatus::Ok);
    CHECK(decodedCnf.myNonce == confirm.myNonce);

    av2::Bytes trailing = encoded;
    trailing.push_back(0xAA);
    CHECK(av2::decodeSetKeyRequest(trailing, decoded) ==
          av2::SetKeyStatus::Malformed);
    av2::Bytes truncated = encoded;
    truncated.pop_back();
    CHECK(av2::decodeSetKeyRequest(truncated, decoded) ==
          av2::SetKeyStatus::Malformed);

    av2::Bytes reserved = encoded;
    reserved[22] |= 0x80;
    CHECK(av2::decodeSetKeyRequest(reserved, decoded) ==
          av2::SetKeyStatus::ReservedNidBits);
}

struct NetworkFixture {
    av2::NetworkMaterial material =
        av2::deriveNetworkMaterial("unit-test-network", av2::toBytes("salt"),
                                   1000);
    std::uint16_t ccoTei = 0x0010;
    std::uint16_t staTei = 0x0020;
    std::uint32_t nonceCounter = 0x50000000U;
};

av2::StationConfig stationConfig(const NetworkFixture& fixture,
                                 std::uint32_t* counter) {
    av2::StationConfig config;
    config.nid = fixture.material.nid;
    config.ccoTei = fixture.ccoTei;
    config.nonceSource = [counter]() {
        return ++(*counter);
    };
    return config;
}

void testSetKeyAcceptAndReplay() {
    NetworkFixture fixture;
    std::uint32_t stationNonce = fixture.nonceCounter;
    av2::StationSecurity station(stationConfig(fixture, &stationNonce));
    const std::uint32_t challenge = station.issueChallenge();

    const std::uint32_t ccoNonce = 0x60000001U;
    av2::Bytes cnf;
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, ccoNonce, challenge,
                                1, 1, 2, fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::Ok);
    CHECK(cnf.size() == av2::kSetKeyConfirmSize);
    av2::SetKeyConfirm decodedCnf;
    CHECK(av2::decodeSetKeyConfirm(cnf, decodedCnf) == av2::SetKeyStatus::Ok);
    CHECK(decodedCnf.myNonce == challenge);
    CHECK(decodedCnf.yourNonce == ccoNonce);

    CHECK(station.hasPendingSetKey());
    CHECK(station.hasTemporaryNmk());
    CHECK(station.confirmSetKey() == av2::SetKeyStatus::Ok);
    CHECK(!station.hasPendingSetKey());
    CHECK(!station.hasTemporaryNmk());
    CHECK(station.slotLoaded(2));
    CHECK(station.activeEks() == 2);
    CHECK(station.secureMode());

    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, ccoNonce, challenge,
                                1, 1, 2, fixture.material.nmk),
              fixture.ccoTei, cnf) ==
          av2::SetKeyStatus::NoPendingChallenge);

    const std::uint32_t newChallenge = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x60000002U,
                                newChallenge, 1, 2, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::ReplayPrn);

    const std::uint32_t challenge2 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x60000003U,
                                challenge2, 2, 1, 2, fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::ReplayPmn);
}

void testSetKeyAuthenticationRejections() {
    NetworkFixture fixture;
    const av2::NetworkMaterial otherNetwork =
        av2::deriveNetworkMaterial("other-network", av2::toBytes("salt2"),
                                   1000);
    std::uint32_t stationNonce = fixture.nonceCounter;
    av2::StationSecurity station(stationConfig(fixture, &stationNonce));
    av2::Bytes cnf;

    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000001U, 1234U,
                                1, 1, 2, fixture.material.nmk),
              fixture.ccoTei, cnf) ==
          av2::SetKeyStatus::NoPendingChallenge);

    const std::uint32_t challenge = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000002U,
                                challenge + 1U, 1, 1, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::NonceMismatch);

    const std::uint32_t challenge2 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000003U,
                                challenge2, 1, 1, 2, fixture.material.nmk),
              fixture.ccoTei + 1U, cnf) ==
          av2::SetKeyStatus::UnauthenticatedCco);

    const std::uint32_t challenge3 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(otherNetwork.nid, 0, 0x61000004U, challenge3,
                                1, 1, 2, otherNetwork.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::WrongNid);

    const std::uint32_t challenge4 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000005U,
                                challenge4, 1, 1, 2, otherNetwork.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::WrongNid);

    const std::uint32_t challenge5 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000009U,
                                challenge5, 1, 1, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::Ok);
    station.abortPendingSetKey();

    const std::uint32_t challenge6 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x6100000AU,
                                challenge6, 2, 2, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::Ok);
    station.abortPendingSetKey();

    const std::uint32_t challenge7 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000009U,
                                challenge7, 3, 3, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::ReplayNonce);

    const std::uint32_t challenge8 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000006U,
                                challenge8, 4, 4, 0x0F,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::InvalidEks);

    av2::Key128 zero{};
    const std::uint32_t challenge9 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x61000007U,
                                challenge9, 4, 4, 2, zero),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::InvalidKey);

    CHECK(!station.hasPendingSetKey());
    CHECK(station.isSlotZeroized(2));
}

void testFrameDowngradeAndTamper() {
    NetworkFixture fixture;
    const av2::Key128 nek =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 2);

    av2::FramePlane preSecure(fixture.material.nid);
    av2::Bytes plaintextFrame;
    CHECK(preSecure.sealPlaintextFrame(fixture.staTei, 1, av2::toBytes("hello"),
                                       plaintextFrame));
    av2::Bytes output;
    CHECK(preSecure.openFrame(fixture.staTei, plaintextFrame, output) ==
          av2::FrameResult::Accepted);
    CHECK(output == av2::toBytes("hello"));

    av2::FramePlane plane(fixture.material.nid);
    CHECK(plane.installKey(2, nek));
    CHECK(plane.secureMode());
    CHECK(plane.openFrame(fixture.staTei, plaintextFrame, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes frame;
    const av2::Iv iv = parseArray<16>("000102030405060708090a0b0c0d0e0f");
    CHECK(plane.sealFrame(fixture.staTei, 2, 10, av2::toBytes("payload"), iv,
                          frame));
    CHECK(plane.openFrame(fixture.staTei, frame, output) ==
          av2::FrameResult::Accepted);
    CHECK(output == av2::toBytes("payload"));
    CHECK(plane.openFrame(fixture.staTei + 2U, frame, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes eksDowngrade = frame;
    eksDowngrade[0] = 0x0F;
    CHECK(plane.openFrame(fixture.staTei + 1U, eksDowngrade, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes pksTamper = frame;
    pksTamper[1] ^= 0x01;
    CHECK(plane.openFrame(fixture.staTei + 1U, pksTamper, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes cipherTamper = frame;
    cipherTamper[21] ^= 0x01;
    CHECK(plane.openFrame(fixture.staTei + 1U, cipherTamper, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes tagTamper = frame;
    tagTamper.back() ^= 0x01;
    CHECK(plane.openFrame(fixture.staTei + 1U, tagTamper, output) ==
          av2::FrameResult::Rejected);

    CHECK(plane.openFrame(fixture.staTei, frame, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes unloaded;
    unloaded.push_back(5);
    av2::appendU32Le(unloaded, 1);
    unloaded.insert(unloaded.end(), iv.begin(), iv.end());
    unloaded.insert(unloaded.end(), 16U, 0xAA);
    unloaded.insert(unloaded.end(), 32U, 0xBB);
    CHECK(plane.openFrame(fixture.staTei, unloaded, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes zeroPks;
    zeroPks.push_back(av2::kPlaintextEks);
    av2::appendU32Le(zeroPks, 0);
    CHECK(preSecure.openFrame(fixture.staTei, zeroPks, output) ==
          av2::FrameResult::Rejected);
}

void testFramePaddingAfterAuthentication() {
    NetworkFixture fixture;
    const av2::Key128 nek =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 2);
    av2::FramePlane plane(fixture.material.nid);
    CHECK(plane.installKey(2, nek));

    const av2::Iv zeroIv{};
    const av2::Iv nonZeroIv =
        parseArray<16>("101112131415161718191a1b1c1d1e1f");
    av2::Aes128 cipher(nek);
    std::array<std::uint8_t, 16> zeroBlock{};
    std::array<std::uint8_t, 16> ciphertext{};
    cipher.encryptBlock(zeroBlock.data(), ciphertext.data());

    av2::Bytes frame;
    frame.push_back(2);
    av2::appendU32Le(frame, 1);
    frame.insert(frame.end(), nonZeroIv.begin(), nonZeroIv.end());
    frame.insert(frame.end(), ciphertext.begin(), ciphertext.end());

    av2::Bytes authInput;
    av2::appendU16Le(authInput, fixture.staTei);
    authInput.insert(authInput.end(), fixture.material.nid.begin(),
                     fixture.material.nid.end());
    authInput.push_back(2);
    av2::appendU32Le(authInput, 1);
    authInput.insert(authInput.end(), nonZeroIv.begin(), nonZeroIv.end());
    authInput.insert(authInput.end(), ciphertext.begin(), ciphertext.end());
    const av2::Digest256 authKey = av2::deriveFrameAuthKey(nek);
    const av2::Digest256 tag =
        av2::hmacSha256(authKey.data(), authKey.size(), authInput.data(),
                        authInput.size());
    frame.insert(frame.end(), tag.begin(), tag.end());

    av2::Bytes output;
    CHECK(plane.openFrame(fixture.staTei, frame, output) ==
          av2::FrameResult::Rejected);
    CHECK(output.empty());

    av2::Bytes direct;
    CHECK(av2::aes128CbcDecryptPkcs7(nek, zeroIv, ciphertext.data(),
                                     ciphertext.size(), direct) ==
          av2::CbcStatus::InvalidPadding);
}

void testPksSlidingWindow() {
    NetworkFixture fixture;
    const av2::Key128 nek =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 2);
    av2::FramePlane plane(fixture.material.nid);
    CHECK(plane.installKey(2, nek));

    const av2::Iv iv = parseArray<16>("000102030405060708090a0b0c0d0e0f");
    av2::Bytes ignored;
    CHECK(!plane.sealFrame(fixture.staTei, 2, 0, av2::toBytes("x"), iv,
                           ignored));

    auto makeFrame = [&](std::uint32_t pks) {
        av2::Bytes result;
        CHECK(plane.sealFrame(fixture.staTei, 2, pks, av2::toBytes("data"), iv,
                              result));
        return result;
    };

    const av2::Bytes one = makeFrame(1);
    const av2::Bytes two = makeFrame(2);
    const av2::Bytes three = makeFrame(3);
    const av2::Bytes seventy = makeFrame(70);
    av2::Bytes output;

    CHECK(plane.openFrame(fixture.staTei, one, output) ==
          av2::FrameResult::Accepted);
    CHECK(plane.openFrame(fixture.staTei, three, output) ==
          av2::FrameResult::Accepted);
    CHECK(plane.openFrame(fixture.staTei, two, output) ==
          av2::FrameResult::Accepted);
    CHECK(plane.openFrame(fixture.staTei, two, output) ==
          av2::FrameResult::Rejected);
    CHECK(plane.openFrame(fixture.staTei, seventy, output) ==
          av2::FrameResult::Accepted);
    CHECK(plane.openFrame(fixture.staTei, three, output) ==
          av2::FrameResult::Rejected);

    std::uint32_t pks = 0;
    CHECK(plane.allocateTxPks(fixture.staTei, 2, pks));
    CHECK(pks == 1);
    CHECK(plane.allocateTxPks(fixture.staTei, 2, pks));
    CHECK(pks == 2);
}

void testOldKeyWipe() {
    NetworkFixture fixture;
    std::uint32_t stationNonce = fixture.nonceCounter;
    av2::StationSecurity station(stationConfig(fixture, &stationNonce));
    av2::Bytes cnf;

    const std::uint32_t challenge1 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x62000001U,
                                challenge1, 1, 1, 2,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::Ok);
    CHECK(station.hasTemporaryNmk());
    CHECK(station.confirmSetKey() == av2::SetKeyStatus::Ok);
    CHECK(!station.hasTemporaryNmk());
    CHECK(station.slotLoaded(2));

    const std::uint32_t challenge2 = station.issueChallenge();
    CHECK(station.handleSetKeyRequest(
              makeSetKeyRequest(fixture.material.nid, 0, 0x62000002U,
                                challenge2, 2, 2, 3,
                                fixture.material.nmk),
              fixture.ccoTei, cnf) == av2::SetKeyStatus::Ok);
    CHECK(station.hasTemporaryNmk());
    CHECK(station.confirmSetKey() == av2::SetKeyStatus::Ok);
    CHECK(!station.hasTemporaryNmk());
    CHECK(!station.slotLoaded(2));
    CHECK(station.isSlotZeroized(2));
    CHECK(station.slotLoaded(3));
    CHECK(station.activeEks() == 3);

    const av2::Key128 oldNek =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 2);
    av2::FramePlane oldPlane(fixture.material.nid);
    CHECK(oldPlane.installKey(2, oldNek));
    av2::Bytes oldFrame;
    CHECK(oldPlane.sealFrame(fixture.staTei, 2, 1, av2::toBytes("old"),
                             av2::Iv{}, oldFrame));
    av2::Bytes output;
    CHECK(station.openFrame(fixture.staTei, oldFrame, output) ==
          av2::FrameResult::Rejected);

    av2::Bytes newFrame;
    const av2::Iv iv = parseArray<16>("00112233445566778899aabbccddeeff");
    CHECK(station.sealFrame(fixture.staTei, 3, 1, av2::toBytes("new"), iv,
                            newFrame));
    CHECK(station.openFrame(fixture.staTei, newFrame, output) ==
          av2::FrameResult::Accepted);
    CHECK(output == av2::toBytes("new"));
}

void testCcoStationIntegration() {
    NetworkFixture fixture;
    std::uint32_t stationNonce = fixture.nonceCounter;
    av2::StationSecurity station(stationConfig(fixture, &stationNonce));

    std::uint32_t ccoNonce = 0x70000000U;
    av2::CcoConfig ccoConfig;
    ccoConfig.nid = fixture.material.nid;
    ccoConfig.nmk = fixture.material.nmk;
    ccoConfig.ccoTei = fixture.ccoTei;
    ccoConfig.nonceSource = [&ccoNonce]() { return ++ccoNonce; };
    av2::CcoSecurity cco(ccoConfig);

    const std::uint32_t challenge = station.issueChallenge();
    av2::Bytes request;
    CHECK(cco.beginSetKeyRequest(fixture.staTei, challenge, av2::KeyType::Nmk,
                                 4, request) == av2::SetKeyStatus::Ok);
    av2::Bytes cnf;
    CHECK(station.handleSetKeyRequest(request, fixture.ccoTei, cnf) ==
          av2::SetKeyStatus::Ok);
    CHECK(station.confirmSetKey() == av2::SetKeyStatus::Ok);
    CHECK(cco.hasPendingSetKey(fixture.staTei));
    CHECK(cco.hasTemporaryNmk(fixture.staTei));

    av2::Bytes badCnf = cnf;
    badCnf[4] ^= 0x01;
    CHECK(cco.handleSetKeyConfirm(fixture.staTei, badCnf) ==
          av2::SetKeyStatus::NonceMismatch);
    CHECK(cco.handleSetKeyConfirm(fixture.staTei, cnf) ==
          av2::SetKeyStatus::Ok);
    CHECK(!cco.hasPendingSetKey(fixture.staTei));
    CHECK(!cco.hasTemporaryNmk(fixture.staTei));
    CHECK(cco.slotLoaded(4));
    CHECK(station.slotLoaded(4));

    CHECK(cco.handleSetKeyConfirm(fixture.staTei, cnf) ==
          av2::SetKeyStatus::NoPendingRequest);

    const av2::Iv iv = parseArray<16>("00112233445566778899aabbccddeeff");
    av2::Bytes frame;
    CHECK(cco.sealFrame(fixture.staTei, 4, 1, av2::toBytes("cco->sta"), iv,
                        frame));
    av2::Bytes output;
    CHECK(station.openFrame(fixture.staTei, frame, output) ==
          av2::FrameResult::Accepted);
    CHECK(output == av2::toBytes("cco->sta"));

    CHECK(station.sealFrame(fixture.staTei, 4, 1, av2::toBytes("sta->cco"), iv,
                            frame));
    CHECK(cco.openFrame(fixture.staTei, frame, output) ==
          av2::FrameResult::Accepted);
    CHECK(output == av2::toBytes("sta->cco"));
}

void testDirectOldSlotRemoval() {
    NetworkFixture fixture;
    const av2::Key128 oldKey =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 2);
    const av2::Key128 newKey =
        av2::deriveNek(fixture.material.nmk, fixture.material.nid, 3);
    av2::FramePlane plane(fixture.material.nid);
    CHECK(plane.installKey(2, oldKey));
    CHECK(plane.installKey(3, newKey));
    CHECK(!plane.slotLoaded(2));
    CHECK(plane.isSlotZeroized(2));
    CHECK(plane.slotLoaded(3));
    CHECK(plane.activeEks() == 3);
    plane.removeKey(3);
    CHECK(plane.isSlotZeroized(3));
    CHECK(plane.secureMode());
    CHECK(!plane.hasActiveKey());
}

}  // namespace

int main() {
    testSha256();
    testHmacSha256();
    testPbkdf2();
    testAes128();
    testAesCbc();
    testDerivation();
    testSetKeyCodec();
    testSetKeyAcceptAndReplay();
    testSetKeyAuthenticationRejections();
    testFrameDowngradeAndTamper();
    testFramePaddingAfterAuthentication();
    testPksSlidingWindow();
    testOldKeyWipe();
    testCcoStationIntegration();
    testDirectOldSlotRemoval();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << "All " << g_checks << " checks passed\n";
    return 0;
}
