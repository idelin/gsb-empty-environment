#pragma once

#include <cstdint>

#include "bacnet/clause24/key_ring.hpp"
#include "bacnet/clause24/replay.hpp"
#include "bacnet/clause24/wrapper.hpp"

namespace bacnet::clause24 {

struct EngineConfig {
    // Bidirectional clock drift tolerance in seconds: a Timestamp with
    // |timestamp - now| > skew is rejected.
    std::uint32_t clockSkewSeconds = 300;
    bool enforceTimestamp = true;
    bool requireAuthentication = true; // reject A=0 wrappers on receive
    bool enforceReplay = true;
};

struct SealRequest {
    std::uint8_t keyRevision = 0;
    std::uint16_t keyIdentifier = 0;
    std::uint32_t sourceDeviceInstance = 0;
    // 0 asks the engine allocator for the next MessageID; explicit values are
    // used as-is (the receiver window still validates them).
    std::uint32_t messageId = 0;
    // 0 asks the engine clock for the current timestamp.
    std::uint32_t timestamp = 0;
    BACnetAddress destination;
    BACnetAddress source;
    Bytes payload; // inner NPDU/APDU
    bool encrypt = true;
    bool authenticate = true;
    bool doNotUnwrap = false;
    bool doNotDecrypt = false;
};

struct OpenResult {
    WrapperHeader header;
    // Plaintext inner payload when E=0 or when E=1 and the wrapper was
    // decrypted.  When DoNotDecrypt=1 with E=1 this holds the raw ciphertext
    // and `decrypted` is false (router forward path).
    Bytes payload;
    bool encrypted = false;
    bool decrypted = false;
    bool authenticated = false;
    bool usedLegacyKey = false;
};

// Facade used by the BACnet network-layer send/receive engine.  One instance
// per router/endpoint owns the replay caches and MessageID allocators; the
// KeyRing is shared and may be driven by a key-management task.
class SecurityEngine {
public:
    SecurityEngine(KeyRing& ring, ClockFn clock, EngineConfig config = EngineConfig{});

    // Build a complete Security Wrapper frame (big-endian, trailing 16-byte
    // truncated HMAC when authenticated).
    Result<Bytes> seal(const SealRequest& request);

    // Parse, authenticate (constant-time), decrypt with constant-time padding
    // validation, check the timestamp window and the MessageID sliding
    // window.  State is mutated only after all cryptographic checks pass.
    Result<OpenResult> open(ByteView frame);

    ReplayCache& replayCache() { return replay_; }
    MessageIdAllocator& messageIds() { return allocator_; }
    const EngineConfig& config() const { return config_; }
    void resetReplay() { replay_.clear(); }

private:
    KeyRing& ring_;
    ClockFn clock_;
    EngineConfig config_;
    ReplayCache replay_;
    MessageIdAllocator allocator_;
};

} // namespace bacnet::clause24
