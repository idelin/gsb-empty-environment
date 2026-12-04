#pragma once

#include <array>
#include <cstdint>
#include <unordered_map>
#include "wapi/sm4.hpp"
#include "wapi/types.hpp"
#include "wapi/uint128.hpp"

namespace wapi {

// WPI frame header (18 bytes), big-endian on the wire:
//   KeyIdx(1) Reserved(1) PN(16).
inline constexpr std::size_t kWpiHeaderSize = 18;

// Direction of a unicast flow relative to the WPI endpoint. The packet-number
// parity space is partitioned by direction.
enum class WpiDirection : uint8_t {
    kEven = 0,  // PN least-significant bit must be 0
    kOdd = 1,   // PN least-significant bit must be 1
};

struct WpiHeader {
    uint8_t keyIndex = 0;       // 5-bit key index (1..31)
    bool multicast = false;     // KeyIdx bit 7
    uint8_t reserved = 0;
    U128 packetNumber{};
};

struct WpiKey {
    std::array<uint8_t, 16> dataKey{};   // SM4-OFB confidentiality key
    std::array<uint8_t, 16> micKey{};    // SM4-CBC-MAC integrity key
};

// Parse a WPI header from exactly kWpiHeaderSize bytes.
Status parseWpiHeader(const uint8_t* frame, std::size_t frameLen, WpiHeader& out) noexcept;

// Serialise a WPI header.
Status encodeWpiHeader(const WpiHeader& hdr, uint8_t out[kWpiHeaderSize]) noexcept;

// Per-key replay / ordering state.
struct PnState {
    bool initialised = false;
    U128 lastPn{};
};

// Embeddable WPI data-plane engine. Keys are registered explicitly so that an
// unknown KeyIdx is rejected rather than implicitly trusted.
class WpiEngine {
public:
    // keyIndex range: 1..31.
    Status installKey(uint8_t keyIndex, const WpiKey& key);
    bool hasKey(uint8_t keyIndex) const;

    // ---- Protect (sender side) -------------------------------------------------
    // Produces a complete frame: WPI header || outer header || ciphertext || MIC.
    // headerBytes are the authenticated plaintext frame header (e.g. the MAC
    // header that WPI protects); payload is the encrypted data unit. The outer
    // header length is stored in one byte and is covered by the CBC-MAC.
    // For multicast, pass direction kEven (parity is not applied).
    Status protect(uint8_t keyIndex,
                   bool multicast,
                   WpiDirection direction,
                   const Bytes& headerBytes,
                   const Bytes& payload,
                   Bytes& outFrame);

    // ---- Unprotect (receiver side) --------------------------------------------
    // Accepts a frame produced by protect() and validates reserved bytes, key
    // membership, PN ordering/parity and the CBC-MAC before decrypting. The
    // recovered authenticated outer header is returned in headerBytes.
    Status unprotect(const Bytes& frame,
                     WpiDirection direction,
                     Bytes& headerBytes,
                     Bytes& payload);

    // Accessors primarily for tests / diagnostics.
    const PnState* state(uint8_t keyIndex) const;
    void resetState(uint8_t keyIndex);

private:
    struct KeySlot {
        WpiKey key;
        PnState tx;
        PnState rx;
    };
    std::unordered_map<uint8_t, KeySlot> slots_;

    Status validateAndAdvance(PnState& st,
                              bool multicast,
                              WpiDirection direction,
                              U128 pn,
                              bool receive);
};

}  // namespace wapi
