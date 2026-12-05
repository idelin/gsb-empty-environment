#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace iec62351_6 {

constexpr size_t kFixedHeaderSize = 8;
constexpr size_t kKeyIdSize = 4;
constexpr size_t kAesIvSize = 12;
constexpr uint16_t kSecurityInfoFlag = 0x8000;
constexpr uint16_t kKeyVersionMask = 0x7FFF;

enum class Algorithm : uint8_t {
  None = 0,
  HmacSha256_80 = 1,
  HmacSha256_128 = 2,
  HmacSha256_256 = 3,
  AesGmac_64 = 4,
  AesGmac_128 = 5,
};

enum class FrameKind : uint8_t {
  Goose,
  Sv,
};

enum class ParseErrorCode : uint8_t {
  TruncatedHeader,
  TruncatedFrame,
  BerEncoding,
  ExtendedLengthMismatch,
  OuterLengthMismatch,
  UnknownAlgorithm,
  InvalidKeyId,
  InvalidInitializationVector,
  UnknownPayloadTag,
  MissingRequiredField,
  InvalidFieldValue,
  MacTagLength,
  TrailingBytes,
};

const char* parseErrorCodeName(ParseErrorCode code);
const char* algorithmName(Algorithm algorithm);
size_t macTagLength(Algorithm algorithm);
bool isHmacAlgorithm(Algorithm algorithm);
bool isGmacAlgorithm(Algorithm algorithm);

struct ExtendedSecurityInfo {
  uint8_t version = 1;
  uint32_t time_of_current_key = 0;
  uint16_t time_to_next_key_minutes = 0;
  Algorithm algorithm = Algorithm::None;
  std::array<uint8_t, kKeyIdSize> key_id{};
  std::array<uint8_t, kAesIvSize> initialization_vector{};
};

struct GooseFields {
  std::string gocb_ref;
  uint32_t time_allowed_to_live_ms = 0;
  uint32_t st_num = 0;
  uint32_t sq_num = 0;
  bool simulation = false;
  uint32_t conf_rev = 0;
  bool has_conf_rev = false;
  uint64_t event_time_seconds = 0;
  bool has_event_time = false;
};

struct SvFields {
  std::string sv_id;
  uint32_t smp_cnt = 0;
  uint32_t conf_rev = 0;
  bool has_conf_rev = false;
};

struct Frame {
  std::vector<uint8_t> raw;
  uint16_t app_id = 0;
  uint16_t length = 0;
  uint16_t reserved1 = 0;
  uint16_t reserved2 = 0;
  bool security_info_flag = false;
  uint16_t key_version = 0;
  ExtendedSecurityInfo security;
  FrameKind kind = FrameKind::Goose;
  GooseFields goose;
  SvFields sv;
  std::vector<uint8_t> extended_pdu;
  std::vector<uint8_t> application_pdu;
  std::vector<uint8_t> mac_tag;
  size_t signed_length = 0;
};

struct ParseResult {
  bool ok = false;
  ParseErrorCode error = ParseErrorCode::TruncatedFrame;
  std::string message;
  Frame frame;
};

struct KeyMaterial {
  std::vector<uint8_t> secret;
};

struct SecurityPolicy {
  Algorithm required_algorithm = Algorithm::HmacSha256_256;
  uint64_t key_grace_seconds = 0;
  bool allow_simulation = false;
  uint32_t default_sv_cycle_modulus = 4000;
  bool enforce_sv_modulus = true;
  uint32_t sv_max_forward_gap = 32;
};

enum class RejectReason : uint8_t {
  None,
  ParseError,
  AlgorithmDowngrade,
  MacTagLength,
  UnknownKeyId,
  InvalidKeyMaterial,
  KeyNotYetValid,
  KeyExpired,
  AuthenticationFailed,
  StaleTtl,
  SimulationForbidden,
  GooseStateRollback,
  GooseSequenceRepeat,
  GooseSequenceResetRequired,
  SvSequenceReplay,
  SvCountOutOfRange,
  ConfRevMismatch,
};

const char* rejectReasonName(RejectReason reason);

struct VerifyResult {
  bool accepted = false;
  RejectReason reason = RejectReason::None;
  std::string message;
  ParseResult parse;
};

}  // namespace iec62351_6
