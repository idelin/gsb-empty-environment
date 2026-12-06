#include "shim6/validator.hpp"

#include <cstring>
#include <limits>
#include <utility>

#include "shim6/hmac.hpp"

namespace shim6 {

namespace {

constexpr std::string_view kDomain = "shim6-responder-validator-v1";

void appendAddress(Bytes& output, const Ipv6Address& address) {
    appendRaw(output, address.bytes.data(), address.bytes.size());
}

} // namespace

Bytes ValidatorClaims::canonicalBytes() const {
    Bytes output;
    output.reserve(kDomain.size() + 4 + 8 + 32 + 8 + 8 + 4 + 4);
    appendRaw(output, reinterpret_cast<const std::uint8_t*>(kDomain.data()), kDomain.size());
    appendBe32(output, key_id);
    appendBe64(output, issued_at);
    appendAddress(output, initiator_ulid);
    appendAddress(output, responder_ulid);
    appendBe64(output, initiator_tag);
    appendBe64(output, responder_tag);
    appendBe32(output, initiator_nonce);
    appendBe32(output, responder_nonce);
    return output;
}

bool ValidatorClaims::sameBinding(const ValidatorClaims& other) const {
    return key_id == other.key_id && issued_at == other.issued_at &&
           initiator_ulid == other.initiator_ulid && responder_ulid == other.responder_ulid &&
           initiator_tag == other.initiator_tag && responder_tag == other.responder_tag &&
           initiator_nonce == other.initiator_nonce &&
           responder_nonce == other.responder_nonce;
}

ValidatorClaims ValidatorToken::claims() const {
    ValidatorClaims claims;
    claims.key_id = key_id;
    claims.issued_at = issued_at;
    claims.initiator_ulid = initiator_ulid;
    claims.responder_ulid = responder_ulid;
    claims.initiator_tag = initiator_tag;
    claims.responder_tag = responder_tag;
    claims.initiator_nonce = initiator_nonce;
    claims.responder_nonce = responder_nonce;
    return claims;
}

Bytes ValidatorToken::encode() const {
    Bytes wire;
    wire.reserve(kEncodedSize);
    wire.push_back(version);
    appendBe32(wire, key_id);
    appendBe64(wire, issued_at);
    appendAddress(wire, initiator_ulid);
    appendAddress(wire, responder_ulid);
    appendBe64(wire, initiator_tag);
    appendBe64(wire, responder_tag);
    appendBe32(wire, initiator_nonce);
    appendBe32(wire, responder_nonce);
    appendRaw(wire, mac.data(), mac.size());
    return wire;
}

Result<ValidatorToken> ValidatorToken::decode(const Bytes& wire) {
    if (wire.size() != kEncodedSize) {
        return Result<ValidatorToken>(ProtocolError::ValidatorEncoding,
                                     "Responder Validator has invalid length");
    }
    if (wire[0] != kVersion) {
        return Result<ValidatorToken>(ProtocolError::ValidatorEncoding,
                                     "unsupported Validator version");
    }
    ValidatorToken token;
    token.version = wire[0];
    std::size_t offset = 1;
    token.key_id = loadBe32(wire.data() + offset);
    offset += 4;
    token.issued_at = loadBe64(wire.data() + offset);
    offset += 8;
    std::memcpy(token.initiator_ulid.bytes.data(), wire.data() + offset, 16);
    offset += 16;
    std::memcpy(token.responder_ulid.bytes.data(), wire.data() + offset, 16);
    offset += 16;
    token.initiator_tag = loadBe64(wire.data() + offset);
    offset += 8;
    token.responder_tag = loadBe64(wire.data() + offset);
    offset += 8;
    token.initiator_nonce = loadBe32(wire.data() + offset);
    offset += 4;
    token.responder_nonce = loadBe32(wire.data() + offset);
    offset += 4;
    std::memcpy(token.mac.data(), wire.data() + offset, Sha256::kDigestSize);
    if (token.initiator_ulid.isUnspecified() || token.responder_ulid.isUnspecified() ||
        token.initiator_tag > kMaxContextTag || token.responder_tag > kMaxContextTag ||
        token.initiator_tag == 0 || token.responder_tag == 0) {
        return Result<ValidatorToken>(ProtocolError::ValidatorEncoding,
                                      "Validator binding fields are invalid");
    }
    return token;
}

Sha256Digest computeValidatorMac(const Bytes& key, const ValidatorClaims& claims) {
    Bytes canonical = claims.canonicalBytes();
    return hmacSha256(key, canonical);
}

ValidatorKeyRing::ValidatorKeyRing(Bytes active_secret, std::uint32_t active_id)
    : active_id_(active_id) {
    keys_.push_back(ValidatorKeyEntry{active_id, std::move(active_secret),
                                      std::numeric_limits<std::uint64_t>::max()});
}

void ValidatorKeyRing::rotate(Bytes new_secret, std::uint32_t new_id,
                               std::uint64_t now_seconds, std::uint64_t overlap_seconds) {
    for (ValidatorKeyEntry& entry : keys_) {
        if (entry.id == active_id_) {
            entry.expires_at = now_seconds + overlap_seconds;
            break;
        }
    }
    keys_.push_back(ValidatorKeyEntry{new_id, std::move(new_secret),
                                      std::numeric_limits<std::uint64_t>::max()});
    active_id_ = new_id;
}

const ValidatorKeyEntry* ValidatorKeyRing::find(std::uint32_t id,
                                                std::uint64_t now_seconds) const {
    for (const ValidatorKeyEntry& entry : keys_) {
        if (entry.id == id && now_seconds <= entry.expires_at) {
            return &entry;
        }
    }
    return nullptr;
}

const ValidatorKeyEntry& ValidatorKeyRing::active() const {
    for (const ValidatorKeyEntry& entry : keys_) {
        if (entry.id == active_id_) {
            return entry;
        }
    }
    return keys_.front();
}

ValidatorAuthority::ValidatorAuthority(Bytes active_secret, std::uint32_t active_id,
                                       Clock& clock, ValidatorPolicy policy)
    : key_ring_(std::move(active_secret), active_id),
      clock_(clock),
      policy_(policy) {}

ValidatorToken ValidatorAuthority::issue(const ValidatorClaims& claims) const {
    ValidatorToken token;
    static_cast<ValidatorClaims&>(token) = claims;
    token.version = ValidatorToken::kVersion;
    token.key_id = key_ring_.activeId();
    token.issued_at = clock_.nowSeconds();
    token.mac = computeValidatorMac(key_ring_.active().secret, token);
    return token;
}

Status ValidatorAuthority::authenticate(const ValidatorToken& token) const {
    std::uint64_t now = clock_.nowSeconds();
    const ValidatorKeyEntry* key = key_ring_.find(token.key_id, now);
    if (key == nullptr) {
        return Status::failure(ProtocolError::ValidatorKeyUnknown, "validator key is unknown or expired");
    }
    if (token.issued_at > now + policy_.clock_skew_seconds) {
        return Status::failure(ProtocolError::ValidatorFutureWindow, "validator issued in the future");
    }
    if (now > token.issued_at + policy_.lifetime_seconds) {
        return Status::failure(ProtocolError::ValidatorExpired, "validator time window expired");
    }

    Sha256Digest expected = computeValidatorMac(key->secret, token);
    if (!constantTimeEqual(expected.data(), token.mac.data(), expected.size())) {
        return Status::failure(ProtocolError::ValidatorMismatch, "validator HMAC mismatch");
    }
    return Status::success();
}

Status ValidatorAuthority::rememberReplay(const ValidatorToken& token) {
    std::uint64_t now = clock_.nowSeconds();
    std::uint64_t expiry = token.issued_at + policy_.lifetime_seconds;

    for (auto it = replay_expiry_.begin(); it != replay_expiry_.end();) {
        if (it->second <= now) {
            it = replay_expiry_.erase(it);
        } else {
            ++it;
        }
    }

    Bytes mac(token.mac.begin(), token.mac.end());
    auto existing = replay_expiry_.find(mac);
    if (existing != replay_expiry_.end() && existing->second > now) {
        return Status::failure(ProtocolError::ValidatorReplay, "Validator MAC was already consumed");
    }

    if (replay_expiry_.size() >= policy_.replay_cache_capacity) {
        auto oldest = replay_expiry_.begin();
        for (auto it = replay_expiry_.begin(); it != replay_expiry_.end(); ++it) {
            if (it->second < oldest->second) {
                oldest = it;
            }
        }
        replay_expiry_.erase(oldest);
    }
    replay_expiry_.emplace(std::move(mac), expiry);
    return Status::success();
}

void ValidatorAuthority::rotate(Bytes new_secret, std::uint32_t new_id,
                                std::uint64_t overlap_seconds) {
    key_ring_.rotate(std::move(new_secret), new_id, clock_.nowSeconds(), overlap_seconds);
}

} // namespace shim6
