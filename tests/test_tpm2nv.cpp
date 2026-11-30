#include <cstdint>
#include <iostream>
#include <string>
#include <utility>

#include "tpm2nv/tpm2nv.hpp"

using namespace tpm2nv;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cout << "  [FAIL] " << message << '\n';
    }
}

void checkRc(TpmRc actual, TpmRc expected, const std::string& message) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cout << "  [FAIL] " << message << " (got rc=0x" << std::hex
                  << rcValue(actual) << ", want 0x" << rcValue(expected)
                  << std::dec << ")\n";
    }
}

Digest toDigest(const char* hex) {
    Digest digest{};
    for (std::size_t i = 0u; i < kDigestSize; ++i) {
        const char high = hex[i * 2u];
        const char low = hex[i * 2u + 1u];
        auto nibble = [](char c) -> std::uint8_t {
            if (c >= '0' && c <= '9') {
                return static_cast<std::uint8_t>(c - '0');
            }
            if (c >= 'a' && c <= 'f') {
                return static_cast<std::uint8_t>(c - 'a' + 10);
            }
            return static_cast<std::uint8_t>(c - 'A' + 10);
        };
        digest[i] = static_cast<std::uint8_t>((nibble(high) << 4) |
                                              nibble(low));
    }
    return digest;
}

Nonce makeNonce(std::uint8_t seed) {
    Nonce nonce{};
    for (std::uint8_t i = 0u; i < kNonceSize; ++i) {
        nonce[i] = static_cast<std::uint8_t>(seed + i);
    }
    return nonce;
}

bool isZeroDigest(const Digest& digest) {
    for (std::uint8_t byte : digest) {
        if (byte != 0u) {
            return false;
        }
    }
    return true;
}

constexpr std::uint32_t kCounterHandle = 0x01000001u;
constexpr std::uint32_t kRefHandle = 0x01000002u;
constexpr std::uint32_t kDataHandle = 0x01000003u;
constexpr std::uint32_t kOrderlyHandle = 0x01000004u;
constexpr std::uint32_t kPcrMask = 0x7u;

struct AuthBundle {
    SessionCredential credential;
    HmacAuthRequest request;
    Digest hmac;
};

AuthBundle buildIncrementAuth(const SessionCredential& credential,
                              std::uint8_t nonceSeed) {
    AuthBundle bundle{};
    bundle.credential = credential;
    bundle.request.sessionHandle = credential.handle;
    bundle.request.nvIndex = kCounterHandle;
    bundle.request.nonceCaller = makeNonce(nonceSeed);
    bundle.request.commandCode = kCcNvIncrement;
    bundle.request.continueSession = false;
    bundle.request.cpHash =
        Tpm2Nv::cpHashNvIncrement(kCounterHandle, kCounterHandle);
    bundle.hmac = Tpm2Nv::computeCommandHmac(
        credential, bundle.request.nonceCaller, kCcNvIncrement,
        bundle.request.cpHash, false);
    return bundle;
}

} // namespace

static void testSha256KnownAnswers() {
    std::cout << "[1] SHA-256 known-answer vectors\n";
    const Digest empty = Sha256::hash(nullptr, 0u);
    check(empty == toDigest(
                      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
          "SHA-256(\"\")");

    static const std::uint8_t abc[] = {'a', 'b', 'c'};
    const Digest abcDigest = Sha256::hash(abc, sizeof(abc));
    check(abcDigest == toDigest(
                          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "SHA-256(\"abc\")");

    std::string longMessage;
    longMessage.reserve(1000u);
    for (int i = 0; i < 1000; ++i) {
        longMessage.push_back('a');
    }
    const Digest longDigest = Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(longMessage.data()),
        longMessage.size());
    check(longDigest == toDigest(
                           "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"),
          "SHA-256(1000 x 'a') multi-block path");
}

static void testHmacKnownAnswer() {
    std::cout << "[2] HMAC-SHA256 known-answer vector\n";
    static const std::uint8_t key[20] = {
        0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu,
        0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu, 0x0bu,
        0x0bu, 0x0bu, 0x0bu, 0x0bu};
    static const std::uint8_t data[] = "Hi There";
    const Digest mac =
        hmacSha256(key, sizeof(key), data, sizeof(data) - 1u);
    check(mac == toDigest(
                     "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
          "RFC 4231 case 1 HMAC");
}

static Tpm2Nv createProvisionedTpm() {
    DaConfig da{};
    da.maxFailedAuths = 3u;
    da.lockoutDurationMs = 10000u;
    Tpm2Nv tpm(da);
    tpm.seedRng(0x0123456789abcdefu);

    // The measured boot state is part of the provisioned trust root: the
    // authPolicy trial digest is computed over these PCR values.
    const std::uint8_t rootMeasurement[] = {0xde, 0xad, 0xbe, 0xef};
    checkRc(tpm.pcrExtend(0u, rootMeasurement, sizeof(rootMeasurement)),
            TpmRc::kSuccess, "provision PCR0");
    checkRc(tpm.pcrExtend(2u, rootMeasurement, sizeof(rootMeasurement)),
            TpmRc::kSuccess, "provision PCR2");

    // Reference index holds the minimum acceptable version for PolicyNV.
    const std::uint32_t attrs =
        kNvCounter | kNvPolicyWrite | kNvAuthRead;
    checkRc(tpm.nvDefine(kRefHandle, attrs, Digest{},
                         static_cast<std::uint16_t>(kCounterDataSize)),
            TpmRc::kSuccess, "define reference counter");

    // Trial session derives the compound authPolicy without executing it.
    const SessionCredential trial =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x11), true);
    check(trial.handle != 0u, "trial policy session created");
    checkRc(tpm.policyPcr(trial.handle, kPcrMask), TpmRc::kSuccess,
            "trial PolicyPCR");
    checkRc(tpm.policyNvU32(trial.handle, kRefHandle, 0u, 0u,
                            kEoUnsignedGe),
            TpmRc::kSuccess, "trial PolicyNV GE 0");
    Digest expectedPolicy{};
    checkRc(tpm.getPolicyDigest(trial.handle, expectedPolicy),
            TpmRc::kSuccess, "read trial policy digest");
    check(!isZeroDigest(expectedPolicy),
          "compound policy digest is non-zero");
    checkRc(tpm.flushSession(trial.handle), TpmRc::kSuccess,
            "flush trial session");

    checkRc(tpm.nvDefine(kCounterHandle, attrs, expectedPolicy,
                         static_cast<std::uint16_t>(kCounterDataSize)),
            TpmRc::kSuccess, "define protected monotonic counter");

    const std::uint32_t orderlyAttrs =
        kNvCounter | kNvOrderly | kNvPolicyWrite | kNvNoDa;
    checkRc(tpm.nvDefine(kOrderlyHandle, orderlyAttrs, expectedPolicy,
                         static_cast<std::uint16_t>(kCounterDataSize)),
            TpmRc::kSuccess, "define orderly counter");
    return tpm;
}

static TpmRc runCompoundPolicy(Tpm2Nv& tpm, std::uint32_t sessionHandle) {
    TpmRc rc = tpm.policyPcr(sessionHandle, kPcrMask);
    if (rc != TpmRc::kSuccess) {
        return rc;
    }
    return tpm.policyNvU32(sessionHandle, kRefHandle, 0u, 0u,
                          kEoUnsignedGe);
}

static void testPolicyOrderingMismatch() {
    std::cout << "[3] Policy digest ordering and incomplete policy\n";
    Tpm2Nv tpm = createProvisionedTpm();

    const std::uint8_t measurement[] = {0xde, 0xad, 0xbe, 0xef};

    // Correct order: PolicyPCR then PolicyNV.
    const SessionCredential good =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x21), false);
    checkRc(runCompoundPolicy(tpm, good.handle), TpmRc::kSuccess,
            "correct compound policy sequence");
    Digest goodDigest{};
    checkRc(tpm.getPolicyDigest(good.handle, goodDigest),
            TpmRc::kSuccess, "read good digest");

    // Reversed order must produce a different rolling digest.
    const SessionCredential reversed =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x22), false);
    checkRc(tpm.policyNvU32(reversed.handle, kRefHandle, 0u, 0u,
                            kEoUnsignedGe),
            TpmRc::kSuccess, "reversed: PolicyNV first");
    checkRc(tpm.policyPcr(reversed.handle, kPcrMask), TpmRc::kSuccess,
            "reversed: PolicyPCR second");
    Digest reversedDigest{};
    checkRc(tpm.getPolicyDigest(reversed.handle, reversedDigest),
            TpmRc::kSuccess, "read reversed digest");
    check(goodDigest != reversedDigest,
          "policy digest differs when commands are reordered");

    // An incomplete policy must never unlock the counter.
    const SessionCredential partial =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x23), false);
    checkRc(tpm.policyPcr(partial.handle, kPcrMask), TpmRc::kSuccess,
            "partial policy: only PolicyPCR");
    AuthBundle attempt = buildIncrementAuth(partial, 0x31);
    checkRc(tpm.nvIncrementAuthorized(attempt.request, attempt.hmac),
            TpmRc::kPolicyFail,
            "incomplete compound policy cannot authorize NV_Increment");

    // A policy built against older PCR values must not survive a re-extend.
    const SessionCredential stale =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x24), false);
    checkRc(runCompoundPolicy(tpm, stale.handle), TpmRc::kSuccess,
            "policy built on current PCRs");
    Digest stalePolicyDigest{};
    checkRc(tpm.getPolicyDigest(stale.handle, stalePolicyDigest),
            TpmRc::kSuccess, "capture pre-change policy digest");
    const std::uint8_t laterMeasurement[] = {0x01, 0x02, 0x03, 0x04};
    checkRc(tpm.pcrExtend(0u, laterMeasurement,
                          sizeof(laterMeasurement)),
            TpmRc::kSuccess, "PCR0 extended after policy was built");
    // The rolling digest still equals authPolicy mathematically; the model
    // must reject it because the bound PCR bank changed underneath it.
    check(stalePolicyDigest == goodDigest,
          "stale session still carries the provisioned policy digest");
    AuthBundle staleAttempt = buildIncrementAuth(stale, 0x32);
    checkRc(tpm.nvIncrementAuthorized(staleAttempt.request,
                                      staleAttempt.hmac),
            TpmRc::kPolicy, "stale PCR policy digest is rejected");

    // Restore the measured state so a fresh policy can satisfy the gate.
    checkRc(tpm.pcrReset(0u), TpmRc::kSuccess, "reset PCR0 to provisioned");
    checkRc(tpm.pcrExtend(0u, measurement, sizeof(measurement)),
            TpmRc::kSuccess, "re-extend provisioned PCR0 measurement");

    // A fully valid policy session passes and is consumed on success.
    const SessionCredential valid =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x25), false);
    checkRc(runCompoundPolicy(tpm, valid.handle), TpmRc::kSuccess,
            "rebuild policy on new PCRs");
    AuthBundle ok = buildIncrementAuth(valid, 0x33);
    checkRc(tpm.nvIncrementAuthorized(ok.request, ok.hmac),
            TpmRc::kSuccess, "valid policy authorizes increment");
    std::uint64_t counter = 0u;
    checkRc(tpm.nvGetCounter(kCounterHandle, counter), TpmRc::kSuccess,
            "read counter");
    check(counter == 1u, "counter advanced to 1");
}

static void testSessionReplay() {
    std::cout << "[4] HMAC binding and old-session replay rejection\n";
    Tpm2Nv tpm = createProvisionedTpm();

    const SessionCredential policy =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x40), false);
    checkRc(runCompoundPolicy(tpm, policy.handle), TpmRc::kSuccess,
            "compound policy satisfied");

    AuthBundle first = buildIncrementAuth(policy, 0x41);
    checkRc(tpm.nvIncrementAuthorized(first.request, first.hmac),
            TpmRc::kSuccess, "first HMAC-bound increment accepted");

    // Exact replay of the captured authorization blob.
    checkRc(tpm.nvIncrementAuthorized(first.request, first.hmac),
            TpmRc::kNoSession,
            "replayed blob fails: single-use session was retired");

    // Forged HMAC over otherwise fresh material must fail.
    const SessionCredential forged =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x42), false);
    checkRc(runCompoundPolicy(tpm, forged.handle), TpmRc::kSuccess,
            "second policy satisfied");
    AuthBundle bad = buildIncrementAuth(forged, 0x43);
    bad.hmac[0] = static_cast<std::uint8_t>(bad.hmac[0] ^ 0x01u);
    checkRc(tpm.nvIncrementAuthorized(bad.request, bad.hmac),
            TpmRc::kBadAuth, "tampered HMAC rejected");
    check(tpm.failedAuthCount() == 1u, "failed authorization counted");

    // A reused nonceCaller on a retained continue-session is a replay.
    const SessionCredential reusable =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x44), false);
    checkRc(runCompoundPolicy(tpm, reusable.handle), TpmRc::kSuccess,
            "continue-session policy satisfied");
    auto buildRetainedRequest =
        [&](const SessionCredential& credential,
            std::uint8_t nonceSeed) -> std::pair<HmacAuthRequest, Digest> {
        SessionView liveView{};
        checkRc(tpm.getSessionView(credential.handle, liveView),
                TpmRc::kSuccess, "fetch live session view");
        SessionCredential live = credential;
        live.nonceTpm = liveView.nonceTpm;
        HmacAuthRequest retainedReq{};
        retainedReq.sessionHandle = credential.handle;
        retainedReq.nvIndex = kCounterHandle;
        retainedReq.nonceCaller = makeNonce(nonceSeed);
        retainedReq.commandCode = kCcNvIncrement;
        retainedReq.continueSession = true;
        retainedReq.cpHash =
            Tpm2Nv::cpHashNvIncrement(kCounterHandle, kCounterHandle);
        Digest retainedMac = Tpm2Nv::computeCommandHmac(
            live, retainedReq.nonceCaller, kCcNvIncrement,
            retainedReq.cpHash, true);
        return std::pair<HmacAuthRequest, Digest>(retainedReq, retainedMac);
    };

    auto firstRetained = buildRetainedRequest(reusable, 0x55);
    checkRc(tpm.nvIncrementAuthorized(firstRetained.first,
                                      firstRetained.second),
            TpmRc::kSuccess, "first use of continue-session succeeds");
    SessionView view{};
    checkRc(tpm.getSessionView(reusable.handle, view), TpmRc::kSuccess,
            "session retained after continueSession");
    check(!view.consumed, "retained session stays reusable");
    check(view.hasLastCaller, "spent caller nonce recorded for replay check");

    // Replay the exact retained-session blob: the nonce is stale.
    checkRc(tpm.nvIncrementAuthorized(firstRetained.first,
                                      firstRetained.second),
            TpmRc::kReplay,
            "replayed nonceCaller on retained session rejected");

    // Without re-asserting the policy after an authorization, the retained
    // session no longer holds authPolicy: a fresh nonce alone is insufficient.
    auto blockedRetained = buildRetainedRequest(reusable, 0x57);
    checkRc(tpm.nvIncrementAuthorized(blockedRetained.first,
                                      blockedRetained.second),
            TpmRc::kPolicyFail,
            "retained session needs a fresh policy assertion before reuse");

    // Re-arm the retained session with fresh policy assertions and prove a
    // fresh nonceCaller then works, while the previously spent one stays
    // refused.
    checkRc(runCompoundPolicy(tpm, reusable.handle), TpmRc::kSuccess,
            "policy re-asserted on retained session");
    auto secondRetained = buildRetainedRequest(reusable, 0x56);
    checkRc(tpm.nvIncrementAuthorized(secondRetained.first,
                                      secondRetained.second),
            TpmRc::kSuccess,
            "fresh nonceCaller reuses the retained session slot");

    // Now that the policy is satisfied again, the historically spent
    // nonceCaller must be rejected specifically as a replay.
    checkRc(runCompoundPolicy(tpm, reusable.handle), TpmRc::kSuccess,
            "policy re-asserted before the replay probe");
    auto staleRetained = buildRetainedRequest(reusable, 0x55);
    checkRc(tpm.nvIncrementAuthorized(staleRetained.first,
                                      staleRetained.second),
            TpmRc::kReplay, "previously seen nonceCaller stays blocked");

    // A separate session that copies a captured nonce is likewise a replay
    // only when the TPM has recorded that nonce; on a brand-new slot a
    // forged/mismatched HMAC is what stops a cross-session attacker.
    const SessionCredential another =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x46), false);
    checkRc(runCompoundPolicy(tpm, another.handle), TpmRc::kSuccess,
            "third policy satisfied");
    HmacAuthRequest crossReq = firstRetained.first;
    crossReq.sessionHandle = another.handle;
    SessionView anotherView{};
    checkRc(tpm.getSessionView(another.handle, anotherView),
            TpmRc::kSuccess, "fetch second session view");
    SessionCredential anotherLive = another;
    anotherLive.nonceTpm = anotherView.nonceTpm;
    Digest crossMac = Tpm2Nv::computeCommandHmac(
        anotherLive, crossReq.nonceCaller, kCcNvIncrement, crossReq.cpHash,
        true);
    checkRc(tpm.nvIncrementAuthorized(crossReq, crossMac),
            TpmRc::kSuccess,
            "fresh session with its own HMAC and fresh nonce succeeds");
}

static void testCounterMonotonicityAndRollback() {
    std::cout << "[5] Monotonic counter and firmware rollback gate\n";
    Tpm2Nv tpm = createProvisionedTpm();

    auto incrementOnce = [&](std::uint8_t policySeed,
                             std::uint8_t nonceSeed) -> TpmRc {
        const SessionCredential session = tpm.startAuthSession(
            SessionType::kPolicy, makeNonce(policySeed), false);
        TpmRc rc = runCompoundPolicy(tpm, session.handle);
        if (rc != TpmRc::kSuccess) {
            return rc;
        }
        AuthBundle bundle = buildIncrementAuth(session, nonceSeed);
        return tpm.nvIncrementAuthorized(bundle.request, bundle.hmac);
    };

    for (std::uint64_t expected = 1u; expected <= 4u; ++expected) {
        const auto policySeed =
            static_cast<std::uint8_t>(0x60u + expected);
        const auto nonceSeed =
            static_cast<std::uint8_t>(0x70u + expected);
        checkRc(incrementOnce(policySeed, nonceSeed), TpmRc::kSuccess,
                "authorized monotonic increment");
        std::uint64_t value = 0u;
        checkRc(tpm.nvGetCounter(kCounterHandle, value),
                TpmRc::kSuccess, "read counter value");
        check(value == expected, "counter strictly increases");
    }

    bool allowed = false;
    checkRc(tpm.checkFirmwareVersion(kCounterHandle, 4u, allowed),
            TpmRc::kSuccess, "same-version firmware allowed");
    check(allowed, "candidate 4 >= counter 4");
    checkRc(tpm.checkFirmwareVersion(kCounterHandle, 5u, allowed),
            TpmRc::kSuccess, "newer firmware allowed");
    check(allowed, "candidate 5 >= counter 4");
    checkRc(tpm.checkFirmwareVersion(kCounterHandle, 3u, allowed),
            TpmRc::kRollback, "older firmware rejected as rollback");
    check(!allowed, "rollback gate denies candidate 3");

    // Snapshot/restore must never move a committed counter backwards.
    Snapshot goodImage{};
    checkRc(tpm.snapshot(goodImage), TpmRc::kSuccess, "capture snapshot");
    checkRc(incrementOnce(0x69u, 0x79u), TpmRc::kSuccess,
            "advance counter to 5");
    Snapshot tampered = goodImage;
    checkRc(tpm.restore(tampered), TpmRc::kRollback,
            "restore of stale image blocked by monotonicity check");

    std::uint64_t value = 0u;
    checkRc(tpm.nvGetCounter(kCounterHandle, value), TpmRc::kSuccess,
            "counter read after rejected restore");
    check(value == 5u, "counter remains at 5 after rollback attempt");

    // Raw data writes can never mutate a counter index.
    const SessionCredential hmacSession = tpm.startAuthSession(
        SessionType::kPolicy, makeNonce(0x80), false);
    checkRc(runCompoundPolicy(tpm, hmacSession.handle),
            TpmRc::kSuccess, "policy for raw-write attempt");
    std::uint8_t payload[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    HmacAuthRequest writeReq{};
    writeReq.sessionHandle = hmacSession.handle;
    writeReq.nvIndex = kCounterHandle;
    writeReq.nonceCaller = makeNonce(0x81);
    writeReq.commandCode = kCcNvWrite;
    writeReq.cpHash = Tpm2Nv::cpHashNvWrite(
        kCounterHandle, kCounterHandle, 0u, payload,
        static_cast<std::uint16_t>(sizeof(payload)));
    Digest writeMac = Tpm2Nv::computeCommandHmac(
        hmacSession, writeReq.nonceCaller, kCcNvWrite, writeReq.cpHash,
        false);
    checkRc(tpm.nvWriteAuthorized(writeReq, writeMac, 0u, payload,
                                  static_cast<std::uint16_t>(
                                      sizeof(payload))),
            TpmRc::kAttributes,
            "NV_Write on COUNTER index refused (only Increment allowed)");
}

static void testDictionaryAttackLockout() {
    std::cout << "[6] Dictionary-attack counting and lockout cooldown\n";
    Tpm2Nv tpm = createProvisionedTpm();

    const SessionCredential policy =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x90), false);
    checkRc(runCompoundPolicy(tpm, policy.handle), TpmRc::kSuccess,
            "valid policy prepared");

    AuthBundle bundle = buildIncrementAuth(policy, 0x91);
    bundle.hmac[0] = static_cast<std::uint8_t>(bundle.hmac[0] ^ 0xffu);
    for (std::uint32_t attempt = 1u; attempt <= 2u; ++attempt) {
        checkRc(tpm.nvIncrementAuthorized(bundle.request, bundle.hmac),
                TpmRc::kBadAuth, "bad HMAC rejected");
        check(tpm.failedAuthCount() == attempt,
              "failure counter increments");
        check(!tpm.inLockout(), "not locked before threshold");
    }

    // Third failure trips the lockout; even a valid blob is now refused.
    checkRc(tpm.nvIncrementAuthorized(bundle.request, bundle.hmac),
            TpmRc::kBadAuth, "third bad HMAC rejected");
    check(tpm.inLockout(), "dictionary-attack lockout engaged");

    const SessionCredential locked =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x92), false);
    checkRc(runCompoundPolicy(tpm, locked.handle), TpmRc::kSuccess,
            "policy still evaluable while locked");
    AuthBundle validWhileLocked = buildIncrementAuth(locked, 0x93);
    checkRc(tpm.nvIncrementAuthorized(validWhileLocked.request,
                                      validWhileLocked.hmac),
            TpmRc::kLockedOut,
            "valid authorization blocked during lockout cooldown");

    tpm.advanceTime(9999u);
    check(tpm.inLockout(), "lockout survives short time jump");
    tpm.advanceTime(1u);
    check(!tpm.inLockout(), "lockout released after cooldown elapses");
    check(tpm.failedAuthCount() == 0u, "DA counter reset after cooldown");

    const SessionCredential recovered =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x94), false);
    checkRc(runCompoundPolicy(tpm, recovered.handle), TpmRc::kSuccess,
            "policy rebuilt after cooldown");
    AuthBundle recoveredBundle = buildIncrementAuth(recovered, 0x95);
    checkRc(tpm.nvIncrementAuthorized(recoveredBundle.request,
                                      recoveredBundle.hmac),
            TpmRc::kSuccess, "valid increment accepted after cooldown");

    // NO_DA indexes never trip the dictionary-attack logic.
    const SessionCredential orderly =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0x96), false);
    checkRc(runCompoundPolicy(tpm, orderly.handle), TpmRc::kSuccess,
            "orderly index policy satisfied");
    HmacAuthRequest orderlyReq{};
    orderlyReq.sessionHandle = orderly.handle;
    orderlyReq.nvIndex = kOrderlyHandle;
    orderlyReq.nonceCaller = makeNonce(0x97);
    orderlyReq.commandCode = kCcNvIncrement;
    orderlyReq.cpHash = Tpm2Nv::cpHashNvIncrement(
        kOrderlyHandle, kOrderlyHandle);
    Digest orderlyMac = Tpm2Nv::computeCommandHmac(
        orderly, orderlyReq.nonceCaller, kCcNvIncrement,
        orderlyReq.cpHash, false);
    orderlyMac[1] = static_cast<std::uint8_t>(orderlyMac[1] ^ 0x77u);
    const std::uint32_t failuresBefore = tpm.failedAuthCount();
    checkRc(tpm.nvIncrementAuthorized(orderlyReq, orderlyMac),
            TpmRc::kBadAuth, "NO_DA index still rejects bad HMAC");
    check(tpm.failedAuthCount() == failuresBefore,
          "NO_DA failures do not feed the DA counter");
}

static void testOrderlyPersistence() {
    std::cout << "[7] ORDERLY counters and power-cycle semantics\n";
    Tpm2Nv tpm = createProvisionedTpm();

    const SessionCredential session =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0xa0), false);
    checkRc(runCompoundPolicy(tpm, session.handle), TpmRc::kSuccess,
            "orderly policy satisfied");
    HmacAuthRequest request{};
    request.sessionHandle = session.handle;
    request.nvIndex = kOrderlyHandle;
    request.nonceCaller = makeNonce(0xa1);
    request.commandCode = kCcNvIncrement;
    request.cpHash = Tpm2Nv::cpHashNvIncrement(
        kOrderlyHandle, kOrderlyHandle);
    Digest mac = Tpm2Nv::computeCommandHmac(
        session, request.nonceCaller, kCcNvIncrement, request.cpHash,
        false);
    checkRc(tpm.nvIncrementAuthorized(request, mac), TpmRc::kSuccess,
            "orderly increment accepted");
    std::uint64_t value = 0u;
    checkRc(tpm.nvGetCounter(kOrderlyHandle, value), TpmRc::kSuccess,
            "read live orderly counter");
    check(value == 1u, "orderly counter at 1 before power loss");

    // Without an orderly shutdown/commit, the uncommitted bump is lost.
    tpm.powerCycle();
    checkRc(tpm.nvGetCounter(kOrderlyHandle, value), TpmRc::kSuccess,
            "read orderly counter after unexpected power loss");
    check(value == 0u, "uncommitted ORDERLY change rolled back on reset");

    const SessionCredential session2 =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0xa2), false);
    checkRc(runCompoundPolicy(tpm, session2.handle), TpmRc::kSuccess,
            "orderly policy rebuilt after reset");
    HmacAuthRequest request2{};
    request2.sessionHandle = session2.handle;
    request2.nvIndex = kOrderlyHandle;
    request2.nonceCaller = makeNonce(0xa3);
    request2.commandCode = kCcNvIncrement;
    request2.cpHash = Tpm2Nv::cpHashNvIncrement(
        kOrderlyHandle, kOrderlyHandle);
    Digest mac2 = Tpm2Nv::computeCommandHmac(
        session2, request2.nonceCaller, kCcNvIncrement, request2.cpHash,
        false);
    checkRc(tpm.nvIncrementAuthorized(request2, mac2), TpmRc::kSuccess,
            "second orderly increment accepted");
    tpm.commitOrderlyState();
    tpm.powerCycle();
    checkRc(tpm.nvGetCounter(kOrderlyHandle, value), TpmRc::kSuccess,
            "read committed orderly counter");
    check(value == 1u, "committed ORDERLY change survives power cycle");

    // Ordinary counters are durable without an explicit commit.
    const SessionCredential durable =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0xa4), false);
    checkRc(runCompoundPolicy(tpm, durable.handle), TpmRc::kSuccess,
            "durable counter policy satisfied");
    AuthBundle durableBundle = buildIncrementAuth(durable, 0xa5);
    checkRc(tpm.nvIncrementAuthorized(durableBundle.request,
                                      durableBundle.hmac),
            TpmRc::kSuccess, "durable counter incremented");
    tpm.powerCycle();
    checkRc(tpm.nvGetCounter(kCounterHandle, value), TpmRc::kSuccess,
            "read durable counter after power loss");
    check(value == 1u, "non-orderly counter is immediately durable");
}

static void testAuthWriteAndPolicyNvComparisons() {
    std::cout << "[8] AUTHWRITE HMAC sessions and PolicyNV operators\n";
    Tpm2Nv tpm = createProvisionedTpm();

    const std::uint32_t dataAttrs =
        kNvAuthWrite | kNvAuthRead;
    checkRc(tpm.nvDefine(kDataHandle, dataAttrs, Digest{}, 16u),
            TpmRc::kSuccess, "define AUTHWRITE data index");

    const SessionCredential hmac = tpm.startAuthSession(
        SessionType::kHmac, makeNonce(0xb0), false);
    std::uint8_t payload[4] = {0x00u, 0x00u, 0x00u, 0x05u};
    HmacAuthRequest writeReq{};
    writeReq.sessionHandle = hmac.handle;
    writeReq.nvIndex = kDataHandle;
    writeReq.nonceCaller = makeNonce(0xb1);
    writeReq.commandCode = kCcNvWrite;
    writeReq.cpHash = Tpm2Nv::cpHashNvWrite(
        kDataHandle, kDataHandle, 0u, payload,
        static_cast<std::uint16_t>(sizeof(payload)));
    Digest writeMac = Tpm2Nv::computeCommandHmac(
        hmac, writeReq.nonceCaller, kCcNvWrite, writeReq.cpHash, false);
    checkRc(tpm.nvWriteAuthorized(writeReq, writeMac, 0u, payload,
                                  static_cast<std::uint16_t>(
                                      sizeof(payload))),
            TpmRc::kSuccess, "AUTHWRITE HMAC write accepted");

    // Raw read must be refused while AUTHREAD gates the index.
    std::uint8_t rawOut[4]{};
    checkRc(tpm.nvReadRaw(kDataHandle, 0u, rawOut,
                          static_cast<std::uint16_t>(sizeof(rawOut))),
            TpmRc::kNvAuthorization,
            "ungated read blocked by AUTHREAD attribute");

    const SessionCredential reader = tpm.startAuthSession(
        SessionType::kHmac, makeNonce(0xb2), false);
    HmacAuthRequest readReq{};
    readReq.sessionHandle = reader.handle;
    readReq.nvIndex = kDataHandle;
    readReq.nonceCaller = makeNonce(0xb3);
    readReq.commandCode = kCcNvRead;
    readReq.cpHash = Tpm2Nv::cpHashNvRead(
        kDataHandle, kDataHandle, 0u,
        static_cast<std::uint16_t>(sizeof(rawOut)));
    Digest readMac = Tpm2Nv::computeCommandHmac(
        reader, readReq.nonceCaller, kCcNvRead, readReq.cpHash, false);
    checkRc(tpm.nvReadAuthorized(readReq, readMac, 0u, rawOut,
                                 static_cast<std::uint16_t>(
                                     sizeof(rawOut))),
            TpmRc::kSuccess, "AUTHREAD HMAC read accepted");
    check(rawOut[3] == 0x05u, "authorized read returns stored byte");

    // PolicyNV comparison operators over the data index.
    const SessionCredential live =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0xb5), false);
    checkRc(tpm.policyNvU32(live.handle, kDataHandle, 0x00000005u, 0u,
                            kEoEq),
            TpmRc::kSuccess, "live PolicyNV EQ satisfied");
    checkRc(tpm.policyNvU32(live.handle, kDataHandle, 0x00000009u, 0u,
                            kEoEq),
            TpmRc::kPolicy, "unsatisfied PolicyNV blocks the policy");

    const SessionCredential ge =
        tpm.startAuthSession(SessionType::kPolicy, makeNonce(0xb4), true);
    checkRc(tpm.policyNvU32(ge.handle, kDataHandle, 0x00000006u, 0u,
                            kEoUnsignedGe),
            TpmRc::kSuccess,
            "trial PolicyNV computes a digest without NV evaluation");

    // Conflicting write attributes are rejected at definition time.
    const std::uint32_t conflicting = kNvAuthWrite | kNvPolicyWrite;
    checkRc(tpm.nvDefine(0x01000099u, conflicting, Digest{}, 8u),
            TpmRc::kAttributes,
            "AUTHWRITE + POLICYWRITE on one index rejected");
}

int main() {
    testSha256KnownAnswers();
    testHmacKnownAnswer();
    testPolicyOrderingMismatch();
    testSessionReplay();
    testCounterMonotonicityAndRollback();
    testDictionaryAttackLockout();
    testOrderlyPersistence();
    testAuthWriteAndPolicyNvComparisons();

    std::cout << "\n" << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
