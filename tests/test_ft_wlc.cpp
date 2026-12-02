#include "ft_wlc/ft_wlc.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ft_wlc;

namespace {

int g_checkCount = 0;
int g_failureCount = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                           \
        ++g_checkCount;                                                                            \
        if (!(condition)) {                                                                        \
            ++g_failureCount;                                                                      \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition      \
                      << '\n';                                                                     \
        }                                                                                          \
    } while (0)

#define CHECK_OK(status)                                                                           \
    do {                                                                                           \
        Status checkStatus_ = (status);                                                            \
        ++g_checkCount;                                                                            \
        if (!checkStatus_) {                                                                       \
            ++g_failureCount;                                                                      \
            std::cerr << "STATUS failed at " << __FILE__ << ':' << __LINE__ << ": "               \
                      << errorCodeName(checkStatus_.code) << " - " << checkStatus_.message << '\n'; \
        }                                                                                          \
    } while (0)

Bytes textBytes(const char* text) {
    return Bytes(reinterpret_cast<const Byte*>(text),
                 reinterpret_cast<const Byte*>(text) + std::strlen(text));
}

Bytes patternBytes(Byte value, std::size_t length) {
    return Bytes(length, value);
}

void appendU16Le(Bytes& output, std::uint16_t value) {
    output.push_back(static_cast<Byte>(value & 0xffU));
    output.push_back(static_cast<Byte>((value >> 8) & 0xffU));
}

Bytes akmSuite(Byte type) {
    return Bytes{kAkmSuiteOui0, kAkmSuiteOui1, kAkmSuiteOui2, type};
}

void appendSuite(Bytes& output, Byte type) {
    const Bytes suite = akmSuite(type);
    output.insert(output.end(), suite.begin(), suite.end());
}

Bytes buildRsne(const Bytes& pmkid, Byte akmType = kAkmTypeFt8021X) {
    Bytes payload;
    appendU16Le(payload, 1);  // RSN version
    appendSuite(payload, 4);  // Group CCMP
    appendU16Le(payload, 1);
    appendSuite(payload, 4);  // Pairwise CCMP
    appendU16Le(payload, 1);
    appendSuite(payload, akmType);
    appendU16Le(payload, 0x000c);  // RSN capabilities
    if (!pmkid.empty()) {
        appendU16Le(payload, 1);
        payload.insert(payload.end(), pmkid.begin(), pmkid.end());
    }
    return encodeIe(kIeIdRsne, payload);
}

Bytes buildMdie(const Bytes& mdid, Byte capabilityPolicy = 0x00) {
    if (mdid.size() != kMdIdLength) throw std::invalid_argument("MDID must be two bytes");
    Bytes payload = mdid;
    payload.push_back(capabilityPolicy);
    return encodeIe(kIeIdMdie, payload);
}

struct FtieOptions {
    Byte protectedElementCount = 3;
    Byte rsnExtension = 0;
    Bytes mic = Bytes(kMicLength, 0);
    Bytes anonce = patternBytes(0xb2, kNonceLength);
    Bytes snonce = patternBytes(0xa1, kNonceLength);
    Bytes r0khId = Bytes{0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    Bytes r1khId = Bytes{0x00, 0x66, 0x77, 0x88, 0x99, 0xaa};
    bool includeR1KhId = true;
    bool includeR0KhId = true;
    Bytes gtk;
    Bytes igtk;
};

Bytes appendFtieSubElement(Bytes& payload, Byte type, const Bytes& data) {
    if (data.size() > 0xffU) throw std::invalid_argument("FTIE sub-element too long");
    payload.push_back(type);
    payload.push_back(static_cast<Byte>(data.size()));
    payload.insert(payload.end(), data.begin(), data.end());
    return payload;
}

Bytes buildFtie(const FtieOptions& options) {
    if (options.mic.size() != kMicLength || options.anonce.size() != kNonceLength ||
        options.snonce.size() != kNonceLength) {
        throw std::invalid_argument("FTIE fixed field has invalid length");
    }
    Bytes payload;
    payload.reserve(kFtieFixedLength + 32);
    // Little-endian MIC Control: wire byte 0 is the low numeric byte, while
    // wire byte 1 is the high byte containing the protected element count.
    payload.push_back(options.rsnExtension);
    payload.push_back(options.protectedElementCount);
    payload.insert(payload.end(), options.mic.begin(), options.mic.end());
    payload.insert(payload.end(), options.anonce.begin(), options.anonce.end());
    payload.insert(payload.end(), options.snonce.begin(), options.snonce.end());

    if (options.includeR1KhId) {
        appendFtieSubElement(payload, static_cast<Byte>(FtSubElementId::R1KhId), options.r1khId);
    }
    if (!options.gtk.empty()) {
        appendFtieSubElement(payload, static_cast<Byte>(FtSubElementId::Gtk), options.gtk);
    }
    if (options.includeR0KhId) {
        appendFtieSubElement(payload, static_cast<Byte>(FtSubElementId::R0KhId), options.r0khId);
    }
    if (!options.igtk.empty()) {
        appendFtieSubElement(payload, static_cast<Byte>(FtSubElementId::Igtk), options.igtk);
    }
    return encodeIe(kIeIdFtie, payload);
}

Bytes buildManagementFrame(FtMessageKind kind,
                          const MacAddress& staMac,
                          const MacAddress& targetBssid,
                          const Bytes& ieSequence) {
    const bool response = kind == FtMessageKind::AuthResponse ||
                          kind == FtMessageKind::ReassociationResponse;
    const Byte subtype = kind == FtMessageKind::AuthRequest || kind == FtMessageKind::AuthResponse
                             ? 11
                             : (kind == FtMessageKind::ReassociationRequest ? 2 : 3);

    Bytes frame;
    frame.reserve(24 + 16 + ieSequence.size());
    frame.push_back(static_cast<Byte>(subtype << 4));
    frame.push_back(0x00);  // Frame Control high byte.
    appendU16Le(frame, 0);   // Duration.

    const MacAddress& address1 = response ? staMac : targetBssid;
    const MacAddress& address2 = response ? targetBssid : staMac;
    for (Byte value : address1.octets) frame.push_back(value);
    for (Byte value : address2.octets) frame.push_back(value);
    for (Byte value : targetBssid.octets) frame.push_back(value);
    appendU16Le(frame, 0);  // Sequence Control.

    Bytes body;
    if (kind == FtMessageKind::AuthRequest || kind == FtMessageKind::AuthResponse) {
        appendU16Le(body, 2);  // Authentication algorithm: Fast BSS Transition.
        appendU16Le(body, kind == FtMessageKind::AuthRequest ? 1 : 2);
        appendU16Le(body, 0);   // Status code: success.
    } else if (kind == FtMessageKind::ReassociationRequest) {
        appendU16Le(body, 0x0001);  // Capability information.
        appendU16Le(body, 10);      // Listen interval.
        for (Byte value : targetBssid.octets) body.push_back(value);  // Current AP address.
    } else {
        appendU16Le(body, 0x0001);  // Capability information.
        appendU16Le(body, 0);       // Status code.
        appendU16Le(body, 0x0001);  // AID.
    }
    frame.insert(frame.end(), body.begin(), body.end());
    frame.insert(frame.end(), ieSequence.begin(), ieSequence.end());
    return frame;
}

const MacAddress kStaMac = parseMacAddress("02:11:22:33:44:55");
const MacAddress kApMac = parseMacAddress("02:66:77:88:99:aa");
const Bytes kRootKey = hexDecode(
    "000102030405060708090a0b0c0d0e0f"
    "101112131415161718191a1b1c1d1e1f");
const Bytes kSsid = textBytes("ft-lab");
const Bytes kMdid = Bytes{0x12, 0x34};
const Bytes kR0KhId = Bytes{0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
const Bytes kR1KhId = Bytes{0x00, 0x66, 0x77, 0x88, 0x99, 0xaa};
const Bytes kSNonce = patternBytes(0xa1, kNonceLength);
const Bytes kANonce = patternBytes(0xb2, kNonceLength);

FtVerifierConfig makeConfig() {
    FtVerifierConfig config;
    config.hmac = builtinHmacSha256Callback();
    config.rootKey = kRootKey;
    config.ssid = kSsid;
    return config;
}

FtDomainBinding makeBinding(const Bytes& mdid = kMdid,
                            const Bytes& snonce = kSNonce,
                            const Bytes& anonce = kANonce) {
    FtDomainBinding binding;
    binding.rootKey = kRootKey;
    binding.ssid = kSsid;
    binding.mdid = mdid;
    binding.r0khId = kR0KhId;
    binding.r1khId = kR1KhId;
    binding.staMac = kStaMac;
    binding.apMac = kApMac;
    binding.snonce = snonce;
    binding.anonce = anonce;
    binding.ptkLength = 48;
    return binding;
}

struct BuiltStage {
    FtMessageKind kind = FtMessageKind::AuthRequest;
    Byte micSequence = 4;
    Bytes rsne;
    Bytes mdie;
    Bytes ftieZeroMic;
    Bytes ftie;
    Bytes ieBlob;
    Bytes frame;
    Bytes mic;
};

struct LegalFixture {
    FtVerifierConfig config;
    FtDomainBinding binding;
    FtKeySet keys;
    FtRoamingVerifier verifier;
    std::vector<Bytes> frames;

    LegalFixture() : config(makeConfig()), binding(makeBinding()), verifier(config) {
        FtKeyEngine engine(config.hmac);
        Status status = engine.deriveAll(binding, keys);
        if (!status) throw std::runtime_error("failed to derive legal FT keys: " + status.message);
    }

    BuiltStage buildStage(FtMessageKind kind,
                          const Bytes* pmkidOverride = nullptr,
                          MicAlgorithm micAlgorithm = MicAlgorithm::AesCmac128) {
        BuiltStage built;
        built.kind = kind;
        built.micSequence = ftMicSequenceForStage(ftMessageStageIndex(kind));
        const Bytes& expectedPmkid =
            kind == FtMessageKind::AuthRequest ? keys.pmkr0Name : keys.pmkr1Name;
        const Bytes& pmkid = pmkidOverride == nullptr ? expectedPmkid : *pmkidOverride;

        built.rsne = buildRsne(pmkid, kAkmTypeFt8021X);
        built.mdie = buildMdie(binding.mdid);

        FtieOptions options;
        options.protectedElementCount = 3;
        options.anonce = binding.anonce;
        options.snonce = binding.snonce;
        options.r0khId = binding.r0khId;
        options.r1khId = binding.r1khId;
        built.ftieZeroMic = buildFtie(options);

        FtMicInput micInput;
        micInput.sta = binding.staMac;
        micInput.ap = binding.apMac;
        micInput.transactionSequence = built.micSequence;
        micInput.rsneIe = ByteView(built.rsne);
        micInput.mdieIe = ByteView(built.mdie);
        micInput.ftieIe = ByteView(built.ftieZeroMic);
        built.mic = computeFtMic(micAlgorithm, ByteView(keys.kck), micInput);

        options.mic = built.mic;
        built.ftie = buildFtie(options);
        built.ieBlob = concatBytes({ByteView(built.rsne), ByteView(built.mdie), ByteView(built.ftie)});
        built.frame = buildManagementFrame(kind, binding.staMac, binding.apMac, built.ieBlob);
        return built;
    }

    Status runAll() {
        const FtMessageKind kinds[4] = {
            FtMessageKind::AuthRequest,
            FtMessageKind::AuthResponse,
            FtMessageKind::ReassociationRequest,
            FtMessageKind::ReassociationResponse};
        const FtHandshakeStage expectedStages[4] = {
            FtHandshakeStage::AuthRequestReceived,
            FtHandshakeStage::AuthResponseReceived,
            FtHandshakeStage::ReassociationRequestReceived,
            FtHandshakeStage::Complete};

        for (int i = 0; i < 4; ++i) {
            BuiltStage built = buildStage(kinds[i]);
            frames.push_back(built.frame);

            FtFrameInput input;
            input.rawFrame = ByteView(built.frame);
            FtVerificationReport report;
            Status status = verifier.process(input, report);
            if (!status) {
                std::cerr << "Legal stage " << i << " failed: " << errorCodeName(status.code)
                          << " - " << status.message << '\n';
                return status;
            }
            CHECK(report.micVerified);
            CHECK(report.pmkNameVerified);
            CHECK(report.stageAfter == expectedStages[i]);
            CHECK(report.identity.mdid == kMdid);
            CHECK(report.identity.r0khId == kR0KhId);
            CHECK(report.identity.r1khId == kR1KhId);
        }
        return okStatus();
    }
};

void testCryptoVectors() {
    CHECK(hexEncode(sha256(ByteView(textBytes("abc")))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const Bytes hmac = hmacSha256(ByteView(Bytes(20, 0x0b)), ByteView(textBytes("Hi There")));
    CHECK(hexEncode(hmac) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    const Bytes cmacKey = hexDecode("2b7e151628aed2a6abf7158809cf4f3c");
    CHECK(hexEncode(aes128Cmac(ByteView(cmacKey), ByteView(Bytes{}))) ==
          "bb1d6929e95937287fa37d129b756746");

    const Bytes block16 = hexDecode("6bc1bee22e409f96e93d7e117393172a");
    CHECK(hexEncode(aes128Cmac(ByteView(cmacKey), ByteView(block16))) ==
          "070a16b46b4d4144f79bdd9dd04a287c");

    const Bytes block40 = hexDecode(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    CHECK(hexEncode(aes128Cmac(ByteView(cmacKey), ByteView(block40))) ==
          "dfa66747de9ae63030ca32611497c827");
}

void testKdfCallbackEncoding() {
    std::vector<Bytes> recordedMessages;
    const Bytes expectedCallbackKey{0x01, 0x02, 0x03};
    HmacSha256Callback mockHmac = [&](const Bytes& key, const Bytes& message) -> Bytes {
        CHECK(key == expectedCallbackKey);
        recordedMessages.push_back(message);
        return Bytes(32, 0x00);
    };

    Bytes output;
    Status status = kdfHashLength(mockHmac, ByteView(Bytes{0x01, 0x02, 0x03}),
                                  ByteView(textBytes("kdf")), ByteView(textBytes("ctx")),
                                  48, output);
    CHECK_OK(status);
    CHECK(output.size() == 48);
    CHECK(recordedMessages.size() == 2);
    if (recordedMessages.size() == 2) {
        const Bytes& first = recordedMessages[0];
        CHECK(first.size() == 11);
        CHECK(first[0] == 0x01);
        CHECK(first[1] == 0x00);
        CHECK(std::equal(first.begin() + 2, first.begin() + 5, textBytes("kdf").begin()));
        CHECK(first[5] == 0x00);
        CHECK(std::equal(first.begin() + 6, first.begin() + 9, textBytes("ctx").begin()));
        CHECK(first[9] == 0x80);  // 384 output bits, little-endian.
        CHECK(first[10] == 0x01);
        CHECK(recordedMessages[1][0] == 0x02);
        CHECK(recordedMessages[1][1] == 0x00);
    }
}

void testKeyEngineUsesInjectedCallback() {
    int callbackCalls = 0;
    HmacSha256Callback countingCallback = [&](const Bytes& key, const Bytes& message) {
        ++callbackCalls;
        return hmacSha256(ByteView(key), ByteView(message));
    };

    FtKeyEngine injectedEngine(countingCallback);
    FtDomainBinding binding = makeBinding();
    FtKeySet injectedKeys;
    CHECK_OK(injectedEngine.deriveAll(binding, injectedKeys));

    FtKeyEngine builtinEngine(builtinHmacSha256Callback());
    FtKeySet builtinKeys;
    CHECK_OK(builtinEngine.deriveAll(binding, builtinKeys));

    // PMK-R0(1) + PMKR0Name(1) + PMK-R1(1) + PMKR1Name(1) + PTK(48 bytes, 2 blocks).
    CHECK(callbackCalls == 6);
    CHECK(injectedKeys.pmkR0 == builtinKeys.pmkR0);
    CHECK(injectedKeys.pmkr0Name == builtinKeys.pmkr0Name);
    CHECK(injectedKeys.pmkR1 == builtinKeys.pmkR1);
    CHECK(injectedKeys.pmkr1Name == builtinKeys.pmkr1Name);
    CHECK(injectedKeys.ptk == builtinKeys.ptk);
    CHECK(injectedKeys.kck.size() == 16);
    CHECK(injectedKeys.kek.size() == 16);
    CHECK(injectedKeys.tk.size() == 16);
}

void testIeAndFrameParsing() {
    LegalFixture fixture;
    BuiltStage built = fixture.buildStage(FtMessageKind::AuthRequest);

    IeSequence sequence;
    CHECK_OK(parseIeSequence(ByteView(built.ieBlob), sequence));
    FtElements elements;
    CHECK_OK(parseFtElements(sequence, elements));
    CHECK(elements.rsne.usesFt8021X());
    CHECK(elements.mdie.mdid == kMdid);
    CHECK(elements.ftie.protectedElementCount == 3);
    CHECK(elements.ftie.micControl == 0x0300);
    CHECK(elements.ftie.anonce == kANonce);
    CHECK(elements.ftie.snonce == kSNonce);
    CHECK(elements.ftie.r0khId() != nullptr && *elements.ftie.r0khId() == kR0KhId);
    CHECK(elements.ftie.r1khId() != nullptr && *elements.ftie.r1khId() == kR1KhId);
    CHECK_OK(validateMicElementCount(elements.ftie));

    MgmtFrameInfo frame;
    CHECK_OK(parseManagementFrame(ByteView(built.frame), frame));
    CHECK(frame.kind == MgmtFrameKind::AuthenticationRequest);
    CHECK(frame.authAlgorithm == 2);
    CHECK(frame.authTransactionSequence == 1);
    MacAddress staMac;
    MacAddress targetBssid;
    CHECK_OK(ftEndpointsFromFrame(frame, staMac, targetBssid));
    CHECK(staMac == kStaMac);
    CHECK(targetBssid == kApMac);
    CHECK(constantTimeEqual(ByteView(elements.ftie.mic), ByteView(built.mic)));
}

void testLegalFtRoaming() {
    LegalFixture fixture;
    CHECK_OK(fixture.runAll());
    CHECK(fixture.verifier.sessions().size() == 1);
    const FtSession* session =
        fixture.verifier.sessions().find(FtSessionKey{kStaMac, kApMac});
    CHECK(session != nullptr);
    if (session != nullptr) {
        CHECK(session->stage == FtHandshakeStage::Complete);
        CHECK(session->consumedSnonces.size() == 1);
        CHECK(session->consumedAnonces.size() == 1);
        CHECK(session->messagesAccepted == 4);
    }
}

void testSNonceReplay() {
    LegalFixture fixture;
    CHECK_OK(fixture.runAll());
    CHECK(fixture.frames.size() == 4);

    FtFrameInput replayInput;
    replayInput.rawFrame = ByteView(fixture.frames[0]);
    FtVerificationReport report;
    Status replayStatus = fixture.verifier.process(replayInput, report);
    CHECK(!replayStatus);
    CHECK(replayStatus.code == ErrorCode::ReplayedSNonce);
}

void testPmkR0CrossMdidBindingFailure() {
    LegalFixture fixture;
    const Bytes foreignMdid = Bytes{0x56, 0x78};
    FtDomainBinding foreignBinding = makeBinding(foreignMdid);
    FtKeySet foreignKeys;
    FtKeyEngine engine(fixture.config.hmac);
    CHECK_OK(engine.deriveAll(foreignBinding, foreignKeys));
    CHECK(fixture.keys.pmkr0Name != foreignKeys.pmkr0Name);

    // The frame uses the legal MDID A and a MIC computed with PMK-R0 A, but
    // its RSNE PMKID is a PMKR0Name bound to MDID B.
    BuiltStage crossDomainFrame =
        fixture.buildStage(FtMessageKind::AuthRequest, &foreignKeys.pmkr0Name);
    FtFrameInput input;
    input.rawFrame = ByteView(crossDomainFrame.frame);
    FtVerificationReport report;
    Status status = fixture.verifier.process(input, report);
    CHECK(!status);
    CHECK(status.code == ErrorCode::KeyNameBindingMismatch);

    // Disabling only the name check proves the MIC and frame were otherwise valid.
    FtVerifierConfig relaxedConfig = fixture.config;
    relaxedConfig.verifyPmkNameBinding = false;
    FtRoamingVerifier relaxedVerifier(relaxedConfig);
    FtVerificationReport relaxedReport;
    Status relaxedStatus = relaxedVerifier.process(input, relaxedReport);
    CHECK_OK(relaxedStatus);
    CHECK(relaxedReport.micVerified);
}

void testMicElementCountTamper() {
    LegalFixture fixture;
    BuiltStage legalStage = fixture.buildStage(FtMessageKind::AuthRequest);
    Bytes tamperedFrame = legalStage.frame;

    // Authentication frame IE region starts at MAC header 24 + fixed Auth 6.
    const std::size_t ieStart = 30;
    const std::size_t ftieStartInIe = legalStage.rsne.size() + legalStage.mdie.size();
    const std::size_t countByteOffset = ieStart + ftieStartInIe + 3;  // FTIE count wire byte.
    CHECK(countByteOffset < tamperedFrame.size());
    CHECK(tamperedFrame[countByteOffset] == 3);
    tamperedFrame[countByteOffset] = 4;

    FtFrameInput input;
    input.rawFrame = ByteView(tamperedFrame);
    FtVerificationReport report;
    Status status = fixture.verifier.process(input, report);
    CHECK(!status);
    CHECK(status.code == ErrorCode::MicCountMismatch);
}

void testFtieSubelementOutOfBounds() {
    const Bytes rsne = buildRsne(Bytes(16, 0));
    const Bytes mdie = buildMdie(kMdid);
    Bytes malformedFtiePayload(kFtieFixedLength, 0);
    malformedFtiePayload[1] = 3;  // Declared protected element count.
    malformedFtiePayload.push_back(static_cast<Byte>(FtSubElementId::R0KhId));
    malformedFtiePayload.push_back(40);  // Declared length...
    for (int i = 0; i < 10; ++i) malformedFtiePayload.push_back(0xaa);  // ...but only 10 bytes exist.
    const Bytes ftie = encodeIe(kIeIdFtie, malformedFtiePayload);
    const Bytes ieBlob = concatBytes({ByteView(rsne), ByteView(mdie), ByteView(ftie)});

    IeSequence sequence;
    CHECK_OK(parseIeSequence(ByteView(ieBlob), sequence));
    FtElements elements;
    Status parseStatus = parseFtElements(sequence, elements);
    CHECK(!parseStatus);
    CHECK(parseStatus.code == ErrorCode::FtieSubelementOverflow);

    FtRoamingVerifier verifier(makeConfig());
    FtFrameInput input;
    input.kind = FtMessageKind::AuthRequest;
    input.staMac = kStaMac;
    input.targetBssid = kApMac;
    input.ieSequence = ByteView(ieBlob);
    FtVerificationReport report;
    Status verifierStatus = verifier.process(input, report);
    CHECK(!verifierStatus);
    CHECK(verifierStatus.code == ErrorCode::FtieSubelementOverflow);
}

void testDuplicateCriticalKhId() {
    const Bytes rsne = buildRsne(Bytes(16, 0));
    const Bytes mdie = buildMdie(kMdid);
    Bytes payload(kFtieFixedLength, 0);
    payload[1] = 3;
    for (int copy = 0; copy < 2; ++copy) {
        payload.push_back(static_cast<Byte>(FtSubElementId::R0KhId));
        payload.push_back(static_cast<Byte>(kR0KhId.size()));
        payload.insert(payload.end(), kR0KhId.begin(), kR0KhId.end());
    }
    const Bytes ftie = encodeIe(kIeIdFtie, payload);
    const Bytes ieBlob = concatBytes({ByteView(rsne), ByteView(mdie), ByteView(ftie)});

    IeSequence sequence;
    CHECK_OK(parseIeSequence(ByteView(ieBlob), sequence));
    FtElements elements;
    Status status = parseFtElements(sequence, elements);
    CHECK(!status);
    CHECK(status.code == ErrorCode::DuplicateKhId);
}

void testHmacSha256MicPath() {
    LegalFixture fixture;
    FtVerifierConfig hmacConfig = fixture.config;
    hmacConfig.micAlgorithm = MicAlgorithm::HmacSha256Truncated16;
    FtRoamingVerifier verifier(hmacConfig);

    BuiltStage built =
        fixture.buildStage(FtMessageKind::AuthRequest, nullptr,
                           MicAlgorithm::HmacSha256Truncated16);
    FtFrameInput input;
    input.rawFrame = ByteView(built.frame);
    FtVerificationReport report;
    Status status = verifier.process(input, report);
    CHECK_OK(status);
    CHECK(report.micVerified);
}

}  // namespace

int main() {
    testCryptoVectors();
    testKdfCallbackEncoding();
    testKeyEngineUsesInjectedCallback();
    testIeAndFrameParsing();
    testLegalFtRoaming();
    testSNonceReplay();
    testPmkR0CrossMdidBindingFailure();
    testMicElementCountTamper();
    testFtieSubelementOutOfBounds();
    testDuplicateCriticalKhId();
    testHmacSha256MicPath();

    std::cout << "ft_wlc tests: " << g_checkCount << " checks, " << g_failureCount
              << " failures\n";
    return g_failureCount == 0 ? 0 : 1;
}
