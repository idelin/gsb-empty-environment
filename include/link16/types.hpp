#pragma once

#include <array>
#include <cstdint>

namespace link16 {

// Wire protocol version implemented by this engine.
constexpr uint8_t kProtocolVersion = 1;

// Fixed sizes (bytes).
constexpr uint32_t kKeySize = 32;        // CVLL / provisioned root key size
constexpr uint32_t kTagSize = 32;        // HMAC-SHA256 integrity tag
constexpr uint32_t kOuterHeaderSize = 32;
constexpr uint32_t kJHeaderSize = 16;

// Outer frame magic: ASCII "L16J" (Link 16 J-series secured frame).
constexpr uint32_t kFrameMagic = 0x4C31364Au;

// Default Link 16 time geometry (MIL-STD-6016 time hierarchy).
constexpr uint32_t kDefaultSlotsPerFrame = 1536; // 1536 * 7.8125 ms = 12 s
constexpr uint32_t kDefaultFramesPerEpoch = 64;  // 64 frames per epoch
constexpr uint64_t kDefaultSlotsPerEpoch =
    static_cast<uint64_t>(kDefaultSlotsPerFrame) * kDefaultFramesPerEpoch;

// Outer frame flag bits.
constexpr uint8_t kFlagEncrypted = 0x01;            // protected layers use CVLL stream cipher
constexpr uint8_t kFlagAuthenticated = 0x02;         // both MIC tags present and verified
constexpr uint8_t kFlagPlaintextDowngrade = 0x04;   // peer requests/claims plaintext operation
constexpr uint8_t kFlagJSeries = 0x08;              // frame carries a J-series message
constexpr uint8_t kFlagKnownMask = 0x0F;

enum class KeyLayer : uint8_t {
    Transport = 0, // Transport-layer CVLL: outer frame / J-header protection and transport MIC
    Message = 1,    // Message-layer CVLL: J payload encryption and message MIC
};

const char* keyLayerName(KeyLayer layer);

// Why an inbound frame was discarded. `None` means the frame was accepted.
enum class RejectReason : uint8_t {
    None = 0,
    MalformedFrame,         // truncated / bad lengths / trailing bytes / unparseable
    BadMagic,               // not a Link 16 secured frame
    UnsupportedVersion,     // unknown protocol version
    BadFlags,               // reserved/undefined flag bits
    PlaintextDowngrade,     // plaintext or downgrade attempt under strict policy
    BadSlotCoordinate,      // Epoch/Frame/Slot outside configured geometry
    StaleSlot,              // coordinate older than the sliding window floor
    Replay,                 // coordinate already committed in the replay bitmap
    KeyPeriodInvalid,       // CVLL period id does not match the slot schedule / period expired
    UnknownKeyPeriod,       // key period unavailable to this engine
    TransportAuthFailed,    // constant-time transport MIC mismatch
    MessageAuthFailed,       // constant-time message MIC mismatch (inner layer)
    JHeaderInvalid,         // authenticated J-header failed canonical validation
    PayloadTooLarge,        // payload exceeds configured ceiling
};

const char* rejectReasonName(RejectReason reason);

// Epoch / Frame / Slot three-level timeslot coordinate.
struct SlotCoordinate {
    uint64_t epoch = 0;
    uint32_t frame = 0;
    uint32_t slot = 0;

    // Geometry maps the three-level coordinate onto a monotonic linear slot index.
    uint64_t linear(const struct TimeGeometry& geometry) const;
    static SlotCoordinate fromLinear(uint64_t linearSlot, const struct TimeGeometry& geometry);

    bool isValid(const struct TimeGeometry& geometry) const;
    bool operator==(const SlotCoordinate& other) const;
    bool operator!=(const SlotCoordinate& other) const;
};

struct TimeGeometry {
    uint32_t slotsPerFrame = kDefaultSlotsPerFrame;
    uint32_t framesPerEpoch = kDefaultFramesPerEpoch;
};

// Engine tuning parameters. Rotation intervals are measured in linear slots and
// default to the natural hierarchy boundaries: transport CVLL rotates every
// Frame, message CVLL rotates every Epoch.
struct EngineConfig {
    TimeGeometry geometry{};
    uint32_t replayWindowSlots = 4096; // sliding anti-replay bitmap capacity
    uint64_t transportRotationSlots = kDefaultSlotsPerFrame;
    uint64_t messageRotationSlots = kDefaultSlotsPerEpoch;
    bool requireSecureFrame = true;    // reject frames without Encrypted|Authenticated
    uint32_t maxPayloadBytes = 65536;
};

// Provisioned COMSEC root material for the two CVLL layers. Each per-period
// CVLL is derived from its root via domain-separated HMAC-SHA256.
struct RootKeyMaterial {
    std::array<uint8_t, kKeySize> transportRoot{};
    std::array<uint8_t, kKeySize> messageRoot{};
};

} // namespace link16
