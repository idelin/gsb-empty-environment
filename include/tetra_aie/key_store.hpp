#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <vector>

#include "tetra_aie/types.hpp"

namespace tetra {

// Lifecycle of a single key record.
enum class KeyState {
  Provisioned, // stored, waiting for its activation frame boundary
  Active,      // currently usable for new traffic
  Retired,     // superseded; decrypt-only grace until revoked
  Revoked,     // withdrawn; any use is a replay attack
};

enum class KeyStatus {
  Ok,
  NotFound,     // no record for this (type, number)
  NotYetActive, // provisioned but activation boundary not reached
  Revoked,      // record exists but has been revoked
};

// Key management PDU (big-endian):
//
//   octet 0:    KMM type (1 = provision, 2 = revoke)
//   octet 1:    key type (1 SCK, 2 DCK, 3 GCK, 4 CCK)
//   octet 2:    key number (SCKN / GCKN / CCKN; 0 for DCK)
//   octets 3-4: activation hyperframe number (u16, big endian)
//   octet 5:    activation multiframe number
//   octet 6:    activation frame number
//   octet 7:    key length in octets (1..32 for provision, 0 for revoke)
//   octets 8..: key material
//
// The activation slot (HN/MN/FN) names the frame boundary at which the key
// becomes active; the switch is applied atomically by onFrameBoundary().
constexpr std::size_t kKmmHeaderLen = 8;
constexpr std::size_t kMaxKeyLen = 32;
constexpr std::uint8_t kKmmProvision = 1;
constexpr std::uint8_t kKmmRevoke = 2;

class KeyStore {
public:
  // Parses and applies a key management PDU. Returns false on malformed
  // input; malformed PDUs leave the store unchanged.
  bool applyKmmPdu(const std::vector<std::uint8_t>& pdu);

  // Advances the key hierarchy clock to the given slot. Keys whose
  // activation boundary has been reached become Active atomically, and the
  // previously active key of the same type becomes Retired.
  void onFrameBoundary(const SlotAddress& slot);

  // Resolves the 256-bit session key for an air-interface frame.
  // Class 3 keys are combined with the active CCK (MGCK analogue):
  //   DCK path: HMAC-SHA-256(CCK, "TETRA-C3-DCK" || DCK)
  //   GCK path: HMAC-SHA-256(CCK, "TETRA-C3-GCK" || GCK)
  KeyStatus sessionKey(KeyType type, std::uint8_t number,
                       std::array<std::uint8_t, 32>& out) const;

  KeyState stateOf(KeyType type, std::uint8_t number) const;
  bool hasRecord(KeyType type, std::uint8_t number) const;

private:
  struct KeyRecord {
    KeyState state = KeyState::Provisioned;
    SlotAddress activation{}; // only hn/mn/fn are significant
    std::array<std::uint8_t, kMaxKeyLen> key{};
    std::size_t key_len = 0;
  };

  using KeyId = std::pair<KeyType, std::uint8_t>;

  const KeyRecord* find(KeyType type, std::uint8_t number) const;
  KeyStatus rawKey(KeyType type, std::uint8_t number,
                   std::array<std::uint8_t, 32>& out) const;

  std::map<KeyId, KeyRecord> records_;
  SlotAddress now_{};
};

} // namespace tetra
