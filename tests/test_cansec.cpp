// Self-contained CANsec library tests (no external test framework or dependencies).
// Build: see Makefile / CMakeLists.txt. Exit code is nonzero if any check fails.

#include "cansec/cansec.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace cansec;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failures;                                                                \
            std::cerr << "  [FAIL] " << __FILE__ << ":" << __LINE__                     \
                      << " CHECK(" #cond ")\n";                                         \
        }                                                                                \
    } while (0)

bool expectCode(const VerifyResult& result, ErrorCode expected, const char* context) {
    ++g_checks;
    if (result.code != expected) {
        ++g_failures;
        std::cerr << "  [FAIL] " << context << ": expected " << toString(expected)
                  << " but got " << toString(result.code) << "\n";
        return false;
    }
    return true;
}

ByteVec hexToBytes(const std::string& hex) {
    ByteVec bytes;
    bytes.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        bytes.push_back(static_cast<Byte>(std::strtol(hex.substr(i, 2).c_str(), nullptr, 16)));
    }
    return bytes;
}

std::string bytesToHex(const ByteVec& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 0x0F];
    }
    return out;
}

std::string tagToHex(const AuthTag& tag) {
    return bytesToHex(ByteVec(tag.begin(), tag.end()));
}

ByteVec asBytes(const std::string& text) {
    return ByteVec(text.begin(), text.end());
}

GcmNonce toNonce(const ByteVec& bytes) {
    GcmNonce nonce{};
    CHECK(bytes.size() == nonce.size());
    std::copy(bytes.begin(), bytes.end(), nonce.begin());
    return nonce;
}

ByteVec patternKey(std::size_t length, std::uint8_t seed) {
    ByteVec key(length);
    for (std::size_t i = 0; i < length; ++i) {
        key[i] = static_cast<Byte>(static_cast<unsigned>(seed) + i * 7u + (i * i) % 13u);
    }
    return key;
}

NonceSalt patternSalt(std::uint8_t base) {
    NonceSalt salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
        salt[i] = static_cast<Byte>(base + i);
    }
    return salt;
}

GcmNonce patternNonce(std::uint8_t base) {
    GcmNonce nonce{};
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<Byte>(base + i);
    }
    return nonce;
}

struct GatewayHarness {
    PolicyTable policy;
    AesGcmAead aead;
    std::vector<Alarm> sinkAlarms;
    CanSecProcessor proc;

    GatewayHarness()
        : proc(policy, aead,
               [this](const Alarm& alarm) { sinkAlarms.push_back(alarm); }) {}

    SaConfig makeSa(std::uint32_t sci,
                    std::uint32_t an = 1,
                    std::size_t keyLength = 16,
                    std::size_t windowWidth = DEFAULT_REPLAY_WINDOW,
                    std::uint8_t saltBase = 0x10) {
        SaConfig config;
        config.sci = sci;
        config.an = an;
        config.windowWidth = windowWidth;
        config.suite = (keyLength == 16) ? CipherSuite::Aes128Gcm
                       : (keyLength == 24) ? CipherSuite::Aes192Gcm
                                            : CipherSuite::Aes256Gcm;
        config.key = patternKey(keyLength, static_cast<std::uint8_t>(0x40 + (sci & 0x3F)));
        config.salt = patternSalt(saltBase);
        return config;
    }

    FrameMeta makeMeta(std::uint8_t vcid, std::uint16_t priorityId, std::uint32_t af) {
        FrameMeta meta;
        meta.priorityId = priorityId;
        meta.sdt = CANSEC_SDT_DEFAULT;
        meta.vcid = vcid;
        meta.af = af;
        meta.dlc = 0;
        return meta;
    }
};

// Minimal keyed AEAD test double used only to exercise the injected-Aead seam.
// It is intentionally NOT a real cryptographic construction.
class ToyAead final : public Aead {
public:
    bool seal(const ByteVec& key, const GcmNonce& nonce, const ByteVec& aad,
              const ByteVec& plaintext, ByteVec& ciphertext, AuthTag& tag) const override {
        if (key.empty()) return false;
        ciphertext.resize(plaintext.size());
        for (std::size_t i = 0; i < plaintext.size(); ++i) {
            ciphertext[i] = static_cast<Byte>(plaintext[i] ^ keystreamByte(key, nonce, i));
        }
        ByteVec macInput;
        macInput.reserve(key.size() + nonce.size() + aad.size() + ciphertext.size());
        macInput.insert(macInput.end(), key.begin(), key.end());
        macInput.insert(macInput.end(), nonce.begin(), nonce.end());
        macInput.insert(macInput.end(), aad.begin(), aad.end());
        macInput.insert(macInput.end(), ciphertext.begin(), ciphertext.end());
        tag = makeTag(macInput);
        return true;
    }

    bool open(const ByteVec& key, const GcmNonce& nonce, const ByteVec& aad,
              const ByteVec& ciphertext, const AuthTag& tag, ByteVec& plaintext) const override {
        ByteVec expectedInput;
        expectedInput.reserve(key.size() + nonce.size() + aad.size() + ciphertext.size());
        expectedInput.insert(expectedInput.end(), key.begin(), key.end());
        expectedInput.insert(expectedInput.end(), nonce.begin(), nonce.end());
        expectedInput.insert(expectedInput.end(), aad.begin(), aad.end());
        expectedInput.insert(expectedInput.end(), ciphertext.begin(), ciphertext.end());
        const AuthTag expected = makeTag(expectedInput);
        std::uint8_t diff = 0;
        for (std::size_t i = 0; i < tag.size(); ++i) diff |= expected[i] ^ tag[i];
        if (diff != 0) return false;
        plaintext.resize(ciphertext.size());
        for (std::size_t i = 0; i < ciphertext.size(); ++i) {
            plaintext[i] = static_cast<Byte>(ciphertext[i] ^ keystreamByte(key, nonce, i));
        }
        return true;
    }

private:
    static Byte keystreamByte(const ByteVec& key, const GcmNonce& nonce, std::size_t index) {
        std::uint32_t state = static_cast<std::uint32_t>(key[0]) * 0x9E3779B1u;
        for (Byte b : nonce) state = state * 31u + b;
        state = state * 31u + static_cast<std::uint32_t>(index);
        state ^= state >> 13;
        state *= 0x85EBCA6Bu;
        return static_cast<Byte>(state >> 24);
    }

    static AuthTag makeTag(const ByteVec& input) {
        AuthTag tag{};
        std::uint32_t h0 = 0x243F6A88u;
        std::uint32_t h1 = 0x85A308D3u;
        for (std::size_t i = 0; i < input.size(); ++i) {
            h0 ^= input[i];
            h0 *= 0x01000193u;
            h1 ^= static_cast<std::uint32_t>(input[i]) + static_cast<std::uint32_t>(i) * 2654435761u;
            h1 *= 0x85EBCA6Bu;
            if ((i & 7u) == 7u) {
                h0 ^= h1;
                h1 ^= h0 >> 17;
            }
        }
        for (std::size_t i = 0; i < 16; ++i) {
            const std::uint32_t word = (i < 8) ? h0 : h1;
            tag[i] = static_cast<Byte>((word >> (8 * (i & 3))) & 0xFFu);
        }
        return tag;
    }
};

void test_crypto_known_vectors() {
    std::cout << "  [test] AES-GCM known-answer and tamper vectors\n";
    AesGcmAead aead;

    // NIST/McGrew vector 1: AES-128, zero key/IV, empty plaintext/AAD.
    {
        const ByteVec key = hexToBytes("00000000000000000000000000000000");
        const GcmNonce nonce{};
        ByteVec aad;
        ByteVec plaintext;
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));
        CHECK(tagToHex(tag) == "58e2fccefa7e3061367f1d57a4e7455a");
        ByteVec recovered;
        CHECK(aead.open(key, nonce, aad, ciphertext, tag, recovered));
        CHECK(recovered.empty());
    }

    // NIST/McGrew vector 2: 16 zero plaintext bytes.
    {
        const ByteVec key = hexToBytes("00000000000000000000000000000000");
        const GcmNonce nonce{};
        const ByteVec plaintext(16, 0x00);
        ByteVec aad;
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));
        CHECK(bytesToHex(ciphertext) == "0388dace60b6a392f328c2b971b2fe78");
        CHECK(tagToHex(tag) == "ab6e47d42cec13bdf53a67b21257bddf");
        ByteVec recovered;
        CHECK(aead.open(key, nonce, aad, ciphertext, tag, recovered));
        CHECK(recovered == plaintext);
    }

    // Reference vector with AAD and 37-byte plaintext (generated independently with Node crypto).
    {
        const ByteVec key = hexToBytes("000102030405060708090a0b0c0d0e0f");
        const GcmNonce nonce = toNonce(hexToBytes("000102030405060708090a0b"));
        const ByteVec aad = asBytes("CANSEC-BIND-AAD-TEST");
        ByteVec plaintext(37);
        for (std::size_t i = 0; i < plaintext.size(); ++i) plaintext[i] = static_cast<Byte>(i);
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));
        CHECK(bytesToHex(ciphertext) ==
              "936da5cd621ef15343db6b813aae7e07a33708f547f8ebe1fe38eb360859bc73a585f9d4d0");
        CHECK(tagToHex(tag) == "d00b376f9f86cee69d0a4ce485f191fc");
        ByteVec recovered;
        CHECK(aead.open(key, nonce, aad, ciphertext, tag, recovered));
        CHECK(recovered == plaintext);
    }

    // AES-192-GCM reference vector.
    {
        const ByteVec key = hexToBytes("01060b10151a1f24292e33383d42474c51565b60656a6f74");
        const GcmNonce nonce = toNonce(hexToBytes("112233445566778899aabbcc"));
        ByteVec aad;
        const ByteVec plaintext = hexToBytes("000102030405060708090a0b0c0d0e0f");
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));
        CHECK(bytesToHex(ciphertext) == "31d16ec614830fba253e37ee5aecaa39");
        CHECK(tagToHex(tag) == "7b8fa0ac9dc0a444420407793d15730d");
    }

    // AES-256-GCM reference vector with AAD.
    {
        const ByteVec key =
            hexToBytes("030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dc");
        const GcmNonce nonce = toNonce(hexToBytes("aabbccddeeff001122334455"));
        const ByteVec aad = hexToBytes("01020304");
        const ByteVec plaintext = hexToBytes("deadbeefcafebabe");
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));
        CHECK(bytesToHex(ciphertext) == "00bf0ddebc8a2964");
        CHECK(tagToHex(tag) == "b5a791cf650c62b68554d2a9176da2e0");
    }

    // Tampering and wrong-key rejection.
    {
        const ByteVec key = patternKey(16, 0x77);
        const GcmNonce nonce = patternNonce(0x01);
        const ByteVec aad = asBytes("aad-binding");
        const ByteVec plaintext = asBytes("authenticated application payload");
        ByteVec ciphertext;
        AuthTag tag{};
        CHECK(aead.seal(key, nonce, aad, plaintext, ciphertext, tag));

        ByteVec tamperedCt = ciphertext;
        tamperedCt[3] ^= 0x01;
        ByteVec out;
        CHECK(!aead.open(key, nonce, aad, tamperedCt, tag, out));

        AuthTag tamperedTag = tag;
        tamperedTag[0] ^= 0x80;
        CHECK(!aead.open(key, nonce, aad, ciphertext, tamperedTag, out));

        ByteVec tamperedAad = aad;
        tamperedAad[0] ^= 0x01;
        CHECK(!aead.open(key, nonce, tamperedAad, ciphertext, tag, out));

        const ByteVec wrongKey = patternKey(16, 0x78);
        CHECK(!aead.open(wrongKey, nonce, aad, ciphertext, tag, out));

        CHECK(aead.open(key, nonce, aad, ciphertext, tag, out));
        CHECK(out == plaintext);
        CHECK(!aead.open(ByteVec(15, 0), nonce, aad, ciphertext, tag, out));
    }
}

void test_end_to_end_modes() {
    std::cout << "  [test] end-to-end AUTH-ONLY and AUTH-ENC\n";
    GatewayHarness h;

    PolicyRule rule;
    rule.vcid = 10;
    rule.priorityId = 0x123;
    rule.af = 0xAABBCCDD;
    rule.minMode = CipherMode::AuthOnly;
    h.policy.upsert(rule);

    const SaConfig cfg = h.makeSa(1, 1, 16, 64);
    CHECK(h.proc.installSa(cfg));
    CanSecSealer sealer(h.aead, cfg);
    const FrameMeta meta = h.makeMeta(10, 0x123, 0xAABBCCDD);
    const ByteVec app = asBytes("domain-control-command-01");

    const auto enc = sealer.sealAtPn(meta, app, CipherMode::AuthEnc, 1);
    CHECK(enc.ok);
    CHECK(enc.payload.size() == app.size() + CANSEC_HEADER_SIZE + CANSEC_TAG_SIZE);
    CHECK(enc.meta.dlc == static_cast<std::uint16_t>(enc.payload.size() - 1));
    const VerifyResult encResult = h.proc.verify(enc.meta, enc.payload);
    CHECK(encResult.accepted);
    expectCode(encResult, ErrorCode::Ok, "AUTH-ENC happy path");
    CHECK(encResult.plaintext == app);
    CHECK(encResult.header.mode == CipherMode::AuthEnc);

    const auto only = sealer.sealAtPn(meta, app, CipherMode::AuthOnly, 2);
    CHECK(only.ok);
    CHECK(std::equal(app.begin(), app.end(), only.payload.begin() + CANSEC_HEADER_SIZE));
    const VerifyResult onlyResult = h.proc.verify(only.meta, only.payload);
    CHECK(onlyResult.accepted);
    expectCode(onlyResult, ErrorCode::Ok, "AUTH-ONLY happy path");
    CHECK(onlyResult.plaintext == app);
    CHECK(onlyResult.header.mode == CipherMode::AuthOnly);
}

void test_cross_vcid_graft() {
    std::cout << "  [test] cross-VCID/PriorityID/AF graft interception\n";
    GatewayHarness h;

    PolicyRule ruleA;
    ruleA.vcid = 10;
    ruleA.priorityId = 0x123;
    ruleA.af = 0xAABBCCDD;
    ruleA.minMode = CipherMode::AuthEnc;
    PolicyRule ruleB;
    ruleB.vcid = 20;
    ruleB.priorityId = 0x456;
    ruleB.af = 0xDEADBEEF;
    ruleB.minMode = CipherMode::AuthOnly;
    h.policy.upsert(ruleA);
    h.policy.upsert(ruleB);

    // Graft destination tuples are themselves policy-protected channels, so the grafted
    // frame enters the CANsec enforcement path instead of being bypassed.
    PolicyRule graftVcid;
    graftVcid.vcid = 11;
    graftVcid.priorityId = 0x123;
    graftVcid.af = 0xAABBCCDD;
    graftVcid.minMode = CipherMode::AuthEnc;
    PolicyRule graftPrio;
    graftPrio.vcid = 10;
    graftPrio.priorityId = 0x124;
    graftPrio.af = 0xAABBCCDD;
    graftPrio.minMode = CipherMode::AuthEnc;
    PolicyRule graftAf;
    graftAf.vcid = 10;
    graftAf.priorityId = 0x123;
    graftAf.af = 0x11223344;
    graftAf.minMode = CipherMode::AuthEnc;
    h.policy.upsert(graftVcid);
    h.policy.upsert(graftPrio);
    h.policy.upsert(graftAf);

    const SaConfig cfgA = h.makeSa(1, 1, 16, 64, 0x10);
    const SaConfig cfgB = h.makeSa(2, 1, 16, 64, 0x20);
    CHECK(h.proc.installSa(cfgA));
    CHECK(h.proc.installSa(cfgB));

    CanSecSealer sealerA(h.aead, cfgA);
    CanSecSealer sealerB(h.aead, cfgB);
    const FrameMeta metaA = h.makeMeta(10, 0x123, 0xAABBCCDD);
    const FrameMeta metaB = h.makeMeta(20, 0x456, 0xDEADBEEF);
    ByteVec appA(32);
    ByteVec appB(32);
    for (std::size_t i = 0; i < appA.size(); ++i) {
        appA[i] = static_cast<Byte>('A' + (i % 5));
        appB[i] = static_cast<Byte>('b' + (i % 7));
    }
    CHECK(appA.size() == appB.size());

    const auto frameA = sealerA.sealAtPn(metaA, appA, CipherMode::AuthEnc, 1);
    const auto frameB = sealerB.sealAtPn(metaB, appB, CipherMode::AuthEnc, 1);
    CHECK(frameA.ok);
    CHECK(frameB.ok);
    CHECK(frameA.payload.size() == frameB.payload.size());

    FrameMeta graftMeta = frameA.meta;
    graftMeta.vcid = 11;
    expectCode(h.proc.verify(graftMeta, frameA.payload), ErrorCode::AuthFailed,
               "graft frame A onto VCID 11");

    graftMeta = frameA.meta;
    graftMeta.priorityId = 0x124;
    expectCode(h.proc.verify(graftMeta, frameA.payload), ErrorCode::AuthFailed,
               "graft frame A onto PriorityID 0x124");

    graftMeta = frameA.meta;
    graftMeta.af = 0x11223344;
    expectCode(h.proc.verify(graftMeta, frameA.payload), ErrorCode::AuthFailed,
               "graft frame A onto AF 0x11223344");

    // Move the whole payload+tag of channel B under tuple A (different VCID/Prio/AF/SCI/key).
    expectCode(h.proc.verify(frameA.meta, frameB.payload), ErrorCode::AuthFailed,
               "graft channel B payload under tuple A");

    // Move payload+tag of A under tuple B.
    expectCode(h.proc.verify(frameB.meta, frameA.payload), ErrorCode::AuthFailed,
               "graft channel A payload under tuple B");

    bool sawAuthAlarm = false;
    for (const Alarm& alarm : h.proc.alarms()) {
        if (alarm.code == ErrorCode::AuthFailed) sawAuthAlarm = true;
    }
    CHECK(sawAuthAlarm);
    CHECK(h.sinkAlarms.size() == h.proc.alarms().size());

    // Failed grafts must not consume PN state: the genuine frame still verifies once.
    const VerifyResult genuine = h.proc.verify(frameA.meta, frameA.payload);
    CHECK(genuine.accepted);
    expectCode(genuine, ErrorCode::Ok, "genuine frame A after graft attempts");

    // And its exact replay is then detected.
    expectCode(h.proc.verify(frameA.meta, frameA.payload), ErrorCode::PnDuplicate,
               "exact replay of genuine frame A");
}

void test_plaintext_downgrade() {
    std::cout << "  [test] plaintext stripping and CipherMode downgrade rejection\n";
    GatewayHarness h;

    PolicyRule strict;
    strict.vcid = 1;
    strict.priorityId = 1;
    strict.af = 1;
    strict.minMode = CipherMode::AuthEnc;  // channel requires encryption + authentication
    h.policy.upsert(strict);

    const SaConfig cfg = h.makeSa(1, 1, 16, 64);
    CHECK(h.proc.installSa(cfg));
    CanSecSealer sealer(h.aead, cfg);
    const FrameMeta meta = h.makeMeta(1, 1, 1);

    const ByteVec plainPayload = asBytes("PLAINTEXT-DOMAIN-FRAME!!");
    FrameMeta plainMeta = meta;
    plainMeta.sdt = 0x00;  // not the CANsec marker
    plainMeta.dlc = static_cast<std::uint16_t>(plainPayload.size() - 1);
    const VerifyResult stripped = h.proc.verify(plainMeta, plainPayload);
    CHECK(!stripped.accepted);
    expectCode(stripped, ErrorCode::PlaintextDowngrade, "SDT=0x00 plaintext frame");
    CHECK(h.proc.alarms().back().code == ErrorCode::PlaintextDowngrade);
    CHECK(h.sinkAlarms.back().code == ErrorCode::PlaintextDowngrade);

    plainMeta.sdt = 0x08;  // any other SDT (e.g. tunneled Ethernet marker)
    expectCode(h.proc.verify(plainMeta, plainPayload), ErrorCode::PlaintextDowngrade,
               "SDT=0x08 non-CANsec frame");

    // Validly tagged CANsec frame but AUTH-ONLY while the channel mandates AUTH-ENC.
    const ByteVec app = asBytes("auth-only-domain-message");
    const auto onlyFrame = sealer.sealAtPn(meta, app, CipherMode::AuthOnly, 1);
    CHECK(onlyFrame.ok);
    const VerifyResult modeDown = h.proc.verify(onlyFrame.meta, onlyFrame.payload);
    CHECK(!modeDown.accepted);
    expectCode(modeDown, ErrorCode::ModeDowngrade, "AUTH-ONLY against AUTH-ENC policy");
    CHECK(h.proc.alarms().back().code == ErrorCode::ModeDowngrade);

    // The matching AUTH-ENC frame is accepted (rejected downgrade did not consume PN 1).
    const auto encFrame = sealer.sealAtPn(meta, app, CipherMode::AuthEnc, 1);
    CHECK(encFrame.ok);
    const VerifyResult ok = h.proc.verify(encFrame.meta, encFrame.payload);
    CHECK(ok.accepted);
    expectCode(ok, ErrorCode::Ok, "AUTH-ENC satisfies strict policy");
    CHECK(ok.plaintext == app);

    // A channel whose minimum is AUTH-ONLY accepts AUTH-ONLY frames.
    GatewayHarness relaxed;
    PolicyRule relaxedRule;
    relaxedRule.vcid = 2;
    relaxedRule.priorityId = 2;
    relaxedRule.af = 2;
    relaxedRule.minMode = CipherMode::AuthOnly;
    relaxed.policy.upsert(relaxedRule);
    const SaConfig relaxedCfg = relaxed.makeSa(5, 1, 16, 64);
    CHECK(relaxed.proc.installSa(relaxedCfg));
    CanSecSealer relaxedSealer(relaxed.aead, relaxedCfg);
    const FrameMeta relaxedMeta = relaxed.makeMeta(2, 2, 2);
    const auto relaxedFrame =
        relaxedSealer.sealAtPn(relaxedMeta, app, CipherMode::AuthOnly, 1);
    CHECK(relaxedFrame.ok);
    CHECK(relaxed.proc.verify(relaxedFrame.meta, relaxedFrame.payload).accepted);

    // Tuples absent from the policy table are bypassed for normal forwarding.
    const FrameMeta unprotected = h.makeMeta(99, 99, 99);
    const ByteVec raw = asBytes("raw-can-xl-pdu");
    const VerifyResult bypass = h.proc.verify(unprotected, raw);
    CHECK(bypass.bypassed);
    CHECK(bypass.code == ErrorCode::Bypassed);
}

struct WindowFixture {
    GatewayHarness harness;
    SaConfig config;
    CanSecSealer sealer;
    FrameMeta meta;

    WindowFixture(std::uint32_t sci, std::size_t width)
        : config(harness.makeSa(sci, 1, 16, width, static_cast<std::uint8_t>(0x30 + sci))),
          sealer(harness.aead, config),
          meta(harness.makeMeta(5, 0x100, 0x12345678)) {
        PolicyRule rule;
        rule.vcid = 5;
        rule.priorityId = 0x100;
        rule.af = 0x12345678;
        rule.minMode = CipherMode::AuthOnly;
        harness.policy.upsert(rule);
        CHECK(harness.proc.installSa(config));
    }

    VerifyResult sendPn(std::uint32_t pn) {
        const ByteVec app = asBytes("w");
        const auto frame = sealer.sealAtPn(meta, app, CipherMode::AuthOnly, pn);
        CHECK(frame.ok);
        return harness.proc.verify(frame.meta, frame.payload);
    }
};

void test_sliding_window_and_replay() {
    std::cout << "  [test] sliding window out-of-order, duplicate and old-PN detection\n";

    // Direct bitmap unit behavior for width 1.
    {
        ReplayWindow window(1);
        CHECK(window.check(1) == ReplayWindow::Verdict::Accept);
        window.commit(1);
        CHECK(window.check(1) == ReplayWindow::Verdict::Duplicate);
        CHECK(window.check(2) == ReplayWindow::Verdict::Accept);
        window.commit(2);
        CHECK(window.check(1) == ReplayWindow::Verdict::Old);
        CHECK(window.check(0) == ReplayWindow::Verdict::Zero);
    }

    // Configurable narrow window (W=8) to exercise boundaries quickly.
    {
        WindowFixture fixture(7, 8);
        for (std::uint32_t pn : {5u, 1u, 3u, 2u, 4u}) {
            const VerifyResult result = fixture.sendPn(pn);
            CHECK(result.accepted);
            if (!result.accepted) {
                std::cerr << "    PN " << pn << " rejected with " << toString(result.code) << "\n";
            }
        }

        expectCode(fixture.sendPn(3), ErrorCode::PnDuplicate, "duplicate PN 3");
        expectCode(fixture.sendPn(5), ErrorCode::PnDuplicate, "duplicate highest PN 5");

        CHECK(fixture.sendPn(10).accepted);  // window advances: lower becomes 3
        expectCode(fixture.sendPn(3), ErrorCode::PnDuplicate, "PN 3 still marked after slide");
        expectCode(fixture.sendPn(4), ErrorCode::PnDuplicate, "PN 4 still marked after slide");
        expectCode(fixture.sendPn(2), ErrorCode::PnOutOfWindow, "PN 2 below lower bound 3");

        CHECK(fixture.sendPn(9).accepted);
        CHECK(fixture.sendPn(8).accepted);
        CHECK(fixture.sendPn(11).accepted);  // advances again: lower becomes 4
        expectCode(fixture.sendPn(3), ErrorCode::PnOutOfWindow, "PN 3 fell out of window");
        expectCode(fixture.sendPn(0), ErrorCode::PnZero, "PN 0 forbidden");
    }

    // Default 64-frame window boundary semantics.
    {
        WindowFixture fixture(9, DEFAULT_REPLAY_WINDOW);
        for (std::uint32_t pn = 1; pn <= 64; ++pn) {
            CHECK(fixture.sendPn(pn).accepted);
        }
        expectCode(fixture.sendPn(1), ErrorCode::PnDuplicate, "PN 1 duplicate within W=64");
        CHECK(fixture.sendPn(65).accepted);  // lower becomes 2
        expectCode(fixture.sendPn(2), ErrorCode::PnDuplicate, "PN 2 is the new lower edge");
        expectCode(fixture.sendPn(1), ErrorCode::PnOutOfWindow, "PN 1 below new lower bound");
    }
}

void test_pn_exhaustion_and_rotation() {
    std::cout << "  [test] PN 0xFFFFFFFF exhaustion lock and explicit SA rotation\n";
    GatewayHarness h;

    PolicyRule rule;
    rule.vcid = 7;
    rule.priorityId = 0x777;
    rule.af = 0xCAFEBABE;
    rule.minMode = CipherMode::AuthEnc;
    h.policy.upsert(rule);

    const SaConfig oldConfig = h.makeSa(42, 1, 16, 64, 0x40);
    CHECK(h.proc.installSa(oldConfig));
    CanSecSealer oldSealer(h.aead, oldConfig);
    const FrameMeta meta = h.makeMeta(7, 0x777, 0xCAFEBABE);
    const ByteVec app = asBytes("exhaustion-test-payload");

    const auto maxFrame = oldSealer.sealAtPn(meta, app, CipherMode::AuthEnc, PN_EXHAUSTION_LIMIT);
    CHECK(maxFrame.ok);
    const VerifyResult maxResult = h.proc.verify(maxFrame.meta, maxFrame.payload);
    CHECK(maxResult.accepted);
    expectCode(maxResult, ErrorCode::Ok, "frame with PN=0xFFFFFFFF accepted then SA locks");
    CHECK(h.proc.saLocked(42));

    const auto nearMaxFrame =
        oldSealer.sealAtPn(meta, app, CipherMode::AuthEnc, PN_EXHAUSTION_LIMIT - 1);
    expectCode(h.proc.verify(nearMaxFrame.meta, nearMaxFrame.payload),
               ErrorCode::SaExhaustedLocked, "any frame after exhaustion locks SA");
    expectCode(h.proc.verify(maxFrame.meta, maxFrame.payload),
               ErrorCode::SaExhaustedLocked, "re-delivery of max-PN frame stays locked");

    bool sawLockAlarm = false;
    for (const Alarm& alarm : h.proc.alarms()) {
        if (alarm.code == ErrorCode::SaExhaustedLocked) sawLockAlarm = true;
    }
    CHECK(sawLockAlarm);

    // Explicit key rotation: new Association Number, AES-256 key and fresh salt.
    const SaConfig newConfig = h.makeSa(42, 2, 32, 64, 0x55);
    CHECK(h.proc.rotateSa(42, newConfig));
    CHECK(!h.proc.saLocked(42));
    CHECK(h.proc.sa(42) != nullptr);
    CHECK(h.proc.sa(42)->config().an == 2);
    CHECK(h.proc.sa(42)->window().highest() == 0);

    CanSecSealer newSealer(h.aead, newConfig);
    const auto post1 = newSealer.sealAtPn(meta, app, CipherMode::AuthEnc, 1);
    CHECK(post1.ok);
    const VerifyResult post1Result = h.proc.verify(post1.meta, post1.payload);
    CHECK(post1Result.accepted);
    expectCode(post1Result, ErrorCode::Ok, "new AN restores processing at PN=1");
    CHECK(post1Result.plaintext == app);

    const auto post2 = newSealer.sealAtPn(meta, app, CipherMode::AuthEnc, 2);
    CHECK(h.proc.verify(post2.meta, post2.payload).accepted);

    // A frame produced by the superseded AN/key generation is rejected as stale association.
    const auto oldGenerationFrame = oldSealer.sealAtPn(meta, app, CipherMode::AuthEnc, 1);
    CHECK(oldGenerationFrame.ok);
    expectCode(h.proc.verify(oldGenerationFrame.meta, oldGenerationFrame.payload),
               ErrorCode::StaleAssociation, "old AN frame rejected after rotation");

    // Rotating a brand-new SCI installs the SA rather than failing.
    const SaConfig freshConfig = h.makeSa(77, 1, 16, 32);
    CHECK(h.proc.rotateSa(77, freshConfig));
    CHECK(h.proc.hasSa(77));
}

void test_length_boundaries() {
    std::cout << "  [test] length boundary and truncated-frame safety\n";
    GatewayHarness h;

    PolicyRule rule;
    rule.vcid = 9;
    rule.priorityId = 0x099;
    rule.af = 0x09090909;
    rule.minMode = CipherMode::AuthOnly;
    h.policy.upsert(rule);

    const SaConfig cfg = h.makeSa(3, 1, 16, 64);
    CHECK(h.proc.installSa(cfg));
    CanSecSealer sealer(h.aead, cfg);
    const FrameMeta meta = h.makeMeta(9, 0x099, 0x09090909);

    FrameMeta emptyMeta = meta;
    emptyMeta.dlc = 0;
    expectCode(h.proc.verify(emptyMeta, ByteVec{}), ErrorCode::TruncatedFrame, "zero-length payload");

    FrameMeta shortMeta = meta;
    shortMeta.dlc = 34;  // claims 35 bytes
    expectCode(h.proc.verify(shortMeta, ByteVec(35, 0xAA)), ErrorCode::TruncatedFrame,
               "35-byte payload (header+tag-1)");

    shortMeta.dlc = 14;
    expectCode(h.proc.verify(shortMeta, ByteVec(15, 0x00)), ErrorCode::TruncatedFrame,
               "15-byte truncated payload");

    FrameMeta exactMeta = meta;
    exactMeta.dlc = 35;  // exactly header + tag, but header bytes are zero
    expectCode(h.proc.verify(exactMeta, ByteVec(36, 0x00)), ErrorCode::BadHeader,
               "36 zero bytes fail header version check without out-of-bounds read");

    // A structurally valid zero-SDU frame with a corrupted tag reaches AEAD and fails cleanly.
    const auto zeroSdu = sealer.sealAtPn(meta, ByteVec{}, CipherMode::AuthOnly, 1);
    CHECK(zeroSdu.ok);
    CHECK(zeroSdu.payload.size() == CANSEC_HEADER_SIZE + CANSEC_TAG_SIZE);
    ByteVec corruptedTag = zeroSdu.payload;
    corruptedTag.back() ^= 0xFF;
    expectCode(h.proc.verify(zeroSdu.meta, corruptedTag), ErrorCode::AuthFailed,
               "zero-SDU corrupted tag");

    // DLC field disagrees with the actual buffer length.
    FrameMeta mismatchMeta = meta;
    mismatchMeta.dlc = 40;  // claims 41 bytes, buffer has 100
    expectCode(h.proc.verify(mismatchMeta, ByteVec(100, 0x00)), ErrorCode::DlcLengthMismatch,
               "DLC/length inconsistency");

    // Out-of-range metadata.
    FrameMeta badDlcMeta = meta;
    badDlcMeta.dlc = 2048;  // 11-bit field max is 2047
    expectCode(h.proc.verify(badDlcMeta, ByteVec(10, 0x00)), ErrorCode::BadFrameMeta,
               "DLC field overflow");
    FrameMeta badPrioMeta = meta;
    badPrioMeta.priorityId = 2048;
    expectCode(h.proc.verify(badPrioMeta, zeroSdu.payload), ErrorCode::BadFrameMeta,
               "PriorityID overflow");

    // Maximum CAN XL payload (2048) and one byte over the CANsec SDU ceiling.
    const ByteVec maxApp(MAX_SDU_SIZE, 0x5A);
    const auto maxFrame = sealer.sealAtPn(meta, maxApp, CipherMode::AuthEnc, 5);
    CHECK(maxFrame.ok);
    CHECK(maxFrame.payload.size() == MAX_CANXL_PAYLOAD);
    CHECK(maxFrame.meta.dlc == MAX_DLC_FIELD);
    const VerifyResult maxResult = h.proc.verify(maxFrame.meta, maxFrame.payload);
    CHECK(maxResult.accepted);
    CHECK(maxResult.plaintext == maxApp);

    const ByteVec tooLarge(MAX_SDU_SIZE + 1, 0x00);
    const auto tooLargeFrame = sealer.sealAtPn(meta, tooLarge, CipherMode::AuthEnc, 6);
    CHECK(!tooLargeFrame.ok);
    CHECK(tooLargeFrame.code == ErrorCode::SealerError);
}

void test_sci_confusion_and_pin() {
    std::cout << "  [test] SCI channel confusion and policy SCI pinning\n";
    GatewayHarness h;

    PolicyRule pinned;
    pinned.vcid = 3;
    pinned.priorityId = 0x333;
    pinned.af = 0x11111111;
    pinned.minMode = CipherMode::AuthOnly;
    pinned.pinSci = true;
    pinned.requiredSci = 11;
    PolicyRule freeChannel;
    freeChannel.vcid = 4;
    freeChannel.priorityId = 0x444;
    freeChannel.af = 0x22222222;
    freeChannel.minMode = CipherMode::AuthEnc;
    h.policy.upsert(pinned);
    h.policy.upsert(freeChannel);

    CHECK(h.proc.installSa(h.makeSa(11, 1, 16, 64, 0x61)));
    CHECK(h.proc.installSa(h.makeSa(12, 1, 16, 64, 0x62)));
    CHECK(h.proc.installSa(h.makeSa(1, 1, 16, 64, 0x63)));
    CHECK(h.proc.installSa(h.makeSa(2, 1, 16, 64, 0x64)));

    const ByteVec app = asBytes("sci-confusion-payload");

    CanSecSealer pinnedSealer(h.aead, h.makeSa(11, 1, 16, 64, 0x61));
    const FrameMeta pinnedMeta = h.makeMeta(3, 0x333, 0x11111111);
    const auto pinnedFrame = pinnedSealer.sealAtPn(pinnedMeta, app, CipherMode::AuthOnly, 1);
    CHECK(pinnedFrame.ok);
    CHECK(h.proc.verify(pinnedFrame.meta, pinnedFrame.payload).accepted);

    // Rewrite SCI 11 (0x0000000B) to 12 (0x0000000C) inside the header.
    ByteVec sciSwap = pinnedFrame.payload;
    sciSwap[7] = 0x0C;
    expectCode(h.proc.verify(pinnedFrame.meta, sciSwap), ErrorCode::SciPolicyMismatch,
               "pinned tuple rejects swapped SCI");

    // Non-pinned tuple: redirect SCI 1 -> 2 where another SA exists. AAD covers the header,
    // so the tag no longer verifies under the receiving SA/key.
    CanSecSealer channelSealer(h.aead, h.makeSa(1, 1, 16, 64, 0x63));
    const FrameMeta freeMeta = h.makeMeta(4, 0x444, 0x22222222);
    const auto channelFrame = channelSealer.sealAtPn(freeMeta, app, CipherMode::AuthEnc, 1);
    CHECK(channelFrame.ok);

    ByteVec sciRedirect = channelFrame.payload;
    sciRedirect[7] = 0x02;  // SCI field last byte 0x01 -> 0x02
    expectCode(h.proc.verify(channelFrame.meta, sciRedirect), ErrorCode::AuthFailed,
               "SCI redirect breaks AAD/tag binding");

    // Tamper with PN inside the authenticated header.
    ByteVec pnTamper = channelFrame.payload;
    pnTamper[11] = 0x02;  // PN 1 -> 2
    expectCode(h.proc.verify(channelFrame.meta, pnTamper), ErrorCode::AuthFailed,
               "PN tamper breaks AAD/tag binding");

    // The untouched frame is still accepted.
    CHECK(h.proc.verify(channelFrame.meta, channelFrame.payload).accepted);

    // Unknown SCI is rejected and alarmed.
    ByteVec unknownSci = channelFrame.payload;
    unknownSci[7] = 0x55;  // SCI 0x00000055, no SA
    expectCode(h.proc.verify(channelFrame.meta, unknownSci), ErrorCode::UnknownSci,
               "unknown SCI rejected");
}

void test_injected_aead_seam() {
    std::cout << "  [test] caller-injected AEAD primitive\n";
    PolicyTable policy;
    ToyAead toy;
    std::vector<Alarm> alarms;
    CanSecProcessor proc(policy, toy, [&](const Alarm& alarm) { alarms.push_back(alarm); });

    PolicyRule rule;
    rule.vcid = 12;
    rule.priorityId = 0x222;
    rule.af = 0x33333333;
    rule.minMode = CipherMode::AuthEnc;
    policy.upsert(rule);

    PolicyRule graftRule;
    graftRule.vcid = 13;
    graftRule.priorityId = 0x222;
    graftRule.af = 0x33333333;
    graftRule.minMode = CipherMode::AuthEnc;
    policy.upsert(graftRule);

    SaConfig config;
    config.sci = 99;
    config.an = 3;
    config.suite = CipherSuite::CustomAead;
    config.key = patternKey(32, 0x11);
    config.salt = patternSalt(0x99);
    config.windowWidth = 16;
    CHECK(proc.installSa(config));

    CanSecSealer sealer(toy, config);
    FrameMeta meta;
    meta.vcid = 12;
    meta.priorityId = 0x222;
    meta.af = 0x33333333;
    const ByteVec app = asBytes("injected-aead-gateway-frame");

    const auto frame = sealer.sealAtPn(meta, app, CipherMode::AuthEnc, 7);
    CHECK(frame.ok);

    // Graft first: the mutated tuple is also policy-protected; AAD binding must fail the tag
    // before the original PN is consumed by the happy-path verification.
    FrameMeta graft = frame.meta;
    graft.vcid = 13;
    expectCode(proc.verify(graft, frame.payload), ErrorCode::AuthFailed,
               "injected AEAD also binds AAD across VCID");
    CHECK(!alarms.empty());

    const VerifyResult ok = proc.verify(frame.meta, frame.payload);
    CHECK(ok.accepted);
    CHECK(ok.plaintext == app);
}

void test_single_byte_mutation_never_accepted() {
    std::cout << "  [test] exhaustive single-byte mutation rejection\n";
    GatewayHarness h;
    PolicyRule rule;
    rule.vcid = 6;
    rule.priorityId = 0x066;
    rule.af = 0x66666666;
    rule.minMode = CipherMode::AuthEnc;
    h.policy.upsert(rule);
    const SaConfig cfg = h.makeSa(6, 1, 16, 64);
    CHECK(h.proc.installSa(cfg));
    CanSecSealer sealer(h.aead, cfg);
    const FrameMeta meta = h.makeMeta(6, 0x066, 0x66666666);
    const ByteVec app = asBytes("mutation-fuzz-payload-bytes");
    const auto frame = sealer.sealAtPn(meta, app, CipherMode::AuthEnc, 10);
    CHECK(frame.ok);

    for (std::size_t position = 0; position < frame.payload.size(); ++position) {
        ByteVec mutated = frame.payload;
        mutated[position] = static_cast<Byte>(mutated[position] ^ 0x01u);
        const VerifyResult result = h.proc.verify(frame.meta, mutated);
        CHECK(!result.accepted);
        if (result.accepted) {
            std::cerr << "    mutation at byte " << position
                      << " was accepted with code " << toString(result.code) << "\n";
        }
    }

    // State was never committed by rejected mutations; the original frame is valid.
    CHECK(h.proc.verify(frame.meta, frame.payload).accepted);
}

}  // namespace

int main() {
    std::cout << "CANsec library self-contained test suite\n";
    test_crypto_known_vectors();
    test_end_to_end_modes();
    test_cross_vcid_graft();
    test_plaintext_downgrade();
    test_sliding_window_and_replay();
    test_pn_exhaustion_and_rotation();
    test_length_boundaries();
    test_sci_confusion_and_pin();
    test_injected_aead_seam();
    test_single_byte_mutation_never_accepted();

    std::cout << "\n==== " << g_checks << " checks, " << g_failures << " failures ====\n";
    return g_failures == 0 ? 0 : 1;
}
