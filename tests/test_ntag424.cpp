#include "ntag424/aes128.hpp"
#include "ntag424/cmac.hpp"
#include "ntag424/sdm.hpp"
#include "ntag424/state_machine.hpp"

#include <chrono>
#include <iostream>
#include <memory>
#include <string>

using namespace ntag424;

namespace {

int g_failures = 0;

std::ostream& operator<<(std::ostream& stream, const AuthStatus& status) {
    return stream << authStatusName(status);
}

#define NTAG_CHECK(condition)                                                                      \
    do {                                                                                           \
        if (!(condition)) {                                                                       \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition      \
                      << '\n';                                                                     \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (false)

#define NTAG_CHECK_EQ(actual, expected)                                                            \
    do {                                                                                           \
        const auto actualValue = (actual);                                                         \
        const auto expectedValue = (expected);                                                     \
        if (!(actualValue == expectedValue)) {                                                     \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__                      \
                      << ": actual=" << actualValue << " expected=" << expectedValue << '\n';       \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (false)

Bytes hex(const char* text) {
    return hexDecode(text);
}

Bytes asciiBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

std::array<Byte, kCounterSize> littleEndianCounter(std::uint32_t value) {
    return {static_cast<Byte>(value & 0xFFU),
            static_cast<Byte>((value >> 8) & 0xFFU),
            static_cast<Byte>((value >> 16) & 0xFFU)};
}

struct ManualClock {
    TimePoint now = TimePoint{} + std::chrono::seconds(1'000'000);
    Clock callable() {
        return [this] { return now; };
    }
    void advance(std::chrono::seconds amount) {
        now += amount;
    }
};

struct SimulatedTag {
    Bytes uid = hex("04DE5F1EACC040");
    Bytes metaKey = Bytes(kAes128KeySize, 0);
    Bytes fileKey = Bytes(kAes128KeySize, 0);
    Bytes padding = hex("DA5CF60941");
    Bytes macInput = asciiBytes("rfid-gateway.example/tap?session=unit-test");
    CmacTruncation truncation = CmacTruncation::NxpEvenIndexedBytes;

    SdmTapSubmission makeTap(std::uint32_t counter, const Bytes& input = Bytes{},
                             CmacTruncation mode = CmacTruncation::NxpEvenIndexedBytes) {
        const Bytes& signedInput = input.empty() ? macInput : input;
        PiccData picc;
        picc.dataTag = kStandardPiccDataTag;
        picc.uid = uid;
        picc.counterBytes = littleEndianCounter(counter);
        picc.randomPadding = padding;

        SdmTapSubmission tap;
        tap.uid = uid;
        tap.piccCiphertext = sealPiccData(picc, metaKey);
        tap.macInput = signedInput;
        tap.truncation = mode;
        tap.providedTag = computeSdmTag(fileKey, uid, picc.counterBytes,
                                        signedInput, mode);
        return tap;
    }

    SdmTapSubmission corruptTag(SdmTapSubmission tap) const {
        tap.providedTag[0] ^= 0x01U;
        return tap;
    }
};

void testAesKnownVector() {
    const Aes128 aes(hex("000102030405060708090A0B0C0D0E0F"));
    const Bytes plaintext = hex("00112233445566778899AABBCCDDEEFF");
    const Bytes ciphertext = hex("69C4E0D86A7B0430D8CDB78070B4C55A");
    NTAG_CHECK_EQ(hexEncode(aes.encryptBlock(plaintext)), "69C4E0D86A7B0430D8CDB78070B4C55A");
    NTAG_CHECK_EQ(hexEncode(aes.decryptBlock(ciphertext)),
                  "00112233445566778899AABBCCDDEEFF");
}

void testCmacRfcVectors() {
    const Bytes key = hex("2B7E151628AED2A6ABF7158809CF4F3C");
    NTAG_CHECK_EQ(hexEncode(aesCmac(key, Bytes{})),
                  "BB1D6929E95937287FA37D129B756746");
    const Bytes message = hex("6BC1BEE22E409F96E93D7E117393172A");
    NTAG_CHECK_EQ(hexEncode(aesCmac(key, message)),
                  "070A16B46B4D4144F79BDD9DD04A287C");
}

void testNxpOfficialVectors() {
    const Bytes zeroKey(kAes128KeySize, 0);
    const Bytes officialCiphertext = hex("EF963FF7828658A599F3041510671E88");
    const PiccData picc = unsealPiccData(officialCiphertext, zeroKey);

    NTAG_CHECK_EQ(hexEncode(picc.uid), "04DE5F1EACC040");
    NTAG_CHECK_EQ(hexEncode(picc.counterBytes), "3D0000");
    NTAG_CHECK_EQ(picc.counterValue(), 61U);
    NTAG_CHECK_EQ(hexEncode(picc.randomPadding), "DA5CF60941");
    NTAG_CHECK_EQ(hexEncode(sealPiccData(picc, zeroKey)),
                  "EF963FF7828658A599F3041510671E88");

    NTAG_CHECK_EQ(hexEncode(deriveSdmMacKey(zeroKey, picc.uid, picc.counterBytes)),
                  "3FB5F6E3A807A03D5E3570ACE393776F");

    const Bytes officialFullMac = hex("E194C7EE12D9F7EE8A65C8331B704386");
    NTAG_CHECK_EQ(hexEncode(truncateCmacTag(officialFullMac)),
                  "94EED9EE65337086");

    const Bytes secondUid = hex("04958CAA5C5E80");
    const auto secondCounter = littleEndianCounter(1);
    NTAG_CHECK_EQ(hexEncode(deriveSdmEncKey(zeroKey, secondUid, secondCounter)),
                  "8097D73344D53F963B09E23E03B62336");

    const PiccData secondPicc =
        unsealPiccData(hex("FD91EC264309878BE6345CBE53BADF40"), zeroKey);
    NTAG_CHECK_EQ(hexEncode(secondPicc.uid), "04958CAA5C5E80");
    NTAG_CHECK_EQ(hexEncode(secondPicc.counterBytes), "080000");
    NTAG_CHECK_EQ(secondPicc.counterValue(), 8U);
}

void testConstantTimeAndUrlCodec() {
    const Bytes left = hex("0102030405060708");
    const Bytes right = hex("0102030405060708");
    const Bytes different = hex("0102030405060709");
    NTAG_CHECK(constantTimeEqual(left, right));
    NTAG_CHECK(!constantTimeEqual(left, different));
    NTAG_CHECK(!constantTimeEqual(left, Bytes(7, 1)));

    const std::string url =
        "https://ntag.nxp.com/424?e=EF963FF7828658A599F3041510671E88"
        "&c=94EED9EE65337086";
    const ParsedSdmUrl parsed = parseEncryptedSdmUrl(url);
    NTAG_CHECK_EQ(hexEncode(parsed.piccCiphertext),
                  "EF963FF7828658A599F3041510671E88");
    NTAG_CHECK_EQ(hexEncode(parsed.providedTag), "94EED9EE65337086");
    NTAG_CHECK_EQ(parsed.piccParameterName, std::string("e"));
    NTAG_CHECK_EQ(parsed.macParameterName, std::string("c"));

    const Bytes prefix = macInputPrefixBeforeTag(url, "94EED9EE65337086");
    NTAG_CHECK_EQ(prefix.size(), 62U);
    const std::string prefixText(prefix.begin(), prefix.end());
    NTAG_CHECK(prefixText.size() >= 3 &&
               prefixText.compare(prefixText.size() - 3, 3, "&c=") == 0);
}

void testHappyPathAndCounterGuards() {
    ManualClock clock;
    SimulatedTag tag;
    TagAuthStateMachine machine(TagKeys{tag.metaKey, tag.fileKey}, AuthPolicy{},
                                clock.callable());

    for (std::uint32_t counter = 1; counter <= 3; ++counter) {
        const SdmTapSubmission tap = tag.makeTap(counter);
        const VerificationResult result = machine.verify(tap);
        NTAG_CHECK(result.accepted);
        NTAG_CHECK_EQ(result.status, AuthStatus::Accepted);
        NTAG_CHECK_EQ(result.counter, counter);
    }
    NTAG_CHECK_EQ(machine.snapshot().acceptedTaps, 3U);
    NTAG_CHECK_EQ(machine.snapshot().lastCounter, 3U);

    const SdmTapSubmission replay = tag.makeTap(3);
    VerificationResult replayResult = machine.verify(replay);
    NTAG_CHECK_EQ(replayResult.status, AuthStatus::DuplicateSubmission);

    const SdmTapSubmission olderCounter = tag.makeTap(2);
    VerificationResult olderResult = machine.verify(olderCounter);
    NTAG_CHECK_EQ(olderResult.status, AuthStatus::CounterRollback);

    const SdmTapSubmission rollback = tag.makeTap(1);
    VerificationResult rollbackResult = machine.verify(rollback);
    NTAG_CHECK_EQ(rollbackResult.status, AuthStatus::CounterRollback);

    const SdmTapSubmission forward = tag.makeTap(100);
    VerificationResult forwardResult = machine.verify(forward);
    NTAG_CHECK(forwardResult.accepted);
    NTAG_CHECK_EQ(machine.snapshot().lastCounter, 100U);

    TagAuthStateMachine restoredMachine(TagKeys{tag.metaKey, tag.fileKey}, AuthPolicy{},
                                        clock.callable());
    restoredMachine.restore(machine.snapshot());
    NTAG_CHECK_EQ(restoredMachine.snapshot().lastCounter, 100U);
    NTAG_CHECK_EQ(restoredMachine.verify(tag.makeTap(100)).status,
                  AuthStatus::DuplicateSubmission);
}

void testCounterExhaustion() {
    ManualClock clock;
    SimulatedTag tag;
    AuthPolicy policy;
    policy.maxConsecutiveFailures = 100;
    policy.counterLimit = 9;
    TagAuthStateMachine machine(TagKeys{tag.metaKey, tag.fileKey}, policy,
                                clock.callable());

    for (std::uint32_t counter = 1; counter <= 9; ++counter) {
        NTAG_CHECK(machine.verify(tag.makeTap(counter)).accepted);
    }
    NTAG_CHECK(machine.snapshot().exhausted);
    const VerificationResult exhausted = machine.verify(tag.makeTap(10));
    NTAG_CHECK_EQ(exhausted.status, AuthStatus::CounterExhausted);

    AuthPolicy quotaPolicy;
    quotaPolicy.maxConsecutiveFailures = 100;
    quotaPolicy.maxAcceptedTaps = 2;
    TagAuthStateMachine quotaMachine(TagKeys{tag.metaKey, tag.fileKey}, quotaPolicy,
                                      clock.callable());
    NTAG_CHECK(quotaMachine.verify(tag.makeTap(1)).accepted);
    NTAG_CHECK(quotaMachine.verify(tag.makeTap(2)).accepted);
    NTAG_CHECK_EQ(quotaMachine.verify(tag.makeTap(3)).status,
                  AuthStatus::CounterExhausted);
}

void testBruteForceFreeze() {
    ManualClock clock;
    SimulatedTag tag;
    AuthPolicy policy;
    policy.maxConsecutiveFailures = 3;
    policy.freezeDuration = std::chrono::seconds(60);
    TagAuthStateMachine machine(TagKeys{tag.metaKey, tag.fileKey}, policy,
                                clock.callable());

    for (int attempt = 1; attempt <= 3; ++attempt) {
        const SdmTapSubmission bad = tag.corruptTag(tag.makeTap(1));
        const VerificationResult result = machine.verify(bad);
        NTAG_CHECK_EQ(result.status, AuthStatus::MacMismatch);
        NTAG_CHECK_EQ(result.state.consecutiveFailures,
                      static_cast<std::uint32_t>(attempt));
    }
    NTAG_CHECK(machine.snapshot().frozen);

    clock.advance(std::chrono::seconds(30));
    const VerificationResult frozenAttempt = machine.verify(tag.makeTap(1));
    NTAG_CHECK_EQ(frozenAttempt.status, AuthStatus::Frozen);
    NTAG_CHECK_EQ(machine.snapshot().consecutiveFailures, 3U);

    clock.advance(std::chrono::seconds(31));
    const VerificationResult recovered = machine.verify(tag.makeTap(1));
    NTAG_CHECK(recovered.accepted);
    NTAG_CHECK_EQ(machine.snapshot().consecutiveFailures, 0U);
    NTAG_CHECK(!machine.snapshot().frozen);
}

void testUidAndCiphertextValidation() {
    ManualClock clock;
    SimulatedTag tag;
    TagAuthStateMachine machine(TagKeys{tag.metaKey, tag.fileKey}, AuthPolicy{},
                                clock.callable());

    SdmTapSubmission wrongUid = tag.makeTap(1);
    wrongUid.uid = hex("04000000000000");
    NTAG_CHECK_EQ(machine.verify(wrongUid).status, AuthStatus::UidMismatch);

    SdmTapSubmission badCipher = tag.makeTap(2);
    badCipher.piccCiphertext[0] ^= 0xFFU;
    NTAG_CHECK_EQ(machine.verify(badCipher).status, AuthStatus::BadPiccData);

    SdmTapSubmission malformed = tag.makeTap(3);
    malformed.providedTag.resize(7);
    NTAG_CHECK_EQ(machine.verify(malformed).status, AuthStatus::InvalidInput);
}

void testServiceAndKeyProviders() {
    ManualClock clock;
    SimulatedTag tag;
    auto provider = std::make_shared<InMemoryTagKeyProvider>();
    provider->registerHexKeys(hexEncode(tag.uid),
                              hexEncode(tag.metaKey),
                              hexEncode(tag.fileKey));
    Ntag424AuthService service(provider, AuthPolicy{}, clock.callable());

    const SdmTapSubmission first = tag.makeTap(1);
    NTAG_CHECK(service.verify(first).accepted);
    NTAG_CHECK_EQ(service.snapshot(tag.uid).acceptedTaps, 1U);
    NTAG_CHECK_EQ(service.verify(first).status, AuthStatus::DuplicateSubmission);

    SdmTapSubmission unknown = tag.makeTap(1);
    unknown.uid = hex("04112233445566");
    NTAG_CHECK_EQ(service.verify(unknown).status, AuthStatus::UnknownTag);

    const Bytes masterKey(kAes128KeySize, 0x5A);
    auto diversified = std::make_shared<DiversifiedTagKeyProvider>(masterKey);
    TagKeys derivedKeys;
    NTAG_CHECK(diversified->resolveTagKeys(tag.uid, derivedKeys));
    NTAG_CHECK_EQ(derivedKeys.metaReadKey.size(), kAes128KeySize);
    NTAG_CHECK_EQ(derivedKeys.fileReadKey.size(), kAes128KeySize);

    Ntag424AuthService diversifiedService(diversified, AuthPolicy{}, clock.callable());
    SimulatedTag diversifiedTag;
    diversifiedTag.metaKey = derivedKeys.metaReadKey;
    diversifiedTag.fileKey = derivedKeys.fileReadKey;
    NTAG_CHECK(diversifiedService.verify(diversifiedTag.makeTap(7)).accepted);
}

} // namespace

int main() {
    testAesKnownVector();
    testCmacRfcVectors();
    testNxpOfficialVectors();
    testConstantTimeAndUrlCodec();
    testHappyPathAndCounterGuards();
    testCounterExhaustion();
    testBruteForceFreeze();
    testUidAndCiphertextValidation();
    testServiceAndKeyProviders();

    if (g_failures == 0) {
        std::cout << "all NTAG 424 DNA state-machine tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed\n";
    return 1;
}
