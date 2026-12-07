#include "tetra_aie/gateway.hpp"

#include <cstring>

#include "tetra_aie/iv.hpp"
#include "tetra_aie/sha256.hpp"
#include "tetra_aie/stream_cipher.hpp"

namespace tetra {

namespace {

std::size_t dirIndex(Direction dir) {
  return dir == Direction::Downlink ? 1u : 0u;
}

std::array<std::uint8_t, 32> deriveSubKey(
    const std::array<std::uint8_t, 32>& session_key, const char* domain,
    std::size_t domain_len) {
  std::vector<std::uint8_t> label(domain, domain + domain_len);
  return hmacSha256(session_key.data(), session_key.size(), label.data(),
                    label.size());
}

// The MAC binds the slot IV (hence HN/MN/FN/SN and the direction bit) so a
// frame cannot be reflected onto the opposite link or another slot.
std::array<std::uint8_t, kSecurityMacLen>
computeMac(const std::array<std::uint8_t, 32>& int_key,
           const std::array<std::uint8_t, 16>& iv,
           const std::array<std::uint8_t, kSecurityHeaderLen>& header,
           const std::vector<std::uint8_t>& ciphertext) {
  std::vector<std::uint8_t> message(iv.begin(), iv.end());
  message.insert(message.end(), header.begin(), header.end());
  message.insert(message.end(), ciphertext.begin(), ciphertext.end());
  const auto full =
      hmacSha256(int_key.data(), int_key.size(), message.data(),
                 message.size());
  std::array<std::uint8_t, kSecurityMacLen> mac{};
  std::memcpy(mac.data(), full.data(), mac.size());
  return mac;
}

bool macEqual(const std::array<std::uint8_t, kSecurityMacLen>& a,
              const std::array<std::uint8_t, kSecurityMacLen>& b) {
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

} // namespace

void deriveSubKeys(const std::array<std::uint8_t, 32>& session_key,
                   std::array<std::uint8_t, 32>& enc_key,
                   std::array<std::uint8_t, 32>& int_key) {
  static constexpr char kEncDomain[] = "TETRA-AIE-ENC";
  static constexpr char kIntDomain[] = "TETRA-AIE-INT";
  enc_key = deriveSubKey(session_key, kEncDomain, sizeof(kEncDomain) - 1);
  int_key = deriveSubKey(session_key, kIntDomain, sizeof(kIntDomain) - 1);
}

SecurityGateway::SecurityGateway(Direction receive_direction,
                                 ChannelPolicy policy)
    : receive_direction_(receive_direction), policy_(policy) {}

FrameResult SecurityGateway::processFrame(
    const SlotAddress& slot, const std::vector<std::uint8_t>& frame) {
  FrameResult result;

  ParsedFrame parsed;
  if (!parseFrame(frame, parsed)) {
    result.verdict = Verdict::RejectMalformed;
    return result;
  }
  const SecurityHeader& header = parsed.header;

  // Channel policy: cleartext and class downgrade.
  if (header.cls == SecurityClass::Clear) {
    if (!policy_.allow_cleartext) {
      result.verdict = Verdict::RejectCleartext;
      return result;
    }
  } else if (static_cast<std::uint8_t>(header.cls) <
             static_cast<std::uint8_t>(policy_.minimum_class)) {
    result.verdict = Verdict::RejectDowngrade;
    return result;
  }

  // Direction reflection defence.
  if (slot.dir != receive_direction_) {
    result.verdict = Verdict::RejectReflection;
    return result;
  }

  // Hyperframe rollback and slot replay defence (per direction).
  const std::size_t di = dirIndex(slot.dir);
  if (have_accepted_[di]) {
    const SlotAddress& last = last_accepted_[di];
    if (slot.hn < last.hn) {
      result.verdict = Verdict::RejectRollback;
      return result;
    }
    if (slot <= last) {
      result.verdict = Verdict::RejectReplay;
      return result;
    }
  }

  if (header.cls == SecurityClass::Clear) {
    // Policy explicitly permits cleartext: pass through.
    result.verdict = Verdict::Accepted;
    result.plaintext = parsed.payload;
    last_accepted_[di] = slot;
    have_accepted_[di] = true;
    return result;
  }

  // Key lifecycle: activate pending keys exactly at this frame boundary.
  key_store_.onFrameBoundary(slot);

  std::array<std::uint8_t, 32> session_key{};
  const KeyStatus status =
      key_store_.sessionKey(header.key_type, header.key_number, session_key);
  switch (status) {
  case KeyStatus::Ok:
    break;
  case KeyStatus::Revoked:
    result.verdict = Verdict::RejectRevokedKey;
    return result;
  case KeyStatus::NotFound:
  case KeyStatus::NotYetActive:
    result.verdict = Verdict::RejectNoKey;
    return result;
  }

  std::array<std::uint8_t, 32> enc_key{};
  std::array<std::uint8_t, 32> int_key{};
  deriveSubKeys(session_key, enc_key, int_key);

  const auto iv = deriveSlotIv(slot);
  const auto expected_mac =
      computeMac(int_key, iv, parsed.header_bytes, parsed.payload);
  if (!macEqual(expected_mac, header.mac)) {
    result.verdict = Verdict::RejectBadMac;
    return result;
  }

  result.plaintext = applyStreamCipher(enc_key, iv, parsed.payload);
  result.verdict = Verdict::Accepted;
  last_accepted_[di] = slot;
  have_accepted_[di] = true;
  return result;
}

std::vector<std::uint8_t>
SecurityGateway::buildFrame(const KeyStore& store, const SlotAddress& slot,
                            SecurityClass cls, KeyType key_type,
                            std::uint8_t key_number,
                            const std::vector<std::uint8_t>& plaintext) {
  SecurityHeader header;
  header.cls = cls;
  if (cls == SecurityClass::Clear) {
    header.key_type = KeyType::None;
    header.key_number = 0;
    header.encrypted = false;
    header.mac_present = false;
    const auto prefix = serializeHeaderPrefix(header);
    std::vector<std::uint8_t> frame(prefix.begin(), prefix.end());
    frame.insert(frame.end(), plaintext.begin(), plaintext.end());
    return frame;
  }

  header.key_type = key_type;
  header.key_number = key_number;
  header.encrypted = true;
  header.mac_present = true;

  std::array<std::uint8_t, 32> session_key{};
  if (store.sessionKey(key_type, key_number, session_key) != KeyStatus::Ok) {
    return {};
  }
  std::array<std::uint8_t, 32> enc_key{};
  std::array<std::uint8_t, 32> int_key{};
  deriveSubKeys(session_key, enc_key, int_key);

  const auto iv = deriveSlotIv(slot);
  const auto ciphertext = applyStreamCipher(enc_key, iv, plaintext);

  const auto prefix = serializeHeaderPrefix(header);
  header.mac = computeMac(int_key, iv, prefix, ciphertext);

  std::vector<std::uint8_t> frame(prefix.begin(), prefix.end());
  frame.insert(frame.end(), header.mac.begin(), header.mac.end());
  frame.insert(frame.end(), ciphertext.begin(), ciphertext.end());
  return frame;
}

} // namespace tetra
