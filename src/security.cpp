#include "ghn/security.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ghn::security {
namespace {

void store16(std::vector<Byte>& data, std::size_t offset,
             std::uint16_t value) {
  data[offset] = static_cast<Byte>(value >> 8U);
  data[offset + 1] = static_cast<Byte>(value);
}

void store32(std::vector<Byte>& data, std::size_t offset,
             std::uint32_t value) {
  data[offset] = static_cast<Byte>(value >> 24U);
  data[offset + 1] = static_cast<Byte>(value >> 16U);
  data[offset + 2] = static_cast<Byte>(value >> 8U);
  data[offset + 3] = static_cast<Byte>(value);
}

void store48(std::vector<Byte>& data, std::size_t offset,
             std::uint64_t value) {
  for (std::size_t i = 0; i < 6; ++i) {
    data[offset + i] = static_cast<Byte>(value >> (8U * (5U - i)));
  }
}

std::uint16_t load16(const Byte* data) {
  return static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(data[0]) << 8U) |
      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load32(const Byte* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24U) |
         (static_cast<std::uint32_t>(data[1]) << 16U) |
         (static_cast<std::uint32_t>(data[2]) << 8U) |
         static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load48(const Byte* data) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 6; ++i) {
    value = (value << 8U) | static_cast<std::uint64_t>(data[i]);
  }
  return value;
}

void secureZero(Byte* data, std::size_t size) {
  volatile Byte* cursor = data;
  while (size != 0) {
    *cursor = 0;
    ++cursor;
    --size;
  }
}

void wipeKey(Key128& key) {
  secureZero(key.data(), key.size());
}

std::uint16_t replayKey(Byte source_did, Byte kid) {
  return static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(source_did) << 8U) |
      static_cast<std::uint16_t>(kid));
}

struct ReplayWindow {
  bool initialized{false};
  std::uint64_t highest{};
  std::uint64_t bitmap{};

  Status checkAndUpdate(std::uint64_t frame_counter) {
    if (!initialized) {
      initialized = true;
      highest = frame_counter;
      bitmap = 1;
      return Status::Ok;
    }

    if (frame_counter > highest) {
      const std::uint64_t advance = frame_counter - highest;
      if (advance >= 64U) {
        bitmap = 1;
      } else {
        bitmap = (bitmap << advance) | 1U;
      }
      highest = frame_counter;
      return Status::Ok;
    }

    const std::uint64_t distance = highest - frame_counter;
    if (distance >= 64U) {
      return Status::ReplayOutOfWindow;
    }
    const std::uint64_t mask = 1ULL << distance;
    if ((bitmap & mask) != 0U) {
      return Status::ReplayDetected;
    }
    bitmap |= mask;
    return Status::Ok;
  }
};

struct KeySlot {
  Byte kid{};
  Key128 key{};
  bool has_tx{false};
  std::uint64_t last_tx{};
  bool exhausted{false};
};

struct PeerState {
  std::optional<KeySlot> active;
  std::optional<KeySlot> next;
};

bool validKeyIndex(Byte kid) {
  return kid <= 0x0FU;
}

}  // namespace

const char* statusToString(Status status) {
  switch (status) {
    case Status::Ok:
      return "ok";
    case Status::InvalidArgument:
      return "invalid argument";
    case Status::FrameTooShort:
      return "frame too short";
    case Status::ReservedBitsSet:
      return "reserved header bits are non-zero";
    case Status::InvalidKeyIndex:
      return "key index is outside the 4-bit range";
    case Status::InvalidFrameCounter:
      return "frame counter is outside the 48-bit range";
    case Status::EncryptionDowngrade:
      return "encrypted frame was downgraded";
    case Status::DomainMismatch:
      return "domain identifier mismatch";
    case Status::DestinationMismatch:
      return "destination DID mismatch";
    case Status::NoActiveKey:
      return "peer has no active TEK";
    case Status::NoNextKey:
      return "peer has no pre-installed next TEK";
    case Status::UnknownKey:
      return "KID is unknown or revoked";
    case Status::AuthenticationFailed:
      return "authentication tag mismatch";
    case Status::ReplayDetected:
      return "frame counter was already received";
    case Status::ReplayOutOfWindow:
      return "frame counter is outside the replay window";
    case Status::CounterRegression:
      return "transmit frame counter did not increase";
    case Status::CounterExhausted:
      return "48-bit frame counter exhausted";
  }
  return "unknown status";
}

Status encodeSecurityHeader(const SecurityHeader& header,
                            std::vector<Byte>& encoded) {
  if (!validKeyIndex(header.kid)) {
    return Status::InvalidKeyIndex;
  }
  if (header.fc > kMaxFrameCounter) {
    return Status::InvalidFrameCounter;
  }

  encoded.assign(kSecurityHeaderSize, 0);
  store32(encoded, 0, header.dod);
  encoded[4] = header.source_did;
  encoded[5] = header.dest_did;
  store16(encoded, 6, static_cast<std::uint16_t>(header.em));
  encoded[8] = static_cast<Byte>(header.kid << 4U);
  store48(encoded, 9, header.fc);
  std::copy(header.tag.begin(), header.tag.end(), encoded.begin() + 15);
  return Status::Ok;
}

Status decodeSecurityHeader(const Byte* data, std::size_t size,
                            SecurityHeader& header) {
  if (data == nullptr || size < kSecurityHeaderSize) {
    return Status::FrameTooShort;
  }
  if ((data[8] & 0x0FU) != 0U) {
    return Status::ReservedBitsSet;
  }

  header.dod = load32(data);
  header.source_did = data[4];
  header.dest_did = data[5];
  header.em = static_cast<EncryptionMode>(load16(data + 6));
  header.kid = static_cast<Byte>(data[8] >> 4U);
  header.fc = load48(data + 9);
  std::copy(data + 15, data + 31, header.tag.begin());
  return Status::Ok;
}

Status decodeSecurityHeader(const std::vector<Byte>& data,
                            SecurityHeader& header) {
  return decodeSecurityHeader(data.empty() ? nullptr : data.data(), data.size(),
                              header);
}

Nonce13 makeCcmNonce(std::uint32_t dod, Byte source_did, std::uint64_t fc,
                     EncryptionMode em) {
  Nonce13 nonce{};
  const std::uint64_t bounded_fc = fc & kMaxFrameCounter;
  nonce[0] = static_cast<Byte>(dod >> 24U);
  nonce[1] = static_cast<Byte>(dod >> 16U);
  nonce[2] = static_cast<Byte>(dod >> 8U);
  nonce[3] = static_cast<Byte>(dod);
  nonce[4] = source_did;
  for (std::size_t i = 0; i < 6; ++i) {
    nonce[5 + i] = static_cast<Byte>(bounded_fc >> (8U * (5U - i)));
  }
  const std::uint16_t mode = static_cast<std::uint16_t>(em);
  nonce[11] = static_cast<Byte>(mode >> 8U);
  nonce[12] = static_cast<Byte>(mode);
  return nonce;
}

Nonce13 makeCcmNonce(const SecurityHeader& header) {
  return makeCcmNonce(header.dod, header.source_did, header.fc, header.em);
}

std::array<Byte, kAadSize> makeCcmAad(const SecurityHeader& header) {
  std::array<Byte, kAadSize> aad{};
  aad[0] = static_cast<Byte>(header.dod >> 24U);
  aad[1] = static_cast<Byte>(header.dod >> 16U);
  aad[2] = static_cast<Byte>(header.dod >> 8U);
  aad[3] = static_cast<Byte>(header.dod);
  aad[4] = header.source_did;
  aad[5] = header.dest_did;
  const std::uint16_t mode = static_cast<std::uint16_t>(header.em);
  aad[6] = static_cast<Byte>(mode >> 8U);
  aad[7] = static_cast<Byte>(mode);
  aad[8] = static_cast<Byte>((header.kid & 0x0FU) << 4U);
  return aad;
}

Status encryptFrame(const Key128& key, SecurityHeader header,
                    const std::vector<Byte>& plaintext,
                    std::vector<Byte>& frame) {
  if (header.em != EncryptionMode::Encrypted) {
    return Status::EncryptionDowngrade;
  }

  const std::array<Byte, kAadSize> aad = makeCcmAad(header);
  const std::vector<Byte> aad_bytes(aad.begin(), aad.end());
  std::vector<Byte> ciphertext;
  std::array<Byte, kAuthenticationTagSize> tag{};
  std::string error;
  if (!aes128CcmEncrypt(key, makeCcmNonce(header), aad_bytes, plaintext,
                        ciphertext, tag, kAuthenticationTagSize, &error)) {
    return Status::InvalidArgument;
  }
  header.tag = tag;

  std::vector<Byte> encoded_header;
  const Status status = encodeSecurityHeader(header, encoded_header);
  if (status != Status::Ok) {
    return status;
  }
  frame = std::move(encoded_header);
  frame.insert(frame.end(), ciphertext.begin(), ciphertext.end());
  return Status::Ok;
}

Status decryptFrame(const Key128& key, const std::vector<Byte>& frame,
                    SecurityHeader& header, std::vector<Byte>& plaintext) {
  const Status status = decodeSecurityHeader(frame, header);
  if (status != Status::Ok) {
    return status;
  }
  if (header.em != EncryptionMode::Encrypted) {
    return Status::EncryptionDowngrade;
  }

  const std::array<Byte, kAadSize> aad = makeCcmAad(header);
  const std::vector<Byte> aad_bytes(aad.begin(), aad.end());
  const std::vector<Byte> ciphertext(
      frame.begin() + static_cast<std::ptrdiff_t>(kSecurityHeaderSize),
      frame.end());
  std::vector<Byte> candidate;
  std::string error;
  if (!aes128CcmDecrypt(key, makeCcmNonce(header), aad_bytes, ciphertext,
                        header.tag, kAuthenticationTagSize, candidate,
                        &error)) {
    plaintext.clear();
    return Status::AuthenticationFailed;
  }
  plaintext = std::move(candidate);
  return Status::Ok;
}

struct SecurityNode::Impl {
  Impl(std::uint32_t domain, Byte device)
      : dod(domain), local_did(device) {}

  std::uint32_t dod;
  Byte local_did;
  mutable std::mutex mutex;
  std::map<Byte, PeerState> peers;
  std::map<std::uint16_t, ReplayWindow> replay_windows;

  KeySlot& requireActive(Byte peer_did, Status& status) {
    auto peer = peers.find(peer_did);
    if (peer == peers.end() || !peer->second.active.has_value()) {
      status = Status::NoActiveKey;
      return invalid_slot_;
    }
    return *peer->second.active;
  }

  KeySlot invalid_slot_{};
};

SecurityNode::SecurityNode(std::uint32_t dod, Byte local_did)
    : impl_(std::make_unique<Impl>(dod, local_did)) {}

SecurityNode::~SecurityNode() = default;
SecurityNode::SecurityNode(SecurityNode&&) noexcept = default;
SecurityNode& SecurityNode::operator=(SecurityNode&&) noexcept = default;

std::uint32_t SecurityNode::domainId() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->dod;
}

Byte SecurityNode::localDid() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->local_did;
}

Status SecurityNode::installActiveTek(Byte peer_did, Byte kid,
                                      const Key128& key) {
  if (!validKeyIndex(kid)) {
    return Status::InvalidKeyIndex;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  PeerState& peer = impl_->peers[peer_did];
  const bool same_active_kid =
      peer.active.has_value() && peer.active->kid == kid;
  KeySlot replacement{kid, key, false, 0, false};
  if (same_active_kid) {
    replacement.has_tx = peer.active->has_tx;
    replacement.last_tx = peer.active->last_tx;
    replacement.exhausted = peer.active->exhausted;
  } else if (peer.next.has_value() && peer.next->kid == kid) {
    replacement.has_tx = peer.next->has_tx;
    replacement.last_tx = peer.next->last_tx;
    replacement.exhausted = peer.next->exhausted;
  }

  if (peer.active.has_value() && peer.active->kid != kid) {
    impl_->replay_windows.erase(replayKey(peer_did, peer.active->kid));
    wipeKey(peer.active->key);
    peer.active.reset();
  }
  if (peer.next.has_value() && peer.next->kid == kid) {
    wipeKey(peer.next->key);
    peer.next.reset();
  }
  if (peer.active.has_value()) {
    wipeKey(peer.active->key);
  }
  peer.active = replacement;
  return Status::Ok;
}

Status SecurityNode::preloadNextTek(Byte peer_did, Byte kid,
                                    const Key128& key) {
  if (!validKeyIndex(kid)) {
    return Status::InvalidKeyIndex;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end() || !peer->second.active.has_value()) {
    return Status::NoActiveKey;
  }
  if (peer->second.active->kid == kid) {
    return Status::InvalidArgument;
  }
  const bool same_next_kid =
      peer->second.next.has_value() && peer->second.next->kid == kid;
  KeySlot replacement{kid, key, false, 0, false};
  if (same_next_kid) {
    replacement.has_tx = peer->second.next->has_tx;
    replacement.last_tx = peer->second.next->last_tx;
    replacement.exhausted = peer->second.next->exhausted;
  }
  if (peer->second.next.has_value()) {
    if (peer->second.next->kid != kid) {
      impl_->replay_windows.erase(
          replayKey(peer_did, peer->second.next->kid));
    }
    wipeKey(peer->second.next->key);
    peer->second.next.reset();
  }
  peer->second.next = replacement;
  return Status::Ok;
}

Status SecurityNode::promoteNextForTransmit(Byte peer_did) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end() || !peer->second.active.has_value()) {
    return Status::NoActiveKey;
  }
  if (!peer->second.next.has_value()) {
    return Status::NoNextKey;
  }

  const Byte old_kid = peer->second.active->kid;
  impl_->replay_windows.erase(replayKey(peer_did, old_kid));
  wipeKey(peer->second.active->key);
  peer->second.active = std::move(peer->second.next);
  peer->second.next.reset();
  return Status::Ok;
}

Status SecurityNode::revokeKey(Byte peer_did, Byte kid) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end()) {
    return Status::UnknownKey;
  }
  bool found = false;
  if (peer->second.active.has_value() && peer->second.active->kid == kid) {
    wipeKey(peer->second.active->key);
    peer->second.active.reset();
    found = true;
  }
  if (peer->second.next.has_value() && peer->second.next->kid == kid) {
    wipeKey(peer->second.next->key);
    peer->second.next.reset();
    found = true;
  }
  impl_->replay_windows.erase(replayKey(peer_did, kid));
  return found ? Status::Ok : Status::UnknownKey;
}

Status SecurityNode::removePeer(Byte peer_did) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end()) {
    return Status::UnknownKey;
  }
  if (peer->second.active.has_value()) {
    wipeKey(peer->second.active->key);
  }
  if (peer->second.next.has_value()) {
    wipeKey(peer->second.next->key);
  }
  impl_->peers.erase(peer);
  for (Byte kid = 0; kid < 16; ++kid) {
    impl_->replay_windows.erase(replayKey(peer_did, kid));
  }
  return Status::Ok;
}

std::optional<Byte> SecurityNode::activeKid(Byte peer_did) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end() || !peer->second.active.has_value()) {
    return std::nullopt;
  }
  return peer->second.active->kid;
}

std::optional<Byte> SecurityNode::nextKid(Byte peer_did) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto peer = impl_->peers.find(peer_did);
  if (peer == impl_->peers.end() || !peer->second.next.has_value()) {
    return std::nullopt;
  }
  return peer->second.next->kid;
}

std::optional<ReplayWindowSnapshot> SecurityNode::replayWindow(
    Byte source_did, Byte kid) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto window = impl_->replay_windows.find(replayKey(source_did, kid));
  if (window == impl_->replay_windows.end() || !window->second.initialized) {
    return std::nullopt;
  }
  return ReplayWindowSnapshot{true, window->second.highest};
}

ProtectResult SecurityNode::protect(Byte peer_did,
                                    const std::vector<Byte>& plaintext) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  ProtectResult result;
  Status status = Status::Ok;
  KeySlot& slot = impl_->requireActive(peer_did, status);
  if (status != Status::Ok) {
    result.status = status;
    return result;
  }
  if (slot.exhausted) {
    result.status = Status::CounterExhausted;
    return result;
  }

  const std::uint64_t frame_counter = slot.has_tx ? slot.last_tx + 1U : 0U;
  SecurityHeader header{};
  header.dod = impl_->dod;
  header.source_did = impl_->local_did;
  header.dest_did = peer_did;
  header.em = EncryptionMode::Encrypted;
  header.kid = slot.kid;
  header.fc = frame_counter;

  std::vector<Byte> frame;
  status = encryptFrame(slot.key, header, plaintext, frame);
  if (status != Status::Ok) {
    result.status = status;
    return result;
  }

  slot.has_tx = true;
  slot.last_tx = frame_counter;
  if (frame_counter == kMaxFrameCounter) {
    slot.exhausted = true;
  }

  SecurityHeader encoded_header{};
  decodeSecurityHeader(frame, encoded_header);
  result.status = Status::Ok;
  result.header = encoded_header;
  result.frame = std::move(frame);
  return result;
}

ProtectResult SecurityNode::protectWithCounter(
    Byte peer_did, std::uint64_t fc, const std::vector<Byte>& plaintext) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  ProtectResult result;
  Status status = Status::Ok;
  KeySlot& slot = impl_->requireActive(peer_did, status);
  if (status != Status::Ok) {
    result.status = status;
    return result;
  }
  if (fc > kMaxFrameCounter || slot.exhausted) {
    result.status = Status::CounterExhausted;
    return result;
  }
  if (slot.has_tx && fc <= slot.last_tx) {
    result.status = Status::CounterRegression;
    return result;
  }

  SecurityHeader header{};
  header.dod = impl_->dod;
  header.source_did = impl_->local_did;
  header.dest_did = peer_did;
  header.em = EncryptionMode::Encrypted;
  header.kid = slot.kid;
  header.fc = fc;

  std::vector<Byte> frame;
  status = encryptFrame(slot.key, header, plaintext, frame);
  if (status != Status::Ok) {
    result.status = status;
    return result;
  }

  slot.has_tx = true;
  slot.last_tx = fc;
  if (fc == kMaxFrameCounter) {
    slot.exhausted = true;
  }

  SecurityHeader encoded_header{};
  decodeSecurityHeader(frame, encoded_header);
  result.status = Status::Ok;
  result.header = encoded_header;
  result.frame = std::move(frame);
  return result;
}

UnprotectResult SecurityNode::unprotect(const Byte* data, std::size_t size) {
  if (data == nullptr) {
    UnprotectResult result;
    result.status = Status::FrameTooShort;
    return result;
  }
  return unprotect(std::vector<Byte>(data, data + size));
}

UnprotectResult SecurityNode::unprotect(const std::vector<Byte>& frame) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  UnprotectResult result;
  SecurityHeader header{};
  const Status header_status = decodeSecurityHeader(frame, header);
  if (header_status != Status::Ok) {
    result.status = header_status;
    return result;
  }
  if (header.dod != impl_->dod) {
    result.status = Status::DomainMismatch;
    return result;
  }
  if (header.dest_did != impl_->local_did) {
    result.status = Status::DestinationMismatch;
    return result;
  }
  if (header.em != EncryptionMode::Encrypted) {
    result.status = Status::EncryptionDowngrade;
    return result;
  }

  const auto peer = impl_->peers.find(header.source_did);
  if (peer == impl_->peers.end()) {
    result.status = Status::UnknownKey;
    return result;
  }

  const KeySlot* slot = nullptr;
  bool using_next = false;
  if (peer->second.active.has_value() &&
      peer->second.active->kid == header.kid) {
    slot = &*peer->second.active;
  } else if (peer->second.next.has_value() &&
             peer->second.next->kid == header.kid) {
    slot = &*peer->second.next;
    using_next = true;
  }
  if (slot == nullptr) {
    result.status = Status::UnknownKey;
    return result;
  }

  std::vector<Byte> plaintext;
  const Status decrypt_status = decryptFrame(slot->key, frame, header, plaintext);
  if (decrypt_status != Status::Ok) {
    result.status = decrypt_status;
    return result;
  }

  ReplayWindow& window =
      impl_->replay_windows[replayKey(header.source_did, header.kid)];
  const Status replay_status = window.checkAndUpdate(header.fc);
  if (replay_status != Status::Ok) {
    result.status = replay_status;
    return result;
  }

  if (using_next) {
    if (peer->second.active.has_value()) {
      const std::uint16_t old_replay_key =
          replayKey(header.source_did, peer->second.active->kid);
      wipeKey(peer->second.active->key);
      peer->second.active = std::move(peer->second.next);
      impl_->replay_windows.erase(old_replay_key);
    } else {
      peer->second.active = std::move(peer->second.next);
    }
    peer->second.next.reset();
    result.key_rotated = true;
  }

  result.status = Status::Ok;
  result.header = header;
  result.plaintext = std::move(plaintext);
  return result;
}

}  // namespace ghn::security
