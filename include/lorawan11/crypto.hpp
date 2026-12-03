// LoRaWAN MIC construction/verification and LoRaWAN 1.0/1.1 key derivation.
// All cryptography is the in-tree AES-128/AES-CMAC implementation.
#pragma once

#include "lorawan11/aes.hpp"
#include "lorawan11/frame.hpp"  // Direction
#include "lorawan11/types.hpp"

namespace lorawan11 {

// ---------------------------------------------------------------------------
// Data-frame MIC blocks
// ---------------------------------------------------------------------------

// Build the canonical B0 prefix (16 octets) used by the data-frame MIC:
//   [0]      0x49
//   [1]      Dir (0 uplink / 1 downlink)
//   [2]      0x00
//   [3..6]   DevAddr, little-endian
//   [7..10]  FCnt (full 32-bit), little-endian
//   [11]     0x00
//   [12..13] len(msg) (MHDR | MACPayload), little-endian
//   [14..15] 0x00
// The MIC is AES-CMAC(key, B0 || msg); the legacy/1.0 MIC is its first 4
// octets. This is the same 16-octet prefix used by LoRaMac-node and the
// major LoRaWAN stacks.
Mic4 computeDataMicB0(const Key128& key, Direction direction,
                      uint32_t devAddr, uint32_t fcnt32, ByteView message);

bool verifyDataMicB0(const Key128& key, Direction direction,
                     uint32_t devAddr, uint32_t fcnt32, ByteView message,
                     ByteView expectedMic);

// Join-request / join-accept MIC: plain AES-CMAC over MHDR | join payload
// (no B0 prefix), truncated to the first 4 octets. For LoRaWAN 1.1 the key
// is NwkKey (JoinRequest) or JSIntKey (JoinAccept, over the decrypted body);
// for 1.0.x both use AppKey.
Mic4 computeJoinMic(const Key128& key, ByteView message);

bool verifyJoinMic(const Key128& key, ByteView message, ByteView expectedMic);

// ---------------------------------------------------------------------------
// LoRaWAN 1.1 dual uplink MIC (L2 1.1 section 4.4.2)
// ---------------------------------------------------------------------------
//
// The 4-octet on-wire MIC of a 1.1 uplink data frame is the concatenation of
// two independent 2-octet CMAC truncations:
//
//   wireMic[0..1] = cmacS[0..1]  (service half, SNwkSIntKey, block B1)
//   wireMic[2..3] = cmacF[0..1]  (forwarding half, FNwkSIntKey, block B0)
//
// The Forwarding NS only holds FNwkSIntKey and can verify the forwarding
// half; the Serving NS holds both keys and verifies the service half (which
// additionally binds radio metadata and the acknowledged downlink counter).
struct UplinkMicParams {
    uint16_t confFcnt = 0;  // ConfFCnt: acknowledged downlink FCnt16, else 0
    uint8_t txDr = 0;       // uplink data rate index (gateway metadata)
    uint8_t txCh = 0;       // uplink channel index (gateway metadata)
    Direction direction = Direction::Uplink;
    uint32_t devAddr = 0;
    uint32_t fcntUp = 0;    // restored full 32-bit FCntUp
};

// Service block B1 (16 octets) for the SNwkSIntKey half.
Key128 buildServiceBlockB1(const UplinkMicParams& params);

// Forwarding block B0 for the FNwkSIntKey half (same layout as the legacy B0
// with Dir=uplink and the full FCntUp).
Key128 buildForwardingBlockB0(const UplinkMicParams& params,
                              std::size_t messageLength);

// Build the complete 4-byte dual MIC for a 1.1 uplink frame.
Mic4 computeUplinkDualMic(const Key128& fNwkSIntKey,
                           const Key128& sNwkSIntKey,
                           const UplinkMicParams& params, ByteView message);

// Verify only the forwarding half (wire MIC bytes [2..3]) with FNwkSIntKey
// over B0 || message. This is the fNS "verify-and-forward" gate.
bool verifyForwardingMicHalf(const Key128& fNwkSIntKey,
                             const UplinkMicParams& params, ByteView message,
                             ByteView wireMic);

// Verify only the service half (wire MIC bytes [0..1]) with SNwkSIntKey over
// B1 || message. This is the serving MAC engine integrity gate.
bool verifyServiceMicHalf(const Key128& sNwkSIntKey,
                          const UplinkMicParams& params, ByteView message,
                          ByteView wireMic);

// Verify both halves independently and report the separated results.
struct DualMicCheck {
    bool forwardingValid = false;
    bool serviceValid = false;
    bool bothValid() const { return forwardingValid && serviceValid; }
};

DualMicCheck verifyUplinkDualMic(const Key128& fNwkSIntKey,
                                 const Key128& sNwkSIntKey,
                                 const UplinkMicParams& params,
                                 ByteView message, ByteView wireMic);

// ---------------------------------------------------------------------------
// Key derivation
// ---------------------------------------------------------------------------

// LoRaWAN 1.1 session/join key derivation (L2 1.1 section 6.1.2). Each key is
// a single AES-128-ECB encryption of the 16-octet block
//   label | JoinNonce[0..2] (wire order) | JoinEUI[0..7] (wire order)
//         | DevNonce[0..1] (little-endian) | 0x00 0x00
// Label assignments:
//   0x01 FNwkSIntKey  (from NwkKey)
//   0x02 SNwkSIntKey  (from NwkKey)
//   0x03 NwkSEncKey   (from NwkKey)
//   0x04 AppSKey      (from AppKey)
//   0x05 JSEncKey     (from NwkKey)
//   0x06 JSIntKey     (from NwkKey)
Key128 deriveKey11(const Key128& rootKey, uint8_t label, uint32_t joinNonce24,
                   const Eui64& joinEuiWire, uint16_t devNonce);

struct SessionKeys11 {
    Key128 fNwkSIntKey{};
    Key128 sNwkSIntKey{};
    Key128 nwkSEncKey{};
    Key128 appSKey{};
    Key128 jsEncKey{};
    Key128 jsIntKey{};
};

SessionKeys11 deriveSessionKeys11(const Key128& nwkKey, const Key128& appKey,
                                 uint32_t joinNonce24,
                                 const Eui64& joinEuiWire, uint16_t devNonce);

// LoRaWAN 1.0.x derivation: AES-128-ECB(AppKey,
//   label | AppNonce[0..2] | NetID[0..2] | DevNonce[0..1] | 0x00*7)
// label 0x01 -> NwkSKey, label 0x02 -> AppSKey.
Key128 deriveKey10(const Key128& appKey, uint8_t label, uint32_t appNonce24,
                   const uint8_t netId[3], uint16_t devNonce);

struct SessionKeys10 {
    Key128 nwkSKey{};
    Key128 appSKey{};
};

SessionKeys10 deriveSessionKeys10(const Key128& appKey, uint32_t appNonce24,
                                 const uint8_t netId[3], uint16_t devNonce);

}  // namespace lorawan11
