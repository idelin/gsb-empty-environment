#ifndef TPM2NV_TPM2NV_HPP
#define TPM2NV_TPM2NV_HPP

#include <cstddef>
#include <cstdint>

#include "tpm2nv/sha256.hpp"
#include "tpm2nv/tpm2nv_types.hpp"

namespace tpm2nv {

enum class SessionType : std::uint8_t {
    kPolicy = 0,
    kHmac = 1,
};

// Credential material returned to the host when a session is started.
// The host needs sessionKey to build command HMACs exactly like a real
// TPM security stack that retains session context locally.
struct SessionCredential {
    std::uint32_t handle = 0u;
    SessionType type = SessionType::kPolicy;
    bool trial = false;
    Nonce nonceTpm{};
    Digest sessionKey{};
};

// HMAC authorization block attached to an NV command. It mirrors the
// TPMS_AUTH_COMMAND fields of TPM 2.0 Part 1, Section 19.2.
struct HmacAuthRequest {
    std::uint32_t sessionHandle = 0u;
    std::uint32_t nvIndex = 0u;
    Nonce nonceCaller{};
    Digest cpHash{};
    std::uint32_t commandCode = 0u;
    bool continueSession = false;
};

struct SessionView {
    std::uint32_t handle = 0u;
    SessionType type = SessionType::kPolicy;
    bool trial = false;
    bool valid = false;
    bool consumed = false;
    Digest policyDigest{};
    bool pcrBound = false;
    Nonce nonceTpm{};
    Nonce lastNonceCaller{};
    bool hasLastCaller = false;
};

struct DaConfig {
    std::uint32_t maxFailedAuths = 3u;
    std::uint64_t lockoutDurationMs = 10000u;
};

struct NvImage {
    std::uint32_t handle = 0u;
    std::uint32_t attributes = 0u;
    Digest authPolicy{};
    std::uint16_t dataSize = 0u;
    bool defined = false;
    bool written = false;
    bool committed = true;
    ByteView data{};
    std::uint64_t counterValue = 0u;
    std::uint64_t committedCounterValue = 0u;
};

struct Snapshot {
    std::uint64_t clockMs = 0u;
    std::uint32_t failedAuths = 0u;
    std::uint64_t lockoutUntilMs = 0u;
    bool lockoutActive = false;
    Digest pcrs[TPM2NV_PCR_COUNT]{};
    NvImage nv[TPM2NV_MAX_NV_INDEXES]{};
};

// Embedded, zero-allocation model of the TPM 2.0 NV subsystem needed for
// monotonic anti-rollback protection: PCR bank, NV index table, policy
// sessions with rolling policyDigest, HMAC-bound authorization and the
// dictionary-attack lockout logic.
class Tpm2Nv {
public:
    explicit Tpm2Nv(DaConfig daConfig = DaConfig{});

    // Deterministic internal RNG seeding (nonces). A fixed default seed is
    // used when this is never called, which keeps tests reproducible.
    void seedRng(std::uint64_t seed);

    // Virtual millisecond clock. The host firmware injects time; the model
    // performs no OS calls.
    void advanceTime(std::uint64_t milliseconds);
    std::uint64_t nowMs() const;

    // Dictionary-attack state.
    bool inLockout() const;
    std::uint32_t failedAuthCount() const;
    void platformClearLockout();

    // PCR bank (single SHA-256 bank, indices 0 .. TPM2NV_PCR_COUNT-1).
    TpmRc pcrExtend(std::uint32_t pcrIndex, const std::uint8_t* data,
                    std::size_t length);
    TpmRc pcrReset(std::uint32_t pcrIndex);
    Digest pcrRead(std::uint32_t pcrIndex) const;

    // NV index lifecycle.
    TpmRc nvDefine(std::uint32_t handle, std::uint32_t attributes,
                   const Digest& authPolicy, std::uint16_t dataSize);
    TpmRc nvUndefine(std::uint32_t handle);
    bool nvExists(std::uint32_t handle) const;
    TpmRc nvGetCounter(std::uint32_t handle, std::uint64_t& value) const;

    // Open read of an index that has no AUTHREAD/POLICYREAD gating.
    TpmRc nvReadRaw(std::uint32_t handle, std::uint16_t offset,
                    std::uint8_t* output, std::uint16_t length) const;

    // Session lifecycle.
    SessionCredential startAuthSession(SessionType type,
                                       const Nonce& nonceCaller,
                                       bool trial = false);
    TpmRc flushSession(std::uint32_t sessionHandle);
    TpmRc getSessionView(std::uint32_t sessionHandle, SessionView& view) const;

    // Policy accumulation: each call extends the rolling policyDigest with
    // the command code and the canonical command parameter digest (cpHash),
    // matching the TPM2_PolicyPCR / TPM2_PolicyNV state machine.
    TpmRc policyPcr(std::uint32_t sessionHandle, std::uint32_t pcrMask);
    TpmRc policyNv(std::uint32_t sessionHandle, std::uint32_t nvHandle,
                   const std::uint8_t* operandB, std::uint16_t operandSize,
                   std::uint16_t offset, std::uint16_t eqOp);
    TpmRc policyNvU32(std::uint32_t sessionHandle, std::uint32_t nvHandle,
                      std::uint32_t operandB, std::uint16_t offset,
                      std::uint16_t eqOp);
    TpmRc getPolicyDigest(std::uint32_t sessionHandle, Digest& digest) const;

    // Canonical cpHash encodings, shared by host-side HMAC construction and
    // TPM-side verification so both sides agree byte-for-byte.
    static Digest cpHashNvIncrement(std::uint32_t nvIndex,
                                    std::uint32_t authHandle);
    static Digest cpHashNvWrite(std::uint32_t nvIndex,
                                std::uint32_t authHandle,
                                std::uint16_t offset,
                                const std::uint8_t* data,
                                std::uint16_t length);
    static Digest cpHashNvRead(std::uint32_t nvIndex,
                               std::uint32_t authHandle,
                               std::uint16_t offset, std::uint16_t length);

    // HMAC over the Part 1, Section 19.6.2 authorization input:
    // sessionAttributes || nonceCaller || nonceTPM || cpHash.
    static Digest computeCommandHmac(const SessionCredential& credential,
                                     const Nonce& nonceCaller,
                                     std::uint32_t commandCode,
                                     const Digest& cpHash,
                                     bool continueSession);

    // TPM NV name: SHA256 over the public area of the index.
    Digest computeNvName(std::uint32_t handle) const;

    // Authorized NV mutations/reads. A successful authorization always
    // consumes the session (single-use), rotates nonceTPM and records the
    // nonceCaller so a captured blob cannot be replayed.
    TpmRc nvIncrementAuthorized(const HmacAuthRequest& request,
                                const Digest& hmac);
    TpmRc nvWriteAuthorized(const HmacAuthRequest& request,
                            const Digest& hmac, std::uint16_t offset,
                            const std::uint8_t* data, std::uint16_t length);
    TpmRc nvReadAuthorized(const HmacAuthRequest& request,
                           const Digest& hmac, std::uint16_t offset,
                           std::uint8_t* output, std::uint16_t length);

    // Firmware anti-rollback gate: a candidate version is accepted only when
    // it is not below the monotonically increasing counter value.
    TpmRc checkFirmwareVersion(std::uint32_t counterHandle,
                               std::uint64_t candidateVersion,
                               bool& allowed) const;

    // Persistence model. ORDERLY indexes only survive a power loss after
    // commitOrderlyState(); restore() additionally rejects any image that
    // would move a committed counter backwards.
    TpmRc snapshot(Snapshot& image) const;
    TpmRc restore(const Snapshot& image);
    void commitOrderlyState();
    void powerCycle();

private:
    struct SessionSlot {
        SessionCredential credential{};
        Digest policyDigest{};
        Nonce callerNonceHistory[TPM2NV_MAX_SESSIONS * 2u]{};
        std::uint8_t nonceHistoryCount = 0u;
        Digest pcrSnapshot[TPM2NV_PCR_COUNT]{};
        std::uint32_t pcrMask = 0u;
        bool inUse = false;
        bool consumed = false;
        bool pcrBound = false;
    };

    struct NvSlot {
        NvImage image{};
    };

    std::uint64_t rngState_;
    std::uint64_t clockMs_;
    DaConfig daConfig_;
    std::uint32_t failedAuths_;
    std::uint64_t lockoutUntilMs_;
    bool lockoutActive_;
    std::uint32_t nextSessionHandle_;
    Digest pcrs_[TPM2NV_PCR_COUNT]{};
    NvSlot nvSlots_[TPM2NV_MAX_NV_INDEXES]{};
    SessionSlot sessions_[TPM2NV_MAX_SESSIONS]{};

    std::uint64_t nextRandom();
    Nonce mintNonce();
    Digest deriveSessionKey(const Nonce& nonceCaller,
                            const Nonce& nonceTpm) const;
    Digest computePolicyPcrHash(std::uint32_t pcrMask) const;
    Digest computePolicyNvHash(std::uint32_t nvHandle,
                               const std::uint8_t* operandB,
                               std::uint16_t operandSize,
                               std::uint16_t offset,
                               std::uint16_t eqOp) const;
    static Digest extendDigest(const Digest& current,
                               std::uint32_t commandCode,
                               const Digest& cpHash);
    static bool evaluateComparison(const std::uint8_t* operandA,
                                   const std::uint8_t* operandB,
                                   std::uint16_t size, std::uint16_t eqOp);

    NvSlot* findNv(std::uint32_t handle);
    const NvSlot* findNv(std::uint32_t handle) const;
    SessionSlot* findSession(std::uint32_t handle);
    const SessionSlot* findSession(std::uint32_t handle) const;
    void evaluateLockout();
    TpmRc authorize(const HmacAuthRequest& request, const Digest& hmac,
                    bool isWrite, SessionSlot*& sessionOut, NvSlot*& nvOut);
    void recordCallerNonce(SessionSlot* session, const Nonce& nonce);
};

} // namespace tpm2nv

#endif
