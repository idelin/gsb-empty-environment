// CANsec frame validation and state management library for C++17 automotive gateways.
//
// Wire profile (library-defined realization of the CiA 613-2 CANsec data-plane concepts):
//   CAN XL payload = CANsec Header (20 bytes, big-endian)
//                  + protected middle (plaintext SDU for AUTH-ONLY, ciphertext for AUTH-ENC)
//                  + AuthTag (16 bytes)
//
// The library is allocation-heavy only at frame granularity; the verify hot path performs
// bounded parsing with explicit length checks and never reads past the supplied buffer.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cansec {

using Byte = std::uint8_t;
using ByteVec = std::vector<Byte>;
using AuthTag = std::array<Byte, 16>;
using GcmNonce = std::array<Byte, 12>;
using NonceSalt = std::array<Byte, 8>;

// Fixed protocol constants.
constexpr std::uint8_t CANSEC_SDT_DEFAULT = 0xC5;  // CANsec protected SDU marker (deployment maps to CiA 611/613 assigned SDT)
constexpr std::uint8_t CANSEC_VERSION = 1;         // value carried in the header version nibble
constexpr std::size_t CANSEC_HEADER_SIZE = 20;
constexpr std::size_t CANSEC_TAG_SIZE = 16;
constexpr std::uint32_t PN_EXHAUSTION_LIMIT = 0xFFFFFFFFu;
constexpr std::size_t DEFAULT_REPLAY_WINDOW = 64;
constexpr std::size_t MAX_REPLAY_WINDOW = 1024;
constexpr std::uint16_t MAX_PRIORITY_ID = 0x07FFu;  // 11-bit PriorityID
constexpr std::uint16_t MAX_DLC_FIELD = 0x07FFu;     // 11-bit DLC raw field
constexpr std::size_t MAX_CANXL_PAYLOAD = 2048;      // DLC + 1 in [1, 2048]
constexpr std::size_t MAX_SDU_SIZE = MAX_CANXL_PAYLOAD - CANSEC_HEADER_SIZE - CANSEC_TAG_SIZE; // 2012

// Security level ordering: larger value means stronger protection.
enum class CipherMode : std::uint8_t {
    AuthOnly = 1,  // integrity/authenticity only; SDU remains plaintext (GMAC-style empty plaintext)
    AuthEnc = 2    // encryption + authentication (AES-GCM style)
};

// Cipher suite carried in the low nibble of header byte 0.
enum class CipherSuite : std::uint8_t {
    Aes128Gcm = 1,
    Aes256Gcm = 2,
    Aes192Gcm = 3,
    CustomAead = 0x0F  // caller-injected AEAD primitive
};

enum class ErrorCode {
    Ok = 0,
    Bypassed,                // no enabled policy rule for the (VCID, PriorityID, AF) tuple
    BadFrameMeta,            // PriorityID/DLC out of their 11-bit ranges
    PlaintextDowngrade,      // SDT is not the CANsec marker: stripped/plaintext frame
    ModeDowngrade,           // header CipherMode below the rule minimum security level
    BadHeader,               // unsupported version/suite/mode or inconsistent SC flag
    TruncatedFrame,          // payload shorter than header + tag
    DlcLengthMismatch,       // supplied byte length != DLC + 1
    UnknownSci,              // no Secure Association installed for the header SCI
    SciPolicyMismatch,       // policy pins an SCI and the header carries another channel
    StaleAssociation,         // header AN != current SA Association Number (pre-rotation SA)
    PnZero,                  // Packet Number 0 is never accepted
    PnDuplicate,             // PN already seen inside the replay window
    PnOutOfWindow,           // PN falls below the sliding window lower bound
    SaExhaustedLocked,       // SA reached PN 0xFFFFFFFF and is locked pending explicit rotation
    AuthFailed,              // AEAD verification failed: grafting/tampering/wrong key
    AeadError,               // AEAD parameter/key/nonce failure
    SealerError              // TX-side construction failure (oversize SDU / exhausted counter)
};

const char* toString(ErrorCode code) noexcept;

// CAN XL frame metadata as presented by the gateway driver.
struct FrameMeta {
    std::uint16_t priorityId = 0;  // 11-bit
    std::uint8_t sdt = 0;          // 8-bit SDU type
    std::uint8_t vcid = 0;         // 8-bit virtual CAN channel
    std::uint32_t af = 0;         // 32-bit acceptance field
    std::uint16_t dlc = 0;         // raw 11-bit DLC field; actual payload length is dlc + 1
};

// Decoded fixed-length CANsec Header (wire layout is big-endian, see encodeHeader).
struct CanSecHeader {
    std::uint8_t version = CANSEC_VERSION;
    CipherSuite suite = CipherSuite::Aes128Gcm;
    CipherMode mode = CipherMode::AuthEnc;
    bool sc = true;               // Secure Channel present flag
    std::uint32_t sci = 0;        // Secure Channel Identifier
    std::uint32_t pn = 0;         // Packet Number freshness counter
    std::uint32_t an = 1;        // Association Number (SA key generation)
};

// Encode/decode the 20-byte header. All access is byte-wise, so no alignment/endianness
// assumptions are made on the host.
bool encodeHeader(const CanSecHeader& header, Byte out[CANSEC_HEADER_SIZE]) noexcept;
bool parseHeader(const Byte* wire, std::size_t length, CanSecHeader& out) noexcept;

// Canonical AAD binding the full frame identity and the entire CANsec Header.
// Layout: magic "CSEC" | PriorityID u16BE | SDT u8 | VCID u8 | AF u32BE | DLC u16BE | header[20].
ByteVec buildBindingAad(const FrameMeta& meta,
                        const Byte* headerWire,
                        std::size_t headerLength);

// AEAD nonce derivation for the library profile: 64-bit per-SA salt || PN u32BE (12 bytes).
// PN is guaranteed unique for the life of an SA key because PN 0 is rejected and reaching
// 0xFFFFFFFF locks the SA until an explicit rotation installs fresh key + salt + AN.
GcmNonce makeNonce(const NonceSalt& salt, std::uint32_t pn) noexcept;

// Pluggable AEAD primitive. Integrators may inject AES-GCM from a platform crypto stack
// (CommonCrypto/CryptoKit, mbedTLS, ...) or any equivalent AEAD with a 16-byte tag.
class Aead {
public:
    virtual ~Aead() = default;

    // Seal plaintext. ciphertext has the same length as plaintext for GCM-style AEAD.
    virtual bool seal(const ByteVec& key,
                      const GcmNonce& nonce,
                      const ByteVec& aad,
                      const ByteVec& plaintext,
                      ByteVec& ciphertext,
                      AuthTag& tag) const = 0;

    // Verify tag and recover plaintext. Returns false on authentication/parameter failure.
    virtual bool open(const ByteVec& key,
                      const GcmNonce& nonce,
                      const ByteVec& aad,
                      const ByteVec& ciphertext,
                      const AuthTag& tag,
                      ByteVec& plaintext) const = 0;
};

// Self-contained AES-GCM (AES-128/192/256, 96-bit nonce, 128-bit tag) built from scratch.
// It exists so the library and its tests have zero external dependencies; production
// deployments may prefer the injected Aead implementation backed by hardware/OS crypto.
class AesGcmAead final : public Aead {
public:
    bool seal(const ByteVec& key,
              const GcmNonce& nonce,
              const ByteVec& aad,
              const ByteVec& plaintext,
              ByteVec& ciphertext,
              AuthTag& tag) const override;
    bool open(const ByteVec& key,
              const GcmNonce& nonce,
              const ByteVec& aad,
              const ByteVec& ciphertext,
              const AuthTag& tag,
              ByteVec& plaintext) const override;
};

// Sliding replay bitmap for one SCI. The bitmap tracks the W most recent PNs ending at the
// highest committed PN. Check is non-mutating; commit runs only after AEAD verification.
class ReplayWindow {
public:
    explicit ReplayWindow(std::size_t width = DEFAULT_REPLAY_WINDOW);

    std::size_t width() const noexcept;
    std::uint32_t highest() const noexcept;
    std::int64_t lowerBound() const noexcept;  // inclusive; may be negative before enough PNs

    enum class Verdict { Accept, Zero, Duplicate, Old };
    Verdict check(std::uint32_t pn) const noexcept;

    // Mark a previously checked PN as received and advance the window if needed.
    void commit(std::uint32_t pn);

    // True if pn is currently marked inside the window (test/inspection helper).
    bool contains(std::uint32_t pn) const noexcept;

    void reset(std::size_t width);

private:
    bool bitAt(std::size_t index) const noexcept;
    void setBit(std::size_t index);

    std::size_t width_;
    std::uint32_t highest_ = 0;  // 0 means no PN committed yet (PN 0 itself is illegal)
    std::vector<std::uint64_t> bits_;
};

// One policy entry for an enforced (VCID, PriorityID, AF) tuple.
struct PolicyRule {
    std::uint8_t vcid = 0;
    std::uint16_t priorityId = 0;
    std::uint32_t af = 0;
    bool enabled = true;
    CipherMode minMode = CipherMode::AuthOnly;  // channel minimum security level
    bool pinSci = false;                        // defense-in-depth channel binding
    std::uint32_t requiredSci = 0;

    bool matches(const FrameMeta& meta) const noexcept;
};

// Policy table keyed by the full (VCID, PriorityID, AF) tuple.
class PolicyTable {
public:
    void upsert(const PolicyRule& rule);
    bool erase(std::uint8_t vcid, std::uint16_t priorityId, std::uint32_t af);
    const PolicyRule* find(const FrameMeta& meta) const;
    std::size_t size() const noexcept;
    void clear() noexcept;

private:
    using Key = std::tuple<std::uint8_t, std::uint16_t, std::uint32_t>;
    std::map<Key, PolicyRule> rules_;
};

// Security Association material for one SCI / Association Number generation.
struct SaConfig {
    std::uint32_t sci = 0;
    std::uint32_t an = 1;
    CipherSuite suite = CipherSuite::Aes128Gcm;
    ByteVec key;                         // 16/24/32 bytes for AesGcmAead
    NonceSalt salt{};                    // per-SA 64-bit nonce prefix
    std::size_t windowWidth = DEFAULT_REPLAY_WINDOW;
};

// Runtime SA state: key material plus the per-SCI replay window and exhaustion lock.
class SecureAssociation {
public:
    explicit SecureAssociation(const SaConfig& config);

    const SaConfig& config() const noexcept;
    ReplayWindow& window() noexcept;
    const ReplayWindow& window() const noexcept;

    bool exhaustedLocked() const noexcept;
    void setExhaustedLocked(bool locked) noexcept;

    // Explicit key rotation: replace AN/key/salt and reset freshness state.
    void rotate(const SaConfig& config);

private:
    SaConfig config_;
    ReplayWindow window_;
    bool exhaustedLocked_ = false;
};

// One raised security event. The processor keeps a log and optionally fans it out
// to a gateway alarm sink (diagnostics / DTC / HMI downgrade warning).
struct Alarm {
    ErrorCode code = ErrorCode::Ok;
    std::uint8_t vcid = 0;
    std::uint16_t priorityId = 0;
    std::uint32_t af = 0;
    std::uint32_t sci = 0;
    std::uint32_t pn = 0;
    std::string detail;
};

using AlarmSink = std::function<void(const Alarm&)>;

struct VerifyResult {
    ErrorCode code = ErrorCode::Ok;
    bool accepted = false;   // frame authenticated, replay state committed, plaintext valid
    bool bypassed = false;    // tuple is not under CANsec policy; caller forwards the raw frame
    CanSecHeader header{};
    ByteVec plaintext;       // recovered SDU for accepted frames
    const PolicyRule* rule = nullptr;  // matched rule, owned by the PolicyTable
};

// Inbound CANsec validation engine used by the gateway RX path.
class CanSecProcessor {
public:
    CanSecProcessor(PolicyTable& policy, Aead& aead, AlarmSink sink = {});

    void setCanSecSdt(std::uint8_t sdt) noexcept;
    std::uint8_t canSecSdt() const noexcept;

    // Install or replace the SA for config.sci. Returns false for invalid window/key config.
    bool installSa(const SaConfig& config);

    // Explicit rotation to a new Association Number/key; clears the exhaustion lock and
    // resets the replay window. Creates the SA if it does not exist yet.
    bool rotateSa(std::uint32_t sci, const SaConfig& newConfig);
    bool removeSa(std::uint32_t sci);
    bool hasSa(std::uint32_t sci) const;
    const SecureAssociation* sa(std::uint32_t sci) const;
    bool saLocked(std::uint32_t sci) const;

    // Validate one CAN XL payload buffer. `payload` points at the full CAN XL data field
    // (CANsec Header + middle + tag) and `length` is its byte count (== meta.dlc + 1).
    VerifyResult verify(const FrameMeta& meta, const Byte* payload, std::size_t length);
    VerifyResult verify(const FrameMeta& meta, const ByteVec& payload);

    const std::vector<Alarm>& alarms() const noexcept;
    void clearAlarms();

private:
    void raiseAlarm_(const Alarm& alarm);

    PolicyTable& policy_;
    Aead& aead_;
    AlarmSink sink_;
    std::uint8_t cansecSdt_ = CANSEC_SDT_DEFAULT;
    std::map<std::uint32_t, std::unique_ptr<SecureAssociation>> associations_;
    std::vector<Alarm> alarms_;
};

// Outbound frame builder (TX path and tests). Maintains the per-SA Packet Number counter.
class CanSecSealer {
public:
    struct SealedFrame {
        FrameMeta meta;            // meta with sdt forced to CANsec marker and dlc set to payload.size()-1
        ByteVec payload;           // header + middle + tag, ready for the CAN XL data field
        std::uint32_t pn = 0;
        bool ok = false;
        ErrorCode code = ErrorCode::Ok;
    };

    CanSecSealer(Aead& aead, SaConfig config, std::uint8_t sdt = CANSEC_SDT_DEFAULT);

    void rotate(const SaConfig& config);
    const SaConfig& config() const noexcept;
    std::uint32_t nextPn() const noexcept;

    // Allocate the next PN (1, 2, ...) and seal. Refuses to allocate past exhaustion.
    SealedFrame seal(const FrameMeta& meta, const ByteVec& applicationPayload, CipherMode mode);

    // Seal with an explicit PN (used for out-of-order/replay/exhaustion tests and controlled TX).
    SealedFrame sealAtPn(const FrameMeta& meta,
                         const ByteVec& applicationPayload,
                         CipherMode mode,
                         std::uint32_t pn);

private:
    SealedFrame build(const FrameMeta& meta,
                      const ByteVec& applicationPayload,
                      CipherMode mode,
                      std::uint32_t pn);

    Aead& aead_;
    SaConfig config_;
    std::uint8_t sdt_;
    std::uint32_t nextPn_ = 1;
    bool txExhausted_ = false;
};

}  // namespace cansec
