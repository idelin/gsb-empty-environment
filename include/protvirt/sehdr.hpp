#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "protvirt/aes_gcm.hpp"
#include "protvirt/result.hpp"
#include "protvirt/sha512.hpp"

namespace protvirt {

// ---------------------------------------------------------------------------
// SEHDR wire format (s390x ProtVirt secure guest header, simulation profile).
//
// All multi-byte integers are big-endian (s390x wire order). The header is
// an authenticated plaintext region followed by a 16-byte AES-256-GCM tag:
//
//   offset  size  field
//   0       8     magic            = 0x53454844524c3031 ("SEHDRL01")
//   8       4     version          = 1
//   12      4     header_len       length of the authenticated region
//   16      4     pcf              primary guest control flags (PCF)
//   20      4     scf              secure control flags (SCF)
//   24      4     reserved         must be zero
//   28      4     key_slot_count   1..MAX_KEY_SLOTS
//   32      8     guest_id         guest physical identity
//   40      8     epoch            monotonic header epoch (replay guard)
//   48      12    iv               initial GCM IV / nonce seed
//   60      4     page_shift       = 12 (4 KiB frames)
//   64      8     gpa_base         guest physical window start (4 KiB aligned)
//   72      8     gpa_limit        guest physical window end (exclusive, aligned)
//   80      8     payload_offset   offset of ciphertext payload in the image
//   88      8     payload_len      ciphertext payload length (4 KiB multiple)
//   96      64    payload_sha512   SHA-512 of the ciphertext payload
//   160     ...   key slots, each KEY_SLOT_WIRE_SIZE bytes:
//                    +0  u32 slot_id
//                    +4  u32 flags (only bit0 ACTIVE valid)
//                    +8  32 bytes AES-256 page key
//                    +40 24 bytes reserved (must be zero)
//   header_len 16    header GCM tag (GMAC over the region, key=header key,
//                     nonce=iv, empty plaintext)
//
// The ciphertext payload is a sequence of 4 KiB guest pages; the page arbiter
// imports them through the binding protocol defined in page_arbiter.hpp.
// ---------------------------------------------------------------------------

inline constexpr uint64_t SEHDR_MAGIC = 0x53454844524c3031ULL;  // "SEHDRL01"
inline constexpr uint32_t SEHDR_VERSION = 1;
inline constexpr std::size_t SEHDR_FIXED_SIZE = 160;
inline constexpr std::size_t SEHDR_TAG_SIZE = GCM_TAG_SIZE;
inline constexpr std::size_t KEY_SLOT_WIRE_SIZE = 64;
inline constexpr uint32_t MAX_KEY_SLOTS = 8;
inline constexpr uint32_t SEHDR_PAGE_SHIFT = 12;
inline constexpr uint64_t SEHDR_PAGE_SIZE = 1ULL << SEHDR_PAGE_SHIFT;
inline constexpr uint32_t SEHDR_FIXED_SLOT_OFFSET = SEHDR_FIXED_SIZE;

// PCF - primary guest control flags. Bits outside PCF_VALID_MASK are reserved
// and must be zero. PCF_DEBUG is a privileged capability: a header carrying
// it is only accepted when the host verification policy explicitly grants
// debug authorization for this verification.
enum PcfFlag : uint32_t {
    PCF_SECURE_BOOT = 1u << 0,  // guest requests secure-boot verification
    PCF_SHARED_IO = 1u << 1,    // guest operates an explicit shared I/O window
    PCF_DEBUG = 1u << 2,        // debug/inspection privilege (policy gated)
    PCF_DUMP_ALLOWED = 1u << 3, // host may take a guest dump
    PCF_VALID_MASK = 0x0000000Fu
};

// SCF - secure control flags enforced by the simulation ultravisor.
enum ScfFlag : uint32_t {
    SCF_FORCE_ENCRYPT = 1u << 0,   // every resident guest page stays encrypted
    SCF_NO_HOST_PLAIN = 1u << 1,   // host plaintext access denied by policy
    SCF_DEBUG_AUTH = 1u << 2,      // debug authorization material present
    SCF_ROLLBACK_GUARD = 1u << 3,  // generation/rollback protection enabled
    SCF_VALID_MASK = 0x0000000Fu
};

inline constexpr uint32_t KEY_SLOT_FLAG_ACTIVE = 1u << 0;
inline constexpr uint32_t KEY_SLOT_VALID_MASK = 0x00000001u;

enum class SehdrError {
    Ok = 0,
    Truncated,              // blob shorter than fixed header + tag
    BadMagic,
    UnsupportedVersion,
    BadHeaderLength,        // header_len inconsistent with region/slots
    BadSlotCount,
    DuplicateSlotId,
    ReservedBitsSet,        // reserved flag bits / reserved field nonzero
    BadSlotFlag,            // slot flags or slot reserved bytes invalid
    BadPageShift,
    AddressAlignment,       // 64-bit GPA not 4 KiB aligned
    AddressBounds,          // empty/inverted/out-of-range address window
    BadPayloadLength,
    BadPayloadOffset,
    BadIvLength,
    AuthTagMismatch,        // header GCM tag verification failed (tampering)
    DebugUnauthorized,      // PCF_DEBUG set without host debug grant
    HeaderReplayed,         // same (guest, epoch) already accepted
    StaleEpoch,             // epoch older than the last accepted epoch
    PayloadDigestMismatch,  // SHA-512 payload digest mismatch
    BuildError              // invalid parameters supplied to the builder
};

const char* sehdr_error_message(SehdrError error);

struct KeySlot {
    uint32_t slot_id = 0;
    uint32_t flags = KEY_SLOT_FLAG_ACTIVE;
    Aes256KeyBytes key{};
};

struct SehdrHeader {
    uint32_t version = SEHDR_VERSION;
    uint32_t header_len = 0;
    uint32_t pcf = 0;
    uint32_t scf = 0;
    uint32_t reserved = 0;
    uint32_t slot_count = 0;
    uint64_t guest_id = 0;
    uint64_t epoch = 0;
    std::array<uint8_t, GCM_IV_SIZE> iv{};
    uint32_t page_shift = SEHDR_PAGE_SHIFT;
    uint64_t gpa_base = 0;
    uint64_t gpa_limit = 0;
    uint64_t payload_offset = 0;
    uint64_t payload_len = 0;
    std::array<uint8_t, SHA512_DIGEST_SIZE> payload_sha512{};
    std::vector<KeySlot> slots;
};

struct VerifyPolicy {
    // Host-side policy: when false (default) a header with PCF_DEBUG is
    // rejected as an unauthorized privilege escalation.
    bool debug_authorized = false;
    // When true, the ReplayGuard enforces monotonic epochs per guest.
    bool enforce_replay = true;
};

// Stateful replay detector owned by the embedding host across verifications.
// One guard may serve one arbiter/guest fleet; keyed by guest id.
class ReplayGuard {
public:
    SehdrError observe(uint64_t guest_id, uint64_t epoch);
    void reset();
    uint64_t last_epoch(uint64_t guest_id) const;

private:
    std::unordered_map<uint64_t, uint64_t> last_epoch_;
};

// Decodes and structurally validates the authenticated header region
// (everything up to, but excluding, the 16-byte GCM tag). No crypto is done.
Result<SehdrHeader, SehdrError> decode_sehdr_region(ByteSpan region);

// Verifies a complete SEHDR blob: region || tag. The header key authenticates
// the region with AES-256-GCM (GMAC-style empty plaintext, AAD = region).
class SehdrVerifier {
public:
    SehdrVerifier(Aes256KeyBytes header_key, ReplayGuard& replay_guard);

    Result<SehdrHeader, SehdrError> verify(ByteSpan blob,
                                           const VerifyPolicy& policy);

    static Status<SehdrError> verify_payload_digest(
        const SehdrHeader& header, ByteSpan payload);

private:
    Aes256KeyBytes header_key_;
    ReplayGuard& replay_guard_;
};

struct SehdrBuildParams {
    uint32_t pcf = PCF_SECURE_BOOT | PCF_SHARED_IO;
    uint32_t scf = SCF_FORCE_ENCRYPT | SCF_ROLLBACK_GUARD;
    uint64_t guest_id = 1;
    uint64_t epoch = 1;
    std::array<uint8_t, GCM_IV_SIZE> iv{};
    uint64_t gpa_base = 0;
    uint64_t gpa_limit = SEHDR_PAGE_SIZE;
    uint64_t payload_len = SEHDR_PAGE_SIZE;
    std::array<uint8_t, SHA512_DIGEST_SIZE> payload_sha512{};
    std::vector<KeySlot> slots;
};

// Serializes params into a SEHDR blob and computes the header GCM tag with
// `header_key`. Sets payload_offset to header_len + tag size.
Result<ByteBuffer, SehdrError> build_sehdr(const SehdrBuildParams& params,
                                         const Aes256KeyBytes& header_key);

std::array<uint8_t, SHA512_DIGEST_SIZE> sehdr_payload_digest(ByteSpan payload);

}  // namespace protvirt
