#include "rfid/protocol.hpp"

#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace rfid::auth;
using rfid::aes::Aes128;
using rfid::aes::AesBlock;
using rfid::aes::AesKey;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__                       \
                      << ": " << #condition << '\n';                                              \
        }                                                                                        \
    } while (0)

#define CHECK_OK(status)                                                                         \
    do {                                                                                         \
        Status check_status_ = (status);                                                         \
        ++g_checks;                                                                              \
        if (!check_status_.ok()) {                                                               \
            ++g_failures;                                                                        \
            std::cerr << "CHECK_OK failed at " << __FILE__ << ':' << __LINE__ << ": "            \
                      << errorName(check_status_.code) << " - " << check_status_.message        \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (0)

int hexNibble(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

Bytes parseHex(const std::string& text) {
    Bytes result;
    result.reserve(text.size() / 2);
    for (std::size_t index = 0; index + 1 < text.size(); index += 2) {
        const int high = hexNibble(text[index]);
        const int low = hexNibble(text[index + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

template <std::size_t N>
std::array<std::uint8_t, N> parseHexArray(const std::string& text) {
    const Bytes bytes = parseHex(text);
    std::array<std::uint8_t, N> result{};
    CHECK(bytes.size() == N);
    for (std::size_t index = 0; index < N && index < bytes.size(); ++index) {
        result[index] = bytes[index];
    }
    return result;
}

std::string hexString(const std::uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2] = digits[data[index] >> 4];
        result[index * 2 + 1] = digits[data[index] & 0x0F];
    }
    return result;
}

template <std::size_t N>
std::string hexString(const std::array<std::uint8_t, N>& value) {
    return hexString(value.data(), N);
}

AesKey testKey() {
    return parseHexArray<16>("0123456789abcdef0123456789abcdef");
}

class TestTag {
public:
    TestTag(const AesKey& key, RandomSource& random) : key_(key), random_(random) {}

    void setProtectedBlock(std::uint16_t offset, const AesBlock& block) {
        memory_[offset] = block;
    }

    struct Exchange {
        Status status;
        CryptoResponse message;
        Bytes wire;
    };

    Exchange respond(const Bytes& commandWire) {
        Exchange exchange;
        AuthenticateCommand command;
        exchange.status = decodeAuthenticateCommand(commandWire, command);
        if (!exchange.status.ok()) {
            return exchange;
        }

        CryptoResponse response = command;
        response.protectedData.clear();

        if (command.profile == Profile::Tam1) {
            response.trnd = random_.nextTrnd16();
            exchange.status = sealDomainToken(
                key_, Profile::Tam1, response.trnd, command.iChallenge,
                command.keyId, TokenRole::TagProof, response.authenticator);
        } else if (command.profile == Profile::Tam2) {
            response.trnd = random_.nextTrnd16();
            exchange.status = sealDomainToken(
                key_, Profile::Tam2, response.trnd, command.iChallenge,
                command.keyId, TokenRole::TagProof, response.authenticator);
            if (exchange.status.ok()) {
                Bytes plaintext;
                for (std::uint8_t index = 0; index < command.memory.blockCount;
                     ++index) {
                    const std::uint16_t offset = static_cast<std::uint16_t>(
                        command.memory.offsetBlocks + index);
                    const auto found = memory_.find(offset);
                    if (found == memory_.end()) {
                        exchange.status = makeStatus(
                            Error::MemoryOutOfRange, "test tag lacks memory block");
                        break;
                    }
                    plaintext.insert(plaintext.end(), found->second.begin(),
                                      found->second.end());
                }
                if (exchange.status.ok()) {
                    response.protectedData = customCbcEncrypt(
                        key_, plaintext, Profile::Tam2, response.trnd,
                        command.iChallenge, command.keyId);
                }
            }
        } else if (command.profile == Profile::Mam1) {
            response.tChallenge = random_.nextChallenge80();
            response.trnd = random_.nextTrnd16();
            exchange.status = sealDomainToken(
                key_, Profile::Mam1, response.trnd, command.iChallenge,
                command.keyId, TokenRole::TagProof, response.authenticator);
        } else if (command.profile == Profile::Mam2) {
            std::uint16_t readerTrnd = 0;
            exchange.status = verifyDomainToken(
                key_, command.authenticator, Profile::Mam2,
                TokenRole::InterrogatorProof, command.tChallenge,
                command.keyId, readerTrnd);
            if (exchange.status.ok()) {
                response.trnd = random_.nextTrnd16();
                exchange.status = sealDomainToken(
                    key_, Profile::Mam2, response.trnd, command.iChallenge,
                    command.keyId, TokenRole::TagAcknowledgement,
                    response.authenticator);
            }
        } else {
            exchange.status = makeStatus(Error::UnsupportedProfile,
                                         "test tag received unknown profile");
        }

        if (exchange.status.ok()) {
            exchange.message = response;
            exchange.wire = encodeCryptoResponse(response);
        }
        return exchange;
    }

private:
    AesKey key_;
    RandomSource& random_;
    std::map<std::uint16_t, AesBlock> memory_;
};

Bytes makeTokenResponse(Profile profile, Step step, std::uint8_t keyId,
                        const Challenge80& iChallenge,
                        const Challenge80& tChallenge,
                        ProtectionMode protection, const MemoryDescriptor& memory,
                        const Block128& token, const Bytes& protectedData = {}) {
    CryptoResponse response{};
    response.csi = kCsiAes128;
    response.step = step;
    response.profile = profile;
    response.keyId = keyId;
    response.iChallenge = iChallenge;
    response.tChallenge = tChallenge;
    response.protection = protection;
    response.memory = memory;
    response.authenticator = token;
    response.protectedData = protectedData;
    return encodeCryptoResponse(response);
}

void test_aes128_known_answer() {
    const AesKey key = parseHexArray<16>("000102030405060708090a0b0c0d0e0f");
    const AesBlock plaintext =
        parseHexArray<16>("00112233445566778899aabbccddeeff");
    const Aes128 cipher(key);

    const AesBlock encrypted = cipher.encryptBlock(plaintext);
    CHECK(hexString(encrypted) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    CHECK(cipher.decryptBlock(encrypted) == plaintext);

    const Bytes cbcPlain = parseHex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51");
    const AesKey nistKey =
        parseHexArray<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const Aes128 nistCipher(nistKey);
    const AesBlock iv =
        parseHexArray<16>("000102030405060708090a0b0c0d0e0f");
    const Bytes cbcCipher = nistCipher.cbcEncrypt(cbcPlain, iv);
    CHECK(hexString(cbcCipher.data(), cbcCipher.size()) ==
          "7649abac8119b246cee98e9b12e9197d"
          "5086cb9b507219ee95db113a917678b2");
    CHECK(nistCipher.cbcDecrypt(cbcCipher, iv) == cbcPlain);

    const Bytes ecbCipher = cipher.ecbEncrypt(Bytes(plaintext.begin(),
                                                     plaintext.end()));
    CHECK(ecbCipher.size() == 16);
    CHECK(cipher.ecbDecrypt(ecbCipher) ==
          Bytes(plaintext.begin(), plaintext.end()));
}

void test_bit_packing_and_codec_roundtrip() {
    rfid::wire::BitWriter writer;
    writer.writeBits(1, 1);          // Step=First
    writer.writeBits(3, 2);          // Profile=MAM2
    writer.writeBits(0xA7, 8);       // KeyID
    const Bytes packed = writer.take();
    CHECK(packed.size() == 2);
    CHECK(packed[0] == 0xF4);
    CHECK(packed[1] == 0xE0);

    AuthMessage message{};
    message.step = Step::Second;
    message.profile = Profile::Mam2;
    message.keyId = 0xA7;
    message.iChallenge = parseHexArray<10>("0102030405060708090a");
    message.tChallenge = parseHexArray<10>("1112131415161718191a");
    message.protection = ProtectionMode::AesCbc;
    message.memory = MemoryDescriptor{2, 0x1234, 7};
    message.trnd = 0xBEEF;
    message.authenticator =
        parseHexArray<16>("00112233445566778899aabbccddeeff");
    message.protectedData.assign(32, 0x5A);

    const Bytes wire = encodeCryptoResponse(message);
    CHECK(wire.size() == kHeaderBytes + kBlockBytes + 32);
    CHECK(wire[0] == kCsiAes128);

    AuthMessage decoded;
    CHECK_OK(decodeCryptoResponse(wire, decoded));
    CHECK(decoded.csi == 0x00);
    CHECK(decoded.step == Step::Second);
    CHECK(decoded.profile == Profile::Mam2);
    CHECK(decoded.keyId == 0xA7);
    CHECK(decoded.iChallenge == message.iChallenge);
    CHECK(decoded.tChallenge == message.tChallenge);
    CHECK(decoded.protection == ProtectionMode::AesCbc);
    CHECK(decoded.memory.area == 2);
    CHECK(decoded.memory.offsetBlocks == 0x1234);
    CHECK(decoded.memory.blockCount == 7);
    CHECK(decoded.authenticator == message.authenticator);
    CHECK(decoded.protectedData == message.protectedData);

    Bytes truncated(wire.begin(), wire.begin() + 10);
    AuthMessage ignored;
    Status truncatedStatus = decodeCryptoResponse(truncated, ignored);
    CHECK(!truncatedStatus.ok());
    CHECK(truncatedStatus.code == Error::TruncatedFrame);

    AuthMessage badCsi = message;
    badCsi.csi = 0x01;
    const Bytes badCsiWire = encodeAuthenticateCommand(badCsi);
    Status csiStatus = decodeAuthenticateCommand(badCsiWire, ignored);
    CHECK(!csiStatus.ok());
    CHECK(csiStatus.code == Error::InvalidCsi);
}

void test_mandated_constants_and_domain_blocks() {
    CHECK(kCTam == 0x96C5U);
    CHECK(kCMam1 == 0x1D4AU);
    CHECK(kCMam2 == 0x82B5U);
    CHECK(constantForProfile(Profile::Tam1) == kCTam);
    CHECK(constantForProfile(Profile::Tam2) == kCTam);
    CHECK(constantForProfile(Profile::Mam1) == kCMam1);
    CHECK(constantForProfile(Profile::Mam2) == kCMam2);

    const Challenge80 challenge = parseHexArray<10>("FD5D8048F48DD09AAD22");
    const Block128 block = buildDomainBlock(Profile::Tam1, 0x4FA8, challenge,
                                            0x00,
                                            domainContext(Profile::Tam1,
                                                           TokenRole::TagProof));
    CHECK(block[0] == 0x96);
    CHECK(block[1] == 0xC5);
    CHECK(block[2] == 0x4F);
    CHECK(block[3] == 0xA8);
    CHECK(std::memcmp(block.data() + 4, challenge.data(), 10) == 0);
    CHECK(block[14] == 0x00);
    CHECK(block[15] == 0x01);

    const Challenge80 mamChallenge =
        parseHexArray<10>("0102030405060708090a");
    const Block128 mam1Block = buildDomainBlock(
        Profile::Mam1, 0x1122, mamChallenge, 9,
        domainContext(Profile::Mam1, TokenRole::TagProof));
    CHECK(mam1Block[0] == 0x1D);
    CHECK(mam1Block[1] == 0x4A);
    CHECK(mam1Block[2] == 0x11);
    CHECK(mam1Block[3] == 0x22);
    CHECK(mam1Block[14] == 0x09);
    CHECK(mam1Block[15] == 0x21);

    const Block128 mam2Block = buildDomainBlock(
        Profile::Mam2, 0x3344, mamChallenge, 9,
        domainContext(Profile::Mam2, TokenRole::InterrogatorProof));
    CHECK(mam2Block[0] == 0x82);
    CHECK(mam2Block[1] == 0xB5);
    CHECK(mam2Block[2] == 0x33);
    CHECK(mam2Block[3] == 0x44);
    CHECK(mam2Block[15] == 0x32);
}

void test_tam1_full_flow_and_replay() {
    ManualClock clock(1000);
    SequenceRandom readerRandom(0x1001);
    SequenceRandom tagRandom(0x1002);
    EngineConfig config;
    config.responseTimeoutMs = 1000;
    ReaderAuthEngine engine(config, readerRandom, clock);
    const AesKey key = testKey();
    engine.keyStore().putKey(1, key);
    TestTag tag(key, tagRandom);

    AuthSession session;
    Bytes commandWire;
    CHECK_OK(engine.startSession(session, commandWire, Profile::Tam1, 1));

    const TestTag::Exchange exchange = tag.respond(commandWire);
    CHECK_OK(exchange.status);
    clock.advance(5);

    VerificationReport report;
    CHECK_OK(engine.handleResponseWire(session, exchange.wire, report));
    CHECK(report.tagAuthenticated);
    CHECK(!report.mutualAuthenticated);
    CHECK(session.phase == SessionPhase::Complete);

    TokenClaim claim;
    CHECK_OK(inspectDomainToken(key, exchange.message.authenticator, claim));
    CHECK(claim.constant == kCTam);
    CHECK(claim.context ==
          domainContext(Profile::Tam1, TokenRole::TagProof));
    CHECK(claim.challenge == session.iChallenge);

    VerificationReport replayReport;
    Status replayStatus =
        engine.handleResponseWire(session, exchange.wire, replayReport);
    CHECK(!replayStatus.ok());
    CHECK(replayStatus.code == Error::ReplayDetected);

    const Challenge80 fixed = parseHexArray<10>("00112233445566778899");
    AuthSession fixedSession;
    Bytes fixedCommand;
    CHECK_OK(engine.startSession(fixedSession, fixedCommand, Profile::Tam1, 1,
                                 {}, &fixed));
    AuthSession duplicateSession;
    Bytes duplicateCommand;
    Status duplicateStatus = engine.startSession(
        duplicateSession, duplicateCommand, Profile::Tam1, 1, {}, &fixed);
    CHECK(!duplicateStatus.ok());
    CHECK(duplicateStatus.code == Error::ReplayDetected);
}

void test_tam2_encrypted_memory_and_protection_downgrade() {
    ManualClock clock(2000);
    SequenceRandom readerRandom(0x2001);
    SequenceRandom tagRandom(0x2002);
    ReaderAuthEngine engine(EngineConfig{}, readerRandom, clock);
    const AesKey key = testKey();
    const std::uint8_t keyId = 2;
    engine.keyStore().putKey(keyId, key);

    const AesBlock assetBlock0 =
        parseHexArray<16>("a1a2a3a4a5a6a7a8a9aaabacadaeaf001");
    const AesBlock assetBlock1 =
        parseHexArray<16>("b1b2b3b4b5b6b7b8b9babbbcbdbebf002");
    engine.keyStore().setProtectedBlock(keyId, 4, assetBlock0);
    engine.keyStore().setProtectedBlock(keyId, 5, assetBlock1);

    TestTag tag(key, tagRandom);
    tag.setProtectedBlock(4, assetBlock0);
    tag.setProtectedBlock(5, assetBlock1);
    const MemoryDescriptor memory{0, 4, 2};

    AuthSession session;
    Bytes commandWire;
    CHECK_OK(engine.startSession(session, commandWire, Profile::Tam2, keyId,
                                 memory));
    const TestTag::Exchange exchange = tag.respond(commandWire);
    CHECK_OK(exchange.status);
    CHECK(exchange.message.protection == ProtectionMode::AesCbc);
    CHECK(exchange.message.protectedData.size() == 32);
    clock.advance(8);

    VerificationReport report;
    CHECK_OK(engine.handleResponseWire(session, exchange.wire, report));
    CHECK(report.tagAuthenticated);
    CHECK(report.protectedMemory.size() == 32);
    CHECK(std::memcmp(report.protectedMemory.data(), assetBlock0.data(), 16) == 0);
    CHECK(std::memcmp(report.protectedMemory.data() + 16, assetBlock1.data(),
                      16) == 0);

    AuthSession downgradeSession;
    Bytes downgradeCommand;
    CHECK_OK(engine.startSession(downgradeSession, downgradeCommand,
                                 Profile::Tam2, keyId, memory));
    const TestTag::Exchange fresh = tag.respond(downgradeCommand);
    CHECK_OK(fresh.status);
    CryptoResponse downgraded = fresh.message;
    downgraded.protection = ProtectionMode::Plain;
    const Bytes downgradeWire = encodeCryptoResponse(downgraded);

    VerificationReport downgradeReport;
    Status downgradeStatus = engine.handleResponseWire(
        downgradeSession, downgradeWire, downgradeReport);
    CHECK(!downgradeStatus.ok());
    CHECK(downgradeStatus.code == Error::ProtectionDowngrade);
    CHECK(engine.failureTracker().failureCount(keyId) == 1);
}

void test_mam1_mam2_mutual_flow() {
    ManualClock clock(3000);
    SequenceRandom readerRandom(0x3001);
    SequenceRandom tagRandom(0x3002);
    EngineConfig config;
    config.responseTimeoutMs = 10000;
    ReaderAuthEngine engine(config, readerRandom, clock);
    const AesKey key = testKey();
    const std::uint8_t keyId = 3;
    engine.keyStore().putKey(keyId, key);
    TestTag tag(key, tagRandom);

    AuthSession session;
    Bytes mam1CommandWire;
    CHECK_OK(engine.startSession(session, mam1CommandWire, Profile::Mam1, keyId));

    const TestTag::Exchange mam1 = tag.respond(mam1CommandWire);
    CHECK_OK(mam1.status);
    clock.advance(10);

    VerificationReport firstReport;
    CHECK_OK(engine.handleResponseWire(session, mam1.wire, firstReport));
    CHECK(firstReport.tagAuthenticated);
    CHECK(session.phase == SessionPhase::Mam1Verified);
    CHECK(session.tChallenge == mam1.message.tChallenge);

    Bytes mam2CommandWire;
    CHECK_OK(engine.buildMutualSecondCommand(session, mam2CommandWire));
    CryptoResponse mam2Command;
    CHECK_OK(decodeAuthenticateCommand(mam2CommandWire, mam2Command));
    CHECK(mam2Command.profile == Profile::Mam2);
    CHECK(mam2Command.step == Step::Second);

    TokenClaim readerClaim;
    CHECK_OK(inspectDomainToken(key, mam2Command.authenticator, readerClaim));
    CHECK(readerClaim.constant == kCMam2);
    CHECK(readerClaim.context ==
          domainContext(Profile::Mam2, TokenRole::InterrogatorProof));
    CHECK(readerClaim.challenge == session.tChallenge);

    const TestTag::Exchange mam2 = tag.respond(mam2CommandWire);
    CHECK_OK(mam2.status);
    clock.advance(10);

    VerificationReport secondReport;
    CHECK_OK(engine.handleResponseWire(session, mam2.wire, secondReport));
    CHECK(secondReport.tagAuthenticated);
    CHECK(secondReport.interrogatorAuthenticated);
    CHECK(secondReport.mutualAuthenticated);
    CHECK(session.phase == SessionPhase::Complete);

    TokenClaim ackClaim;
    CHECK_OK(inspectDomainToken(key, mam2.message.authenticator, ackClaim));
    CHECK(ackClaim.constant == kCMam2);
    CHECK(ackClaim.context ==
          domainContext(Profile::Mam2, TokenRole::TagAcknowledgement));
    CHECK(ackClaim.challenge == session.iChallenge);

    VerificationReport replayReport;
    Status replayStatus =
        engine.handleResponseWire(session, mam1.wire, replayReport);
    CHECK(!replayStatus.ok());
    CHECK(replayStatus.code == Error::ReplayDetected);
}

void test_mam_to_tam1_downgrade_blocked() {
    ManualClock clock(4000);
    SequenceRandom readerRandom(0x4001);
    SequenceRandom tagRandom(0x4002);
    ReaderAuthEngine engine(EngineConfig{}, readerRandom, clock);
    const AesKey key = testKey();
    const std::uint8_t keyId = 4;
    engine.keyStore().putKey(keyId, key);
    TestTag tag(key, tagRandom);

    AuthSession session;
    Bytes commandWire;
    CHECK_OK(engine.startSession(session, commandWire, Profile::Mam1, keyId));

    Block128 tam1Token{};
    CHECK_OK(sealDomainToken(key, Profile::Tam1, 0x4242, session.iChallenge,
                             keyId, TokenRole::TagProof, tam1Token));
    const Bytes downgradeWire = makeTokenResponse(
        Profile::Tam1, Step::First, keyId, session.iChallenge, {},
        ProtectionMode::Plain, {}, tam1Token);

    VerificationReport report;
    Status status = engine.handleResponseWire(session, downgradeWire, report);
    CHECK(!status.ok());
    CHECK(status.code == Error::ProfileDowngrade);
    CHECK(engine.failureTracker().failureCount(keyId) == 1);

    // A downgrade after a valid MAM1 stage is also rejected before MAM2.
    AuthSession laterSession;
    Bytes laterCommand;
    CHECK_OK(engine.startSession(laterSession, laterCommand, Profile::Mam1,
                                 keyId));
    const TestTag::Exchange mam1 = tag.respond(laterCommand);
    CHECK_OK(mam1.status);
    VerificationReport mam1Report;
    CHECK_OK(engine.handleResponseWire(laterSession, mam1.wire, mam1Report));
    CHECK(laterSession.phase == SessionPhase::Mam1Verified);

    Block128 tamToken2{};
    CHECK_OK(sealDomainToken(key, Profile::Tam1, 0x4343,
                             laterSession.iChallenge, keyId,
                             TokenRole::TagProof, tamToken2));
    const Bytes lateDowngrade = makeTokenResponse(
        Profile::Tam1, Step::First, keyId, laterSession.iChallenge, {},
        ProtectionMode::Plain, {}, tamToken2);
    VerificationReport lateReport;
    Status lateStatus =
        engine.handleResponseWire(laterSession, lateDowngrade, lateReport);
    CHECK(!lateStatus.ok());
    CHECK(lateStatus.code == Error::ProfileDowngrade);
}

void test_cross_profile_constant_reflection_blocked() {
    ManualClock clock(5000);
    SequenceRandom readerRandom(0x5001);
    SequenceRandom tagRandom(0x5002);
    ReaderAuthEngine engine(EngineConfig{}, readerRandom, clock);
    const AesKey key = testKey();

    const std::uint8_t mamKeyId = 5;
    engine.keyStore().putKey(mamKeyId, key);
    AuthSession mamSession;
    Bytes mamCommand;
    CHECK_OK(engine.startSession(mamSession, mamCommand, Profile::Mam1,
                                 mamKeyId));
    Block128 reflectedTamToken{};
    CHECK_OK(sealDomainToken(key, Profile::Tam1, 0x5151,
                             mamSession.iChallenge, mamKeyId,
                             TokenRole::TagProof, reflectedTamToken));
    const Bytes reflectedIntoMam1 = makeTokenResponse(
        Profile::Mam1, Step::First, mamKeyId, mamSession.iChallenge, {},
        ProtectionMode::Plain, {}, reflectedTamToken);
    VerificationReport report;
    Status reflectionStatus = engine.handleResponseWire(
        mamSession, reflectedIntoMam1, report);
    CHECK(!reflectionStatus.ok());
    CHECK(reflectionStatus.code == Error::CrossProfileReflection);

    const std::uint8_t mam2KeyId = 6;
    engine.keyStore().putKey(mam2KeyId, key);
    TestTag tag(key, tagRandom);
    AuthSession mam2Session;
    Bytes mam1Command;
    CHECK_OK(engine.startSession(mam2Session, mam1Command, Profile::Mam1,
                                mam2KeyId));
    const TestTag::Exchange mam1 = tag.respond(mam1Command);
    CHECK_OK(mam1.status);
    VerificationReport mam1Report;
    CHECK_OK(engine.handleResponseWire(mam2Session, mam1.wire, mam1Report));
    Bytes mam2Command;
    CHECK_OK(engine.buildMutualSecondCommand(mam2Session, mam2Command));

    const Bytes reflectedMam1TokenIntoMam2 = makeTokenResponse(
        Profile::Mam2, Step::Second, mam2KeyId, mam2Session.iChallenge,
        mam2Session.tChallenge, ProtectionMode::Plain, {},
        mam1.message.authenticator);
    VerificationReport mam2Report;
    Status mam2Reflection = engine.handleResponseWire(
        mam2Session, reflectedMam1TokenIntoMam2, mam2Report);
    CHECK(!mam2Reflection.ok());
    CHECK(mam2Reflection.code == Error::CrossProfileReflection);

    const std::uint8_t tam2KeyId = 7;
    engine.keyStore().putKey(tam2KeyId, key);
    const MemoryDescriptor memory{0, 1, 1};
    AuthSession tam2Session;
    Bytes tam2Command;
    CHECK_OK(engine.startSession(tam2Session, tam2Command, Profile::Tam2,
                                tam2KeyId, memory));
    Block128 tam1ContextToken{};
    CHECK_OK(sealDomainToken(key, Profile::Tam1, 0x5252,
                             tam2Session.iChallenge, tam2KeyId,
                             TokenRole::TagProof, tam1ContextToken));
    const Bytes sameConstantDifferentProfile = makeTokenResponse(
        Profile::Tam2, Step::First, tam2KeyId, tam2Session.iChallenge, {},
        ProtectionMode::AesCbc, memory, tam1ContextToken);
    VerificationReport tam2Report;
    Status sameConstantStatus = engine.handleResponseWire(
        tam2Session, sameConstantDifferentProfile, tam2Report);
    CHECK(!sameConstantStatus.ok());
    CHECK(sameConstantStatus.code == Error::CrossProfileReflection);
}

void test_relay_delay_threshold() {
    EngineConfig config;
    config.responseTimeoutMs = 100;

    ManualClock lateClock(0);
    SequenceRandom readerRandom(0x6001);
    SequenceRandom tagRandom(0x6002);
    ReaderAuthEngine lateEngine(config, readerRandom, lateClock);
    const AesKey key = testKey();
    const std::uint8_t keyId = 8;
    lateEngine.keyStore().putKey(keyId, key);
    TestTag lateTag(key, tagRandom);

    AuthSession lateSession;
    Bytes command;
    CHECK_OK(lateEngine.startSession(lateSession, command, Profile::Tam1, keyId));
    const TestTag::Exchange response = lateTag.respond(command);
    CHECK_OK(response.status);
    lateClock.advance(101);
    VerificationReport report;
    Status lateStatus =
        lateEngine.handleResponseWire(lateSession, response.wire, report);
    CHECK(!lateStatus.ok());
    CHECK(lateStatus.code == Error::RelayDelay);

    ManualClock boundaryClock(0);
    SequenceRandom boundaryReaderRandom(0x6101);
    SequenceRandom boundaryTagRandom(0x6102);
    ReaderAuthEngine boundaryEngine(config, boundaryReaderRandom,
                                     boundaryClock);
    boundaryEngine.keyStore().putKey(keyId, key);
    TestTag boundaryTag(key, boundaryTagRandom);
    AuthSession boundarySession;
    Bytes boundaryCommand;
    CHECK_OK(boundaryEngine.startSession(boundarySession, boundaryCommand,
                                        Profile::Tam1, keyId));
    const TestTag::Exchange boundaryResponse =
        boundaryTag.respond(boundaryCommand);
    CHECK_OK(boundaryResponse.status);
    boundaryClock.advance(100);
    VerificationReport boundaryReport;
    CHECK_OK(boundaryEngine.handleResponseWire(
        boundarySession, boundaryResponse.wire, boundaryReport));
    CHECK(boundaryReport.tagAuthenticated);
}

void test_keyid_brute_force_lockout() {
    EngineConfig config;
    config.maxConsecutiveFailures = 5;
    config.keyLockoutMs = 60000;
    ManualClock clock(0);
    SequenceRandom readerRandom(0x7001);
    ReaderAuthEngine engine(config, readerRandom, clock);
    const AesKey correctKey = testKey();
    const std::uint8_t keyId = 9;
    engine.keyStore().putKey(keyId, correctKey);

    const AesKey wrongKey = parseHexArray<16>(
        "ffeeddccbbaa99887766554433221100");
    SequenceRandom cloneRandom(0x7002);
    TestTag bruteTag(wrongKey, cloneRandom);

    for (std::uint32_t attempt = 1; attempt <= 5; ++attempt) {
        AuthSession session;
        Bytes command;
        CHECK_OK(engine.startSession(session, command, Profile::Tam1, keyId));
        const TestTag::Exchange badResponse = bruteTag.respond(command);
        CHECK_OK(badResponse.status);
        VerificationReport report;
        Status status =
            engine.handleResponseWire(session, badResponse.wire, report);
        CHECK(!status.ok());
        CHECK(engine.failureTracker().failureCount(keyId) == attempt);
    }

    CHECK(engine.failureTracker().isLocked(keyId, 0));
    AuthSession lockedSession;
    Bytes lockedCommand;
    Status lockedStart = engine.startSession(
        lockedSession, lockedCommand, Profile::Tam1, keyId);
    CHECK(!lockedStart.ok());
    CHECK(lockedStart.code == Error::KeyLocked);

    engine.resetKeyFailures(keyId);
    SequenceRandom goodRandom(0x7003);
    TestTag genuineTag(correctKey, goodRandom);
    AuthSession recoveredSession;
    Bytes recoveredCommand;
    CHECK_OK(engine.startSession(recoveredSession, recoveredCommand,
                                Profile::Tam1, keyId));
    const TestTag::Exchange recoveredResponse =
        genuineTag.respond(recoveredCommand);
    CHECK_OK(recoveredResponse.status);
    VerificationReport recoveredReport;
    CHECK_OK(engine.handleResponseWire(recoveredSession,
                                       recoveredResponse.wire,
                                       recoveredReport));
    CHECK(recoveredReport.tagAuthenticated);
    CHECK(engine.failureTracker().failureCount(keyId) == 0);
}

void test_clone_and_memory_tamper_rejected() {
    ManualClock clock(8000);
    SequenceRandom readerRandom(0x8001);
    SequenceRandom cloneRandom(0x8002);
    ReaderAuthEngine engine(EngineConfig{}, readerRandom, clock);
    const AesKey key = testKey();
    const std::uint8_t cloneKeyId = 10;
    engine.keyStore().putKey(cloneKeyId, key);

    const AesKey clonedButWrongKey = parseHexArray<16>(
        "00112233445566778899aabbccddeeff");
    TestTag cloneTag(clonedButWrongKey, cloneRandom);
    AuthSession cloneSession;
    Bytes cloneCommand;
    CHECK_OK(engine.startSession(cloneSession, cloneCommand, Profile::Tam1,
                                 cloneKeyId));
    const TestTag::Exchange cloneResponse = cloneTag.respond(cloneCommand);
    CHECK_OK(cloneResponse.status);
    VerificationReport cloneReport;
    Status cloneStatus = engine.handleResponseWire(
        cloneSession, cloneResponse.wire, cloneReport);
    CHECK(!cloneStatus.ok());
    CHECK(!cloneReport.tagAuthenticated);

    const std::uint8_t memoryKeyId = 11;
    engine.keyStore().putKey(memoryKeyId, key);
    const AesBlock secretBlock =
        parseHexArray<16>("cafe0000deadbeefcafe0000deadbeef");
    engine.keyStore().setProtectedBlock(memoryKeyId, 8, secretBlock);
    SequenceRandom tagRandom(0x8003);
    TestTag genuineTag(key, tagRandom);
    genuineTag.setProtectedBlock(8, secretBlock);
    const MemoryDescriptor memory{1, 8, 1};

    AuthSession memorySession;
    Bytes memoryCommand;
    CHECK_OK(engine.startSession(memorySession, memoryCommand, Profile::Tam2,
                                 memoryKeyId, memory));
    const TestTag::Exchange memoryResponse = genuineTag.respond(memoryCommand);
    CHECK_OK(memoryResponse.status);

    CryptoResponse tampered = memoryResponse.message;
    CHECK(!tampered.protectedData.empty());
    tampered.protectedData[0] ^= 0x01U;
    const Bytes tamperedWire = encodeCryptoResponse(tampered);
    VerificationReport tamperReport;
    Status tamperStatus = engine.handleResponseWire(
        memorySession, tamperedWire, tamperReport);
    CHECK(!tamperStatus.ok());
    CHECK(tamperStatus.code == Error::MemoryVerificationFailed);
    CHECK(!tamperReport.tagAuthenticated);
}

}  // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*function)();
    };
    const TestCase tests[] = {
        {"aes128_known_answer", test_aes128_known_answer},
        {"bit_packing_and_codec_roundtrip", test_bit_packing_and_codec_roundtrip},
        {"mandated_constants_and_domain_blocks",
         test_mandated_constants_and_domain_blocks},
        {"tam1_full_flow_and_replay", test_tam1_full_flow_and_replay},
        {"tam2_encrypted_memory_and_protection_downgrade",
         test_tam2_encrypted_memory_and_protection_downgrade},
        {"mam1_mam2_mutual_flow", test_mam1_mam2_mutual_flow},
        {"mam_to_tam1_downgrade_blocked", test_mam_to_tam1_downgrade_blocked},
        {"cross_profile_constant_reflection_blocked",
         test_cross_profile_constant_reflection_blocked},
        {"relay_delay_threshold", test_relay_delay_threshold},
        {"keyid_brute_force_lockout", test_keyid_brute_force_lockout},
        {"clone_and_memory_tamper_rejected",
         test_clone_and_memory_tamper_rejected},
    };

    for (const TestCase& test : tests) {
        std::cout << "[RUN ] " << test.name << '\n';
        test.function();
        std::cout << "[PASS] " << test.name << '\n';
    }

    std::cout << "\nChecks: " << g_checks << ", failures: " << g_failures << '\n';
    return g_failures == 0 ? 0 : 1;
}
