#include "tetra_aie/key_store.hpp"

#include <cstring>

#include "tetra_aie/sha256.hpp"

namespace tetra {

namespace {

bool validKmmKeyType(std::uint8_t value) {
  return value >= static_cast<std::uint8_t>(KeyType::SCK) &&
         value <= static_cast<std::uint8_t>(KeyType::CCK);
}

// Activation points compare on the frame boundary only (hn/mn/fn).
bool boundaryReached(const SlotAddress& activation, const SlotAddress& now) {
  return std::tie(now.hn, now.mn, now.fn) >=
         std::tie(activation.hn, activation.mn, activation.fn);
}

} // namespace

bool KeyStore::applyKmmPdu(const std::vector<std::uint8_t>& pdu) {
  if (pdu.size() < kKmmHeaderLen) {
    return false;
  }
  const std::uint8_t kmm_type = pdu[0];
  if (!validKmmKeyType(pdu[1])) {
    return false;
  }
  const auto key_type = static_cast<KeyType>(pdu[1]);
  const std::uint8_t key_number = pdu[2];
  const KeyId id{key_type, key_number};

  if (kmm_type == kKmmRevoke) {
    auto it = records_.find(id);
    if (it == records_.end()) {
      return false;
    }
    it->second.state = KeyState::Revoked;
    it->second.key.fill(0);
    it->second.key_len = 0;
    return true;
  }

  if (kmm_type != kKmmProvision) {
    return false;
  }
  const std::size_t key_len = pdu[7];
  if (key_len == 0 || key_len > kMaxKeyLen ||
      pdu.size() != kKmmHeaderLen + key_len) {
    return false;
  }

  KeyRecord record;
  record.state = KeyState::Provisioned;
  record.activation.hn =
      static_cast<std::uint16_t>((pdu[3] << 8) | pdu[4]);
  record.activation.mn = pdu[5];
  record.activation.fn = pdu[6];
  record.key_len = key_len;
  std::memcpy(record.key.data(), pdu.data() + kKmmHeaderLen, key_len);
  records_[id] = record;
  return true;
}

void KeyStore::onFrameBoundary(const SlotAddress& slot) {
  now_ = slot;
  for (auto& entry : records_) {
    KeyRecord& record = entry.second;
    if (record.state != KeyState::Provisioned ||
        !boundaryReached(record.activation, now_)) {
      continue;
    }
    // Atomic switch: retire the currently active key of the same type,
    // then promote the pending one.
    for (auto& other : records_) {
      if (other.first.first == entry.first.first &&
          other.second.state == KeyState::Active) {
        other.second.state = KeyState::Retired;
      }
    }
    record.state = KeyState::Active;
  }
}

const KeyStore::KeyRecord* KeyStore::find(KeyType type,
                                          std::uint8_t number) const {
  const auto it = records_.find(KeyId{type, number});
  return it == records_.end() ? nullptr : &it->second;
}

KeyStatus KeyStore::rawKey(KeyType type, std::uint8_t number,
                           std::array<std::uint8_t, 32>& out) const {
  const KeyRecord* record = find(type, number);
  if (record == nullptr) {
    return KeyStatus::NotFound;
  }
  switch (record->state) {
  case KeyState::Revoked:
    return KeyStatus::Revoked;
  case KeyState::Provisioned:
    return KeyStatus::NotYetActive;
  case KeyState::Active:
  case KeyState::Retired:
    break;
  }
  out.fill(0);
  std::memcpy(out.data(), record->key.data(), record->key_len);
  return KeyStatus::Ok;
}

KeyStatus KeyStore::sessionKey(KeyType type, std::uint8_t number,
                               std::array<std::uint8_t, 32>& out) const {
  if (type == KeyType::SCK) {
    return rawKey(KeyType::SCK, number, out);
  }
  if (type != KeyType::DCK && type != KeyType::GCK) {
    return KeyStatus::NotFound;
  }

  // Class 3: locate the active CCK that modifies DCK/GCK.
  const KeyRecord* cck = nullptr;
  for (const auto& entry : records_) {
    if (entry.first.first == KeyType::CCK &&
        entry.second.state == KeyState::Active) {
      cck = &entry.second;
      break;
    }
  }
  if (cck == nullptr) {
    return KeyStatus::NotFound;
  }

  std::array<std::uint8_t, 32> raw{};
  const KeyStatus status = rawKey(type, number, raw);
  if (status != KeyStatus::Ok) {
    return status;
  }

  static constexpr char kDckDomain[] = "TETRA-C3-DCK";
  static constexpr char kGckDomain[] = "TETRA-C3-GCK";
  const char* domain = type == KeyType::DCK ? kDckDomain : kGckDomain;
  const std::size_t domain_len = type == KeyType::DCK
                                     ? sizeof(kDckDomain) - 1
                                     : sizeof(kGckDomain) - 1;

  std::vector<std::uint8_t> message(domain_len + raw.size());
  for (std::size_t i = 0; i < domain_len; ++i) {
    message[i] = static_cast<std::uint8_t>(domain[i]);
  }
  std::memcpy(message.data() + domain_len, raw.data(), raw.size());
  out = hmacSha256(cck->key.data(), cck->key_len, message.data(),
                   message.size());
  return KeyStatus::Ok;
}

KeyState KeyStore::stateOf(KeyType type, std::uint8_t number) const {
  const KeyRecord* record = find(type, number);
  return record == nullptr ? KeyState::Revoked : record->state;
}

bool KeyStore::hasRecord(KeyType type, std::uint8_t number) const {
  return find(type, number) != nullptr;
}

} // namespace tetra
