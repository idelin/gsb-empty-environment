#include "nvme_dhchap/nvme_dhchap.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace nvme_dhchap {

// ---------------------------------------------------------------------------
// Error / naming helpers
// ---------------------------------------------------------------------------

const char* error_string(Error code) {
  switch (code) {
    case Error::Ok: return "ok";
    case Error::TruncatedMessage: return "message truncated";
    case Error::BadAuthType: return "unexpected auth_type (expected 0x01)";
    case Error::UnknownMessageType: return "unknown AUTH message type";
    case Error::ReservedBitsNonZero: return "reserved bits must be zero";
    case Error::MissingDescriptor: return "AUTH_Negotiate has no descriptor";
    case Error::BadDescriptorLength: return "descriptor id-list length out of range";
    case Error::UnknownProtocolId: return "unknown authentication protocol id";
    case Error::UnknownHashId: return "unknown hash algorithm identifier";
    case Error::UnknownDhGroupId: return "unknown DH group identifier";
    case Error::DuplicateHashId: return "duplicate hash identifier in list";
    case Error::DuplicateDhGroupId: return "duplicate DH group identifier in list";
    case Error::EmptyIdList: return "identifier list is empty";
    case Error::UnsupportedHash: return "no acceptable hash algorithm";
    case Error::UnsupportedDhGroup: return "no acceptable DH group";
    case Error::NullDhForbidden: return "NULL DH group downgrade is policy-forbidden";
    case Error::StateOutOfOrder: return "message not allowed in current state/order";
    case Error::TidMismatch: return "t_id does not match the active transaction";
    case Error::SeqnumReplay: return "seqnum not increasing (replay/stale)";
    case Error::ScCMismatch: return "SC_C mismatch across the transaction";
    case Error::BadLength: return "length field inconsistent with payload";
    case Error::CvalidMissing: return "bidirectional auth required but cvalid=0";
    case Error::ReflectionChallenge: return "C2 equals C1 (reflection attack)";
    case Error::RvalidMissing: return "rvalid=0 but controller response R2 required";
    case Error::ResponseMismatch: return "HMAC response verification failed";
    case Error::CryptoFailure: return "cryptographic callback failed";
    case Error::InvalidNqn: return "invalid NQN";
    case Error::InvalidArgument: return "invalid argument";
    case Error::MessageTooLong: return "message exceeds supported size";
    case Error::NotAuthenticated: return "session not authenticated";
    case Error::PeerFailure: return "peer reported an AUTH_Failure";
  }
  return "unknown error";
}

const char* session_state_string(SessionState state) {
  switch (state) {
    case SessionState::Idle: return "idle";
    case SessionState::ChallengeSent: return "challenge-sent";
    case SessionState::ReplyAccepted: return "reply-accepted/success1-sent";
    case SessionState::Authenticated: return "authenticated";
    case SessionState::Failed: return "failed";
  }
  return "?";
}

std::size_t hash_length(HashId alg) {
  switch (alg) {
    case HashId::Sha256: return 32;
    case HashId::Sha384: return 48;
    case HashId::Sha512: return 64;
  }
  return 0;
}

const char* hash_name(HashId alg) {
  switch (alg) {
    case HashId::Sha256: return "SHA-256";
    case HashId::Sha384: return "SHA-384";
    case HashId::Sha512: return "SHA-512";
  }
  return "UNKNOWN";
}

const char* dh_group_name(DhGroupId group) {
  switch (group) {
    case DhGroupId::Null: return "NULL";
    case DhGroupId::Ffdhe2048: return "ffdhe2048";
    case DhGroupId::Ffdhe3072: return "ffdhe3072";
    case DhGroupId::Ffdhe4096: return "ffdhe4096";
    case DhGroupId::Ffdhe6144: return "ffdhe6144";
    case DhGroupId::Ffdhe8192: return "ffdhe8192";
  }
  return "UNKNOWN";
}

std::size_t dh_group_prime_bytes(DhGroupId group) {
  switch (group) {
    case DhGroupId::Null: return 0;
    case DhGroupId::Ffdhe2048: return 256;
    case DhGroupId::Ffdhe3072: return 384;
    case DhGroupId::Ffdhe4096: return 512;
    case DhGroupId::Ffdhe6144: return 768;
    case DhGroupId::Ffdhe8192: return 1024;
  }
  return 0;
}

bool hash_id_from_value(std::uint8_t value, HashId& out) {
  if (value >= 1 && value <= 3) {
    out = static_cast<HashId>(value);
    return true;
  }
  return false;
}

bool dh_group_id_from_value(std::uint8_t value, DhGroupId& out) {
  if (value <= 5) {
    out = static_cast<DhGroupId>(value);
    return true;
  }
  return false;
}

bool valid_nqn(const std::string& nqn) {
  if (nqn.empty() || nqn.size() > kMaxNqnLength) return false;
  for (char c : nqn) {
    auto uc = static_cast<unsigned char>(c);
    if (uc == 0 || uc < 0x20 || uc > 0x7e) return false;
  }
  return true;
}

bool constant_time_equal(const Bytes& expected, const Bytes& actual) {
  if (expected.size() != actual.size()) return false;
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    diff |= static_cast<std::uint8_t>(expected[i] ^ actual[i]);
  }
  return diff == 0;
}

std::string to_hex(const Bytes& data) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.resize(data.size() * 2);
  for (std::size_t i = 0; i < data.size(); ++i) {
    out[2 * i] = digits[data[i] >> 4];
    out[2 * i + 1] = digits[data[i] & 0x0f];
  }
  return out;
}

Bytes from_hex(const std::string& hex) {
  std::string h = hex;
  if (h.size() >= 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) {
    h.erase(0, 2);
  }
  if (h.size() % 2 != 0) h.insert(h.begin(), '0');
  Bytes out(h.size() / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < out.size(); ++i) {
    int hi = nibble(h[2 * i]);
    int lo = nibble(h[2 * i + 1]);
    if (hi < 0 || lo < 0) return {};
    out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return out;
}

// ---------------------------------------------------------------------------
// Little-endian wire helpers
// ---------------------------------------------------------------------------

namespace {

std::uint16_t read_le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t read_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

void write_le16(Bytes& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xff));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
}

void write_le32(Bytes& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xff));
  }
}

bool contains_u8(const std::vector<std::uint8_t>& list, std::uint8_t value) {
  return std::find(list.begin(), list.end(), value) != list.end();
}

Result<MessageHeader> header_from_bytes(const Bytes& message) {
  if (message.size() < kCommonHeaderSize) {
    return Result<MessageHeader>(Error::TruncatedMessage,
                                 "need at least 8 header bytes");
  }
  if (message[0] != kAuthTypeDhChap) {
    return Result<MessageHeader>(Error::BadAuthType,
                                 "auth_type byte must be 0x01");
  }
  if (message[1] > static_cast<std::uint8_t>(MsgType::Failure2)) {
    return Result<MessageHeader>(Error::UnknownMessageType,
                                 "message id 0x" + std::to_string(message[1]));
  }
  MessageHeader header;
  header.auth_type = message[0];
  header.type = static_cast<MsgType>(message[1]);
  header.t_id = read_le16(message.data() + 4);
  return header;
}

Error check_type(const MessageHeader& header, MsgType expected) {
  return header.type == expected ? Error::Ok : Error::UnknownMessageType;
}

} // namespace

Result<MessageHeader> parse_header(const Bytes& message) {
  return header_from_bytes(message);
}

// ---------------------------------------------------------------------------
// Parsers
// ---------------------------------------------------------------------------

Result<NegotiateMessage> parse_negotiate(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<NegotiateMessage>(header.error(),
                                                    header.error_message());
  if (check_type(header.value(), MsgType::Negotiate) != Error::Ok) {
    return Result<NegotiateMessage>(Error::UnknownMessageType,
                                    "not an AUTH_Negotiate message");
  }
  if (message[2] != 0 || message[3] != 0) {
    return Result<NegotiateMessage>(Error::ReservedBitsNonZero);
  }

  NegotiateMessage negotiate;
  negotiate.t_id = header.value().t_id;
  negotiate.sc_c = message[6];
  negotiate.napd = message[7];
  if (negotiate.napd == 0) {
    return Result<NegotiateMessage>(Error::MissingDescriptor);
  }

  const std::size_t required =
      kCommonHeaderSize + static_cast<std::size_t>(negotiate.napd) * kDescriptorSize;
  if (message.size() < required) {
    return Result<NegotiateMessage>(Error::TruncatedMessage,
                                    "Negotiate descriptor list truncated");
  }

  for (std::uint8_t d = 0; d < negotiate.napd; ++d) {
    const std::size_t off =
        kCommonHeaderSize + static_cast<std::size_t>(d) * kDescriptorSize;
    AuthDescriptor descriptor;
    descriptor.protocol_id = message[off + 0];
    if (descriptor.protocol_id != kDhChapProtocolId) {
      return Result<NegotiateMessage>(Error::UnknownProtocolId,
                                      "descriptor authid must be 0x01");
    }
    if (message[off + 1] != 0) {
      return Result<NegotiateMessage>(Error::ReservedBitsNonZero,
                                      "descriptor reserved byte nonzero");
    }
    const std::uint8_t halen = message[off + 2];
    const std::uint8_t dhlen = message[off + 3];
    if (halen == 0) {
      return Result<NegotiateMessage>(Error::EmptyIdList, "empty hash list");
    }
    if (dhlen == 0) {
      return Result<NegotiateMessage>(Error::EmptyIdList, "empty DH group list");
    }
    if (halen > kIdListCapacity || dhlen > kIdListCapacity) {
      return Result<NegotiateMessage>(Error::BadDescriptorLength);
    }

    std::vector<std::uint8_t> seen_hashes;
    for (std::uint8_t i = 0; i < halen; ++i) {
      const std::uint8_t value = message[off + 4 + i];
      HashId hash_id;
      if (!hash_id_from_value(value, hash_id)) {
        return Result<NegotiateMessage>(Error::UnknownHashId,
                                        "hash id 0x" + std::to_string(value));
      }
      if (contains_u8(seen_hashes, value)) {
        return Result<NegotiateMessage>(Error::DuplicateHashId,
                                      "hash id duplicated");
      }
      seen_hashes.push_back(value);
      descriptor.hash_ids.push_back(hash_id);
    }

    std::vector<std::uint8_t> seen_groups;
    for (std::uint8_t i = 0; i < dhlen; ++i) {
      const std::uint8_t value = message[off + 4 + kIdListCapacity + i];
      DhGroupId group_id;
      if (!dh_group_id_from_value(value, group_id)) {
        return Result<NegotiateMessage>(Error::UnknownDhGroupId,
                                        "DH group id 0x" + std::to_string(value));
      }
      if (contains_u8(seen_groups, value)) {
        return Result<NegotiateMessage>(Error::DuplicateDhGroupId,
                                        "DH group id duplicated");
      }
      seen_groups.push_back(value);
      descriptor.dh_groups.push_back(group_id);
    }
    negotiate.descriptors.push_back(std::move(descriptor));
  }
  return negotiate;
}

Result<ChallengeMessage> parse_challenge(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<ChallengeMessage>(header.error(),
                                                    header.error_message());
  if (check_type(header.value(), MsgType::Challenge) != Error::Ok) {
    return Result<ChallengeMessage>(Error::UnknownMessageType,
                                   "not an AUTH_Challenge message");
  }
  if (message.size() < kMessageHeaderSize) {
    return Result<ChallengeMessage>(Error::TruncatedMessage);
  }
  if (message[2] != 0 || message[3] != 0 || message[7] != 0) {
    return Result<ChallengeMessage>(Error::ReservedBitsNonZero);
  }

  ChallengeMessage challenge;
  challenge.t_id = header.value().t_id;
  challenge.hl = message[6];
  HashId hash_id;
  DhGroupId group_id;
  if (!hash_id_from_value(message[8], hash_id)) {
    return Result<ChallengeMessage>(Error::UnknownHashId);
  }
  if (!dh_group_id_from_value(message[9], group_id)) {
    return Result<ChallengeMessage>(Error::UnknownDhGroupId);
  }
  challenge.hash_id = hash_id;
  challenge.dh_group_id = group_id;
  challenge.dhvlen = read_le16(message.data() + 10);
  challenge.seqnum = read_le32(message.data() + 12);

  if (challenge.hl != hash_length(hash_id)) {
    return Result<ChallengeMessage>(Error::BadLength,
                                   "hl does not match negotiated hash");
  }
  if (group_id == DhGroupId::Null && challenge.dhvlen != 0) {
    return Result<ChallengeMessage>(Error::BadLength,
                                   "NULL DH must carry no DH public value");
  }
  if (group_id != DhGroupId::Null && challenge.dhvlen == 0) {
    return Result<ChallengeMessage>(Error::BadLength,
                                   "non-NULL DH requires a public value");
  }

  const std::size_t required =
      kMessageHeaderSize + challenge.hl + challenge.dhvlen;
  if (message.size() < required) {
    return Result<ChallengeMessage>(Error::TruncatedMessage,
                                    "Challenge payload truncated");
  }
  challenge.c1.assign(message.begin() + kMessageHeaderSize,
                      message.begin() + kMessageHeaderSize + challenge.hl);
  const std::size_t dh_offset = kMessageHeaderSize + challenge.hl;
  challenge.dhv_c.assign(message.begin() + dh_offset,
                         message.begin() + dh_offset + challenge.dhvlen);
  return challenge;
}

Result<ReplyMessage> parse_reply(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<ReplyMessage>(header.error(),
                                                header.error_message());
  if (check_type(header.value(), MsgType::Reply) != Error::Ok) {
    return Result<ReplyMessage>(Error::UnknownMessageType,
                                "not an AUTH_Reply message");
  }
  if (message.size() < kMessageHeaderSize) {
    return Result<ReplyMessage>(Error::TruncatedMessage);
  }
  if (message[2] != 0 || message[3] != 0 || message[7] != 0 ||
      message[9] != 0) {
    return Result<ReplyMessage>(Error::ReservedBitsNonZero);
  }

  ReplyMessage reply;
  reply.t_id = header.value().t_id;
  reply.hl = message[6];
  reply.cvalid = message[8];
  reply.dhvlen = read_le16(message.data() + 10);
  reply.seqnum = read_le32(message.data() + 12);

  if (reply.hl != 32 && reply.hl != 48 && reply.hl != 64) {
    return Result<ReplyMessage>(Error::BadLength, "hl is not a known hash size");
  }
  if (reply.cvalid > 1) {
    return Result<ReplyMessage>(Error::BadLength, "cvalid must be 0 or 1");
  }

  const std::size_t c2_len = reply.cvalid ? reply.hl : 0;
  const std::size_t required =
      kMessageHeaderSize + reply.hl + reply.dhvlen + c2_len;
  if (message.size() < required) {
    return Result<ReplyMessage>(Error::TruncatedMessage,
                                "Reply payload truncated");
  }
  std::size_t offset = kMessageHeaderSize;
  reply.r.assign(message.begin() + offset, message.begin() + offset + reply.hl);
  offset += reply.hl;
  reply.dhv_h.assign(message.begin() + offset,
                     message.begin() + offset + reply.dhvlen);
  offset += reply.dhvlen;
  if (reply.cvalid) {
    reply.c2.assign(message.begin() + offset,
                    message.begin() + offset + reply.hl);
  }
  return reply;
}

Result<Success1Message> parse_success1(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<Success1Message>(header.error(),
                                                  header.error_message());
  if (check_type(header.value(), MsgType::Success1) != Error::Ok) {
    return Result<Success1Message>(Error::UnknownMessageType,
                                  "not an AUTH_Success1 message");
  }
  if (message.size() < kMessageHeaderSize) {
    return Result<Success1Message>(Error::TruncatedMessage);
  }
  if (message[2] != 0 || message[3] != 0 || message[7] != 0) {
    return Result<Success1Message>(Error::ReservedBitsNonZero);
  }
  for (std::size_t i = 9; i < 16; ++i) {
    if (message[i] != 0) {
      return Result<Success1Message>(Error::ReservedBitsNonZero);
    }
  }

  Success1Message success;
  success.t_id = header.value().t_id;
  success.hl = message[6];
  success.rvalid = message[8];
  if (success.hl != 32 && success.hl != 48 && success.hl != 64) {
    return Result<Success1Message>(Error::BadLength,
                                    "hl is not a known hash size");
  }
  if (success.rvalid > 1) {
    return Result<Success1Message>(Error::BadLength, "rvalid must be 0 or 1");
  }
  const std::size_t r2_len = success.rvalid ? success.hl : 0;
  if (message.size() < kMessageHeaderSize + r2_len) {
    return Result<Success1Message>(Error::TruncatedMessage,
                                    "Success1 r2 truncated");
  }
  if (success.rvalid) {
    success.r2.assign(message.begin() + kMessageHeaderSize,
                       message.begin() + kMessageHeaderSize + success.hl);
  }
  return success;
}

Result<Success2Message> parse_success2(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<Success2Message>(header.error(),
                                                   header.error_message());
  if (check_type(header.value(), MsgType::Success2) != Error::Ok) {
    return Result<Success2Message>(Error::UnknownMessageType,
                                    "not an AUTH_Success2 message");
  }
  if (message[2] != 0 || message[3] != 0) {
    return Result<Success2Message>(Error::ReservedBitsNonZero);
  }
  return Success2Message{header.value().t_id};
}

Result<FailureMessage> parse_failure(const Bytes& message) {
  auto header = header_from_bytes(message);
  if (!header.ok()) return Result<FailureMessage>(header.error(),
                                                  header.error_message());
  if (header.value().type != MsgType::Failure1 &&
      header.value().type != MsgType::Failure2) {
    return Result<FailureMessage>(Error::UnknownMessageType,
                                  "not an AUTH_Failure message");
  }
  if (message[2] != 0 || message[3] != 0) {
    return Result<FailureMessage>(Error::ReservedBitsNonZero);
  }
  FailureMessage failure;
  failure.t_id = header.value().t_id;
  failure.kind = header.value().type;
  failure.reason = message[6];
  failure.reason_ext = message.size() > 7 ? message[7] : 0;
  return failure;
}

// ---------------------------------------------------------------------------
// Builders
// ---------------------------------------------------------------------------

Bytes build_negotiate(const NegotiateMessage& negotiate) {
  Bytes out;
  out.reserve(kCommonHeaderSize +
              static_cast<std::size_t>(negotiate.descriptors.size()) *
                  kDescriptorSize);
  out.push_back(kAuthTypeDhChap);
  out.push_back(static_cast<std::uint8_t>(MsgType::Negotiate));
  out.push_back(0);
  out.push_back(0);
  write_le16(out, negotiate.t_id);
  out.push_back(negotiate.sc_c);
  out.push_back(negotiate.napd);

  for (const AuthDescriptor& descriptor : negotiate.descriptors) {
    Bytes desc(kDescriptorSize, 0);
    desc[0] = descriptor.protocol_id;
    desc[1] = 0;
    desc[2] = static_cast<std::uint8_t>(descriptor.hash_ids.size());
    desc[3] = static_cast<std::uint8_t>(descriptor.dh_groups.size());
    for (std::size_t i = 0; i < descriptor.hash_ids.size() &&
                        i < kIdListCapacity; ++i) {
      desc[4 + i] = static_cast<std::uint8_t>(descriptor.hash_ids[i]);
    }
    for (std::size_t i = 0; i < descriptor.dh_groups.size() &&
                        i < kIdListCapacity; ++i) {
      desc[4 + kIdListCapacity + i] =
          static_cast<std::uint8_t>(descriptor.dh_groups[i]);
    }
    out.insert(out.end(), desc.begin(), desc.end());
  }
  return out;
}

Bytes build_negotiate(std::uint16_t t_id, std::uint8_t sc_c,
                      const std::vector<HashId>& hashes,
                      const std::vector<DhGroupId>& dh_groups) {
  NegotiateMessage negotiate;
  negotiate.t_id = t_id;
  negotiate.sc_c = sc_c;
  negotiate.napd = 1;
  AuthDescriptor descriptor;
  descriptor.protocol_id = kDhChapProtocolId;
  descriptor.hash_ids = hashes;
  descriptor.dh_groups = dh_groups;
  negotiate.descriptors.push_back(std::move(descriptor));
  return build_negotiate(negotiate);
}

Bytes build_challenge(const ChallengeMessage& challenge) {
  Bytes out(kMessageHeaderSize, 0);
  out[0] = kAuthTypeDhChap;
  out[1] = static_cast<std::uint8_t>(MsgType::Challenge);
  out[4] = static_cast<std::uint8_t>(challenge.t_id & 0xff);
  out[5] = static_cast<std::uint8_t>((challenge.t_id >> 8) & 0xff);
  out[6] = challenge.hl;
  out[8] = static_cast<std::uint8_t>(challenge.hash_id);
  out[9] = static_cast<std::uint8_t>(challenge.dh_group_id);
  out[10] = static_cast<std::uint8_t>(challenge.dhvlen & 0xff);
  out[11] = static_cast<std::uint8_t>((challenge.dhvlen >> 8) & 0xff);
  out[12] = static_cast<std::uint8_t>(challenge.seqnum & 0xff);
  out[13] = static_cast<std::uint8_t>((challenge.seqnum >> 8) & 0xff);
  out[14] = static_cast<std::uint8_t>((challenge.seqnum >> 16) & 0xff);
  out[15] = static_cast<std::uint8_t>((challenge.seqnum >> 24) & 0xff);
  out.insert(out.end(), challenge.c1.begin(), challenge.c1.end());
  out.insert(out.end(), challenge.dhv_c.begin(), challenge.dhv_c.end());
  return out;
}

Bytes build_reply(const ReplyMessage& reply) {
  Bytes out(kMessageHeaderSize, 0);
  out[0] = kAuthTypeDhChap;
  out[1] = static_cast<std::uint8_t>(MsgType::Reply);
  out[4] = static_cast<std::uint8_t>(reply.t_id & 0xff);
  out[5] = static_cast<std::uint8_t>((reply.t_id >> 8) & 0xff);
  out[6] = reply.hl;
  out[8] = reply.cvalid;
  out[10] = static_cast<std::uint8_t>(reply.dhvlen & 0xff);
  out[11] = static_cast<std::uint8_t>((reply.dhvlen >> 8) & 0xff);
  out[12] = static_cast<std::uint8_t>(reply.seqnum & 0xff);
  out[13] = static_cast<std::uint8_t>((reply.seqnum >> 8) & 0xff);
  out[14] = static_cast<std::uint8_t>((reply.seqnum >> 16) & 0xff);
  out[15] = static_cast<std::uint8_t>((reply.seqnum >> 24) & 0xff);
  out.insert(out.end(), reply.r.begin(), reply.r.end());
  out.insert(out.end(), reply.dhv_h.begin(), reply.dhv_h.end());
  if (reply.cvalid) {
    out.insert(out.end(), reply.c2.begin(), reply.c2.end());
  }
  return out;
}

Bytes build_success1(const Success1Message& success) {
  Bytes out(kMessageHeaderSize, 0);
  out[0] = kAuthTypeDhChap;
  out[1] = static_cast<std::uint8_t>(MsgType::Success1);
  out[4] = static_cast<std::uint8_t>(success.t_id & 0xff);
  out[5] = static_cast<std::uint8_t>((success.t_id >> 8) & 0xff);
  out[6] = success.hl;
  out[8] = success.rvalid;
  if (success.rvalid) {
    out.insert(out.end(), success.r2.begin(), success.r2.end());
  }
  return out;
}

Bytes build_success2(std::uint16_t t_id) {
  Bytes out(kCommonHeaderSize, 0);
  out[0] = kAuthTypeDhChap;
  out[1] = static_cast<std::uint8_t>(MsgType::Success2);
  out[4] = static_cast<std::uint8_t>(t_id & 0xff);
  out[5] = static_cast<std::uint8_t>((t_id >> 8) & 0xff);
  return out;
}

Bytes build_failure(MsgType kind, std::uint16_t t_id,
                    FailureReason reason, std::uint8_t reason_ext) {
  Bytes out(kMessageHeaderSize, 0);
  out[0] = kAuthTypeDhChap;
  out[1] = static_cast<std::uint8_t>(kind);
  out[4] = static_cast<std::uint8_t>(t_id & 0xff);
  out[5] = static_cast<std::uint8_t>((t_id >> 8) & 0xff);
  out[6] = static_cast<std::uint8_t>(reason);
  out[7] = reason_ext;
  return out;
}

// ---------------------------------------------------------------------------
// Transcript / response crypto
// ---------------------------------------------------------------------------

Bytes build_response_transcript(const TranscriptParams& params) {
  Bytes message;
  message.reserve(params.augmented_challenge.size() + 2 + 1 + 4 +
                  params.host_nqn.size() + params.controller_nqn.size() + 1);
  message.insert(message.end(), params.augmented_challenge.begin(),
                 params.augmented_challenge.end());
  write_le16(message, params.t_id);
  message.push_back(params.sc_c);
  write_le32(message, params.seqnum);
  message.insert(message.end(), params.host_nqn.begin(),
                 params.host_nqn.end());
  message.insert(message.end(), params.controller_nqn.begin(),
                 params.controller_nqn.end());
  message.push_back(static_cast<std::uint8_t>(params.direction));
  return message;
}

Bytes augment_challenge(CryptoProvider& crypto, HashId alg,
                        const Bytes& challenge, const Bytes& dhv) {
  if (dhv.empty()) return challenge; // NULL DH: C_a = C
  Bytes joined;
  joined.reserve(challenge.size() + dhv.size());
  joined.insert(joined.end(), challenge.begin(), challenge.end());
  joined.insert(joined.end(), dhv.begin(), dhv.end());
  return crypto.hash(alg, joined.data(), joined.size());
}

Bytes compute_response(CryptoProvider& crypto, const Bytes& key,
                       const TranscriptParams& params) {
  Bytes message = build_response_transcript(params);
  return crypto.hmac(params.hash, key.data(), key.size(), message.data(),
                     message.size());
}

// ---------------------------------------------------------------------------
// Policy selection
// ---------------------------------------------------------------------------

Result<AlgorithmSelection> select_algorithms(const NegotiateMessage& negotiate,
                                              const Policy& policy) {
  if (negotiate.descriptors.empty()) {
    return Result<AlgorithmSelection>(Error::MissingDescriptor);
  }
  const AuthDescriptor& descriptor = negotiate.descriptors.front();

  bool hash_found = false;
  HashId selected_hash = HashId::Sha256;
  for (HashId offered : descriptor.hash_ids) {
    if (static_cast<std::uint8_t>(offered) <
        static_cast<std::uint8_t>(policy.min_hash)) {
      continue;
    }
    if (std::find(policy.allowed_hashes.begin(), policy.allowed_hashes.end(),
                  offered) == policy.allowed_hashes.end()) {
      continue;
    }
    if (!hash_found ||
        static_cast<std::uint8_t>(offered) >
            static_cast<std::uint8_t>(selected_hash)) {
      selected_hash = offered;
      hash_found = true;
    }
  }
  if (!hash_found) {
    return Result<AlgorithmSelection>(Error::UnsupportedHash,
                                     "no negotiated hash passes policy");
  }

  bool dh_found = false;
  bool null_offered = false;
  DhGroupId selected_dh = DhGroupId::Null;
  for (DhGroupId offered : descriptor.dh_groups) {
    if (offered == DhGroupId::Null) {
      null_offered = true;
      if (!policy.allow_null_dh) continue;
      if (!dh_found) {
        selected_dh = DhGroupId::Null;
        dh_found = true;
      }
      continue;
    }
    if (std::find(policy.allowed_dh_groups.begin(),
                  policy.allowed_dh_groups.end(),
                  offered) == policy.allowed_dh_groups.end()) {
      continue;
    }
    if (!dh_found ||
        static_cast<std::uint8_t>(offered) >
            static_cast<std::uint8_t>(selected_dh)) {
      selected_dh = offered;
      dh_found = true;
    }
  }
  if (!dh_found) {
    return Result<AlgorithmSelection>(
        null_offered ? Error::NullDhForbidden : Error::UnsupportedDhGroup,
        null_offered ? "peer only proposed NULL DH"
                     : "no negotiated DH group passes policy");
  }
  if (selected_dh == DhGroupId::Null && !policy.allow_null_dh) {
    return Result<AlgorithmSelection>(Error::NullDhForbidden);
  }
  return AlgorithmSelection{selected_hash, selected_dh};
}

// ---------------------------------------------------------------------------
// ControllerAuthSession
// ---------------------------------------------------------------------------

ControllerAuthSession::ControllerAuthSession(CryptoProvider& crypto,
                                            ControllerConfig config)
    : crypto_(crypto), config_(std::move(config)) {
  if (!config_.seqnum_source) {
    Bytes seed = crypto_.random_bytes(4);
    std::uint32_t base = 0;
    for (std::size_t i = 0; i < seed.size(); ++i) {
      base = (base << 8) | seed[i];
    }
    config_.seqnum_source = [base, counter = std::uint32_t{0}]() mutable {
      return base + (counter++);
    };
  }
}

void ControllerAuthSession::fail(Error code, std::string message) {
  state_ = SessionState::Failed;
  last_error_ = code;
  last_message_ = std::move(message);
}

Result<Bytes> ControllerAuthSession::on_negotiate(const Bytes& message) {
  if (state_ != SessionState::Idle) {
    fail(Error::StateOutOfOrder, "Negotiate only accepted in idle state");
    return Result<Bytes>(Error::StateOutOfOrder, last_message_);
  }
  if (!valid_nqn(config_.nqns.host) || !valid_nqn(config_.nqns.controller)) {
    fail(Error::InvalidNqn, "controller configured with invalid NQN pair");
    return Result<Bytes>(Error::InvalidNqn, last_message_);
  }

  auto parsed = parse_negotiate(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Result<Bytes>(parsed.error(), parsed.error_message());
  }
  negotiate_ = parsed.take();

  if (negotiate_.sc_c > 0x03) {
    fail(Error::InvalidArgument, "unsupported SC_C value");
    return Result<Bytes>(Error::InvalidArgument, last_message_);
  }

  auto selection = select_algorithms(negotiate_, config_.policy);
  if (!selection.ok()) {
    fail(selection.error(), selection.error_message());
    return Result<Bytes>(selection.error(), selection.error_message());
  }
  selection_ = selection.value();

  tid_ = negotiate_.t_id;
  sc_c_ = negotiate_.sc_c;
  const HashId hash = selection_.hash;
  const DhGroupId group = selection_.dh_group;
  const std::uint8_t hlen = static_cast<std::uint8_t>(hash_length(hash));

  c1_ = crypto_.random_bytes(hlen);
  Bytes controller_public;
  if (group != DhGroupId::Null) {
    controller_private_ = crypto_.dh_generate(group, controller_public);
    if (controller_private_.empty() || controller_public.empty()) {
      fail(Error::CryptoFailure, "FFDHE keypair generation failed");
      return Result<Bytes>(Error::CryptoFailure, last_message_);
    }
  }

  challenge_seqnum_ = config_.seqnum_source();

  challenge_ = ChallengeMessage{};
  challenge_.t_id = tid_;
  challenge_.hl = hlen;
  challenge_.hash_id = hash;
  challenge_.dh_group_id = group;
  challenge_.dhvlen = static_cast<std::uint16_t>(controller_public.size());
  challenge_.seqnum = challenge_seqnum_;
  challenge_.c1 = c1_;
  challenge_.dhv_c = controller_public;

  state_ = SessionState::ChallengeSent;
  last_error_ = Error::Ok;
  return build_challenge(challenge_);
}

Result<Bytes> ControllerAuthSession::on_reply(const Bytes& message,
                                               const Bytes& host_key,
                                               const Bytes& controller_key) {
  if (state_ != SessionState::ChallengeSent) {
    fail(Error::StateOutOfOrder, "Reply only accepted after Challenge");
    return Result<Bytes>(Error::StateOutOfOrder, last_message_);
  }

  auto parsed = parse_reply(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Result<Bytes>(parsed.error(), parsed.error_message());
  }
  reply_ = parsed.take();

  if (reply_.t_id != tid_) {
    fail(Error::TidMismatch, "Reply t_id differs from Negotiate t_id");
    return Result<Bytes>(Error::TidMismatch, last_message_);
  }
  if (reply_.hl != challenge_.hl) {
    fail(Error::BadLength, "Reply hl differs from Challenge hash length");
    return Result<Bytes>(Error::BadLength, last_message_);
  }
  if (config_.policy.require_seqnum_increase &&
      reply_.seqnum <= challenge_seqnum_) {
    fail(Error::SeqnumReplay,
         "Reply seqnum must be strictly greater than Challenge seqnum");
    return Result<Bytes>(Error::SeqnumReplay, last_message_);
  }

  const HashId hash = challenge_.hash_id;
  const DhGroupId group = challenge_.dh_group_id;

  if (group != DhGroupId::Null) {
    if (reply_.dhv_h.empty() || controller_private_.empty()) {
      fail(Error::BadLength, "missing host DH public value");
      return Result<Bytes>(Error::BadLength, last_message_);
    }
    controller_dhv_ =
        crypto_.dh_shared(group, controller_private_, reply_.dhv_h);
    if (controller_dhv_.empty()) {
      fail(Error::CryptoFailure, "FFDHE shared secret derivation failed");
      return Result<Bytes>(Error::CryptoFailure, last_message_);
    }
  }

  // Verify the host response R over C1 with the host PSK.
  Bytes ca1 = augment_challenge(crypto_, hash, c1_, controller_dhv_);
  TranscriptParams host_params;
  host_params.hash = hash;
  host_params.augmented_challenge = ca1;
  host_params.t_id = tid_;
  host_params.sc_c = sc_c_;
  host_params.seqnum = challenge_seqnum_; // R binds the Challenge seqnum s1
  host_params.host_nqn = config_.nqns.host;
  host_params.controller_nqn = config_.nqns.controller;
  host_params.direction = Direction::HostToController;
  Bytes expected_r = compute_response(crypto_, host_key, host_params);

  if (!constant_time_equal(expected_r, reply_.r)) {
    fail(Error::ResponseMismatch, "host response R mismatch");
    return Result<Bytes>(Error::ResponseMismatch, last_message_);
  }

  // Host identity verified.  Now enforce/perform bidirectional auth.
  if (config_.policy.require_mutual) {
    if (reply_.cvalid != 1) {
      fail(Error::CvalidMissing,
           "mandatory mutual authentication requires cvalid=1");
      return Result<Bytes>(Error::CvalidMissing, last_message_);
    }
    if (reply_.c2.size() != reply_.hl) {
      fail(Error::BadLength, "C2 length inconsistent with hl");
      return Result<Bytes>(Error::BadLength, last_message_);
    }
    if (reply_.c2 == c1_) {
      fail(Error::ReflectionChallenge, "C2 equals controller challenge C1");
      return Result<Bytes>(Error::ReflectionChallenge, last_message_);
    }
    if (controller_key.empty()) {
      fail(Error::InvalidArgument,
           "controller PSK required to produce R2 for mutual auth");
      return Result<Bytes>(Error::InvalidArgument, last_message_);
    }

    Bytes ca2 = augment_challenge(crypto_, hash, reply_.c2, controller_dhv_);
    TranscriptParams ctrl_params = host_params;
    ctrl_params.augmented_challenge = ca2;
    ctrl_params.seqnum = reply_.seqnum; // R2 binds the Reply seqnum s2
    ctrl_params.direction = Direction::ControllerToHost;
    Bytes r2 = compute_response(crypto_, controller_key, ctrl_params);

    Success1Message success1;
    success1.t_id = tid_;
    success1.hl = challenge_.hl;
    success1.rvalid = 1;
    success1.r2 = r2;
    state_ = SessionState::ReplyAccepted;
    last_error_ = Error::Ok;
    return build_success1(success1);
  }

  Success1Message success1;
  success1.t_id = tid_;
  success1.hl = challenge_.hl;
  success1.rvalid = 0;
  state_ = SessionState::ReplyAccepted;
  last_error_ = Error::Ok;
  return build_success1(success1);
}

Status ControllerAuthSession::on_success2(const Bytes& message) {
  if (state_ != SessionState::ReplyAccepted) {
    fail(Error::StateOutOfOrder, "Success2 only accepted after Success1");
    return Status(Error::StateOutOfOrder, last_message_);
  }
  auto parsed = parse_success2(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Status(parsed.error(), parsed.error_message());
  }
  if (parsed.value().t_id != tid_) {
    fail(Error::TidMismatch, "Success2 t_id differs from active transaction");
    return Status(Error::TidMismatch, last_message_);
  }
  state_ = SessionState::Authenticated;
  last_error_ = Error::Ok;
  return Status();
}

Status ControllerAuthSession::on_failure(const Bytes& message) {
  auto parsed = parse_failure(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Status(parsed.error(), parsed.error_message());
  }
  fail(Error::PeerFailure,
       "peer reported AUTH_Failure reason=" +
           std::to_string(parsed.value().reason));
  return Status();
}

// ---------------------------------------------------------------------------
// HostAuthSession
// ---------------------------------------------------------------------------

HostAuthSession::HostAuthSession(CryptoProvider& crypto, HostConfig config)
    : crypto_(crypto), config_(std::move(config)) {}

void HostAuthSession::fail(Error code, std::string message) {
  state_ = SessionState::Failed;
  last_error_ = code;
  last_message_ = std::move(message);
}

std::uint16_t HostAuthSession::next_tid() {
  if (config_.tid_source) return config_.tid_source();
  if (tid_ == 0) tid_ = 0x1000;
  return tid_;
}

std::uint32_t HostAuthSession::next_seqnum() {
  if (config_.seq_source) return config_.seq_source();
  return seq_counter_++;
}

Bytes HostAuthSession::build_negotiate() {
  tid_ = next_tid();
  state_ = SessionState::ChallengeSent;
  last_error_ = Error::Ok;
  return ::nvme_dhchap::build_negotiate(tid_, config_.sc_c,
                                        config_.offered_hashes,
                                        config_.offered_dh_groups);
}

Result<Bytes> HostAuthSession::on_challenge(const Bytes& message,
                                            const Bytes& host_key) {
  if (state_ != SessionState::ChallengeSent) {
    fail(Error::StateOutOfOrder, "Challenge only accepted after Negotiate");
    return Result<Bytes>(Error::StateOutOfOrder, last_message_);
  }
  auto parsed = parse_challenge(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Result<Bytes>(parsed.error(), parsed.error_message());
  }
  challenge_ = parsed.take();
  if (challenge_.t_id != tid_) {
    fail(Error::TidMismatch, "Challenge t_id differs from Negotiate");
    return Result<Bytes>(Error::TidMismatch, last_message_);
  }

  const HashId hash = challenge_.hash_id;
  const DhGroupId group = challenge_.dh_group_id;
  s1_ = challenge_.seqnum;
  c1_ = challenge_.c1;

  Bytes host_public;
  Bytes dhv;
  if (group != DhGroupId::Null) {
    host_private_ = crypto_.dh_generate(group, host_public);
    if (host_private_.empty() || host_public.empty()) {
      fail(Error::CryptoFailure, "host FFDHE keypair generation failed");
      return Result<Bytes>(Error::CryptoFailure, last_message_);
    }
    dhv = crypto_.dh_shared(group, host_private_, challenge_.dhv_c);
    if (dhv.empty()) {
      fail(Error::CryptoFailure, "host FFDHE shared secret failed");
      return Result<Bytes>(Error::CryptoFailure, last_message_);
    }
    host_dhv_ = dhv;
  }

  std::uint8_t cvalid = 0;
  if (config_.mutual) {
    c2_ = crypto_.random_bytes(challenge_.hl);
    while (c2_ == c1_) c2_ = crypto_.random_bytes(challenge_.hl);
    cvalid = 1;
  }
  s2_ = next_seqnum();

  Bytes ca1 = augment_challenge(crypto_, hash, c1_, dhv);
  TranscriptParams host_params;
  host_params.hash = hash;
  host_params.augmented_challenge = ca1;
  host_params.t_id = tid_;
  host_params.sc_c = config_.sc_c;
  host_params.seqnum = s1_;
  host_params.host_nqn = config_.nqns.host;
  host_params.controller_nqn = config_.nqns.controller;
  host_params.direction = Direction::HostToController;
  Bytes response = compute_response(crypto_, host_key, host_params);

  reply_ = ReplyMessage{};
  reply_.t_id = tid_;
  reply_.hl = challenge_.hl;
  reply_.cvalid = cvalid;
  reply_.dhvlen = static_cast<std::uint16_t>(host_public.size());
  reply_.seqnum = s2_;
  reply_.r = response;
  reply_.dhv_h = host_public;
  reply_.c2 = c2_;

  state_ = SessionState::ReplyAccepted;
  return build_reply(reply_);
}

Result<Bytes> HostAuthSession::on_success1(const Bytes& message,
                                           const Bytes& controller_key) {
  if (state_ != SessionState::ReplyAccepted) {
    fail(Error::StateOutOfOrder, "Success1 only accepted after Reply");
    return Result<Bytes>(Error::StateOutOfOrder, last_message_);
  }
  auto parsed = parse_success1(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Result<Bytes>(parsed.error(), parsed.error_message());
  }
  Success1Message success1 = parsed.take();
  if (success1.t_id != tid_) {
    fail(Error::TidMismatch, "Success1 t_id differs from transaction");
    return Result<Bytes>(Error::TidMismatch, last_message_);
  }

  if (config_.mutual) {
    if (success1.rvalid != 1) {
      fail(Error::RvalidMissing, "Success1 rvalid=0 in mutual mode");
      return Result<Bytes>(Error::RvalidMissing, last_message_);
    }
    if (success1.r2.size() != challenge_.hl) {
      fail(Error::BadLength, "R2 length inconsistent with hl");
      return Result<Bytes>(Error::BadLength, last_message_);
    }
    Bytes ca2 = augment_challenge(crypto_, challenge_.hash_id, c2_, host_dhv_);
    TranscriptParams ctrl_params;
    ctrl_params.hash = challenge_.hash_id;
    ctrl_params.augmented_challenge = ca2;
    ctrl_params.t_id = tid_;
    ctrl_params.sc_c = config_.sc_c;
    ctrl_params.seqnum = s2_;
    ctrl_params.host_nqn = config_.nqns.host;
    ctrl_params.controller_nqn = config_.nqns.controller;
    ctrl_params.direction = Direction::ControllerToHost;
    Bytes expected_r2 = compute_response(crypto_, controller_key, ctrl_params);
    if (!constant_time_equal(expected_r2, success1.r2)) {
      fail(Error::ResponseMismatch, "controller response R2 mismatch");
      return Result<Bytes>(Error::ResponseMismatch, last_message_);
    }
  } else if (success1.rvalid != 0) {
    fail(Error::BadLength, "unexpected R2 in unidirectional mode");
    return Result<Bytes>(Error::BadLength, last_message_);
  }

  state_ = SessionState::Authenticated;
  last_error_ = Error::Ok;
  return build_success2(tid_);
}

Status HostAuthSession::on_failure(const Bytes& message) {
  auto parsed = parse_failure(message);
  if (!parsed.ok()) {
    fail(parsed.error(), parsed.error_message());
    return Status(parsed.error(), parsed.error_message());
  }
  fail(Error::PeerFailure,
       "peer reported AUTH_Failure reason=" +
           std::to_string(parsed.value().reason));
  return Status();
}

} // namespace nvme_dhchap
