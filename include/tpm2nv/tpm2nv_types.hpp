#ifndef TPM2NV_TYPES_HPP
#define TPM2NV_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace tpm2nv {

#ifndef TPM2NV_MAX_NV_INDEXES
#define TPM2NV_MAX_NV_INDEXES 16u
#endif

#ifndef TPM2NV_MAX_NV_DATA
#define TPM2NV_MAX_NV_DATA 128u
#endif

#ifndef TPM2NV_MAX_SESSIONS
#define TPM2NV_MAX_SESSIONS 8u
#endif

#ifndef TPM2NV_PCR_COUNT
#define TPM2NV_PCR_COUNT 24u
#endif

constexpr std::size_t kDigestSize = 32u;
constexpr std::size_t kNonceSize = 16u;
constexpr std::size_t kCounterDataSize = 8u;

using Digest = std::array<std::uint8_t, kDigestSize>;
using Nonce = std::array<std::uint8_t, kNonceSize>;
using ByteView = std::array<std::uint8_t, TPM2NV_MAX_NV_DATA>;

// TPMA_NV attribute bits (TPM 2.0, Part 2, Table 13.3).
constexpr std::uint32_t kNvPolicyWrite = (1u << 0);
constexpr std::uint32_t kNvAuthWrite = (1u << 1);
constexpr std::uint32_t kNvPolicyDelete = (1u << 10);
constexpr std::uint32_t kNvWriteLocked = (1u << 11);
constexpr std::uint32_t kNvWriteAll = (1u << 12);
constexpr std::uint32_t kNvWriteDefine = (1u << 13);
constexpr std::uint32_t kNvWriteStclear = (1u << 14);
constexpr std::uint32_t kNvGlobalLock = (1u << 15);
constexpr std::uint32_t kNvPolicyRead = (1u << 16);
constexpr std::uint32_t kNvAuthRead = (1u << 17);
constexpr std::uint32_t kNvNoDa = (1u << 25);
constexpr std::uint32_t kNvOrderly = (1u << 26);
constexpr std::uint32_t kNvClearStclear = (1u << 27);
constexpr std::uint32_t kNvReadLocked = (1u << 28);
constexpr std::uint32_t kNvWritten = (1u << 29);
constexpr std::uint32_t kNvPlatformCreate = (1u << 30);
constexpr std::uint32_t kNvCounter = (1u << 31);

// TPM_CC command codes used by the policy state machine (Part 2, Table 14).
constexpr std::uint32_t kCcPolicyPcr = 0x00000181u;
constexpr std::uint32_t kCcPolicyNv = 0x00000149u;
constexpr std::uint32_t kCcNvIncrement = 0x000001b4u;
constexpr std::uint32_t kCcNvWrite = 0x00000137u;
constexpr std::uint32_t kCcNvRead = 0x0000014eu;
constexpr std::uint32_t kCcNvDefineSpace = 0x0000012au;

// TPM_EO comparison operators used by TPM2_PolicyNV (Part 2, Table 11).
constexpr std::uint16_t kEoEq = 0x0000u;
constexpr std::uint16_t kEoNeq = 0x0001u;
constexpr std::uint16_t kEoSignedGt = 0x0002u;
constexpr std::uint16_t kEoUnsignedGt = 0x0003u;
constexpr std::uint16_t kEoSignedLt = 0x0004u;
constexpr std::uint16_t kEoUnsignedLt = 0x0005u;
constexpr std::uint16_t kEoSignedGe = 0x0006u;
constexpr std::uint16_t kEoUnsignedGe = 0x0007u;
constexpr std::uint16_t kEoSignedLe = 0x0008u;
constexpr std::uint16_t kEoUnsignedLe = 0x0009u;
constexpr std::uint16_t kEoBitset = 0x0010u;
constexpr std::uint16_t kEoBitclear = 0x0011u;

// TPM_RC response codes. Format-zero codes follow Part 2, Table 17;
// model-specific codes use the 0x5xx vendor style band to avoid collisions.
enum class TpmRc : std::uint32_t {
    kSuccess = 0x000u,
    kBadTag = 0x01Eu,
    kHandle = 0x08Bu,
    kValue = 0x090u,
    kHierarchy = 0x083u,
    kKey = 0x098u,
    kAuthFail = 0x08Eu,
    kAuthMissing = 0x08Fu,
    kPolicy = 0x086u,
    kBadAuth = 0x0A2u,
    kPolicyFail = 0x09Du,
    kPolicyCcp = 0x09Fu,
    kNvAuthorization = 0x092u,
    kNvLockout = 0x093u,
    kNvRange = 0x094u,
    kNvRateLimit = 0x095u,
    kNvUninitialized = 0x096u,
    kNvDefined = 0x097u,
    kAttributes = 0x087u,
    kSessionHandles = 0x088u,
    kSessionPolicy = 0x099u,
    kMemory = 0x508u,
    kRetry = 0x100u,
    kLockedOut = 0x501u,   // model: dictionary attack lockout active
    kRollback = 0x502u,    // model: counter would move backwards
    kReplay = 0x503u,      // model: stale/replayed nonceCaller
    kSessionConsumed = 0x504u, // model: authorization already spent
    kNoSession = 0x505u,
    kNoSpace = 0x506u,
    kBadParam = 0x507u,
};

constexpr std::uint32_t rcValue(TpmRc rc) {
    return static_cast<std::uint32_t>(rc);
}

} // namespace tpm2nv

#endif
