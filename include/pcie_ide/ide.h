#ifndef PCIE_IDE_IDE_H
#define PCIE_IDE_IDE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pcie_ide {

using StreamId = std::uint8_t;
using Iv96 = std::array<std::uint8_t, 12>;

constexpr std::size_t kIdePrefixSize = 4U;
constexpr std::size_t kMacSize = 12U;
constexpr std::size_t kMaxTlpPayloadSize = 4096U;
constexpr std::uint8_t kIdePrefixType = 0x9U;
constexpr std::uint8_t kIdePrefixByte0 = 0x92U;

enum class Direction : std::uint8_t {
  Downstream = 0,
  Upstream = 1,
};

enum class SubStream : std::uint8_t {
  Posted = 0,
  NonPosted = 1,
  Completion = 2,
};

enum class KeySet : std::uint8_t {
  Zero = 0,
  One = 1,
};

enum class StreamKind : std::uint8_t {
  Link = 0,
  Selective = 1,
};

enum class TlpCategory : std::uint8_t {
  PostedRequest = 0,
  NonPostedRequest = 1,
  Completion = 2,
  Unknown = 3,
};

enum class TlpKind : std::uint8_t {
  MemoryRead = 0,
  MemoryWrite = 1,
  Completion = 2,
  Other = 3,
};

enum class ErrorCode : std::uint8_t {
  Ok = 0,
  InvalidArgument,
  BufferTooShort,
  InvalidPrefixType,
  ReservedBitsSet,
  InvalidSubStream,
  MacNotPresent,
  TrailingBytes,
  MalformedTlp,
  UnsupportedTlp,
  StreamNotConfigured,
  DuplicateStream,
  KeySetAlreadyActive,
  KeySetNotActive,
  KeySetStopped,
  KeySlotExhausted,
  PlaintextTlpRejected,
  StreamIdMismatch,
  SubStreamMismatch,
  ReplayDetected,
  SequenceRollback,
  SequenceGap,
  MacVerificationFailed,
  CryptoCallbackMissing,
  CryptoOutputTooSmall,
  AddressAssociationMissing,
  AddressOutOfRange,
  RequesterIdOutOfRange,
  CounterExhausted,
  FuseLatched,
};

class Status {
 public:
  constexpr Status() noexcept = default;
  constexpr explicit Status(ErrorCode code) noexcept : code_(code) {}

  [[nodiscard]] constexpr bool ok() const noexcept {
    return code_ == ErrorCode::Ok;
  }
  [[nodiscard]] constexpr explicit operator bool() const noexcept {
    return ok();
  }
  [[nodiscard]] constexpr ErrorCode code() const noexcept {
    return code_;
  }
  [[nodiscard]] const char* message() const noexcept;

 private:
  ErrorCode code_ = ErrorCode::Ok;
};

struct ByteSpan {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0U;

  constexpr ByteSpan() noexcept = default;
  constexpr ByteSpan(const std::uint8_t* bytes, std::size_t length) noexcept
      : data(bytes), size(length) {}

  template <std::size_t N>
  constexpr explicit ByteSpan(const std::array<std::uint8_t, N>& bytes) noexcept
      : data(bytes.data()), size(N) {}

  [[nodiscard]] constexpr bool empty() const noexcept {
    return size == 0U;
  }
};

struct MutableByteSpan {
  std::uint8_t* data = nullptr;
  std::size_t size = 0U;

  constexpr MutableByteSpan() noexcept = default;
  constexpr MutableByteSpan(std::uint8_t* bytes, std::size_t length) noexcept
      : data(bytes), size(length) {}

  template <std::size_t N>
  constexpr explicit MutableByteSpan(std::array<std::uint8_t, N>& bytes) noexcept
      : data(bytes.data()), size(N) {}

  [[nodiscard]] constexpr bool empty() const noexcept {
    return size == 0U;
  }
};

// The 4-byte IDE prefix uses the following wire layout:
//   byte 0: prefix type 1001b in bits 7:4, format 0010b in bits 3:0 (0x92)
//   byte 1: Stream ID
//   byte 2: M, K, PR, NPR, CPL, T, P, reserved (bits 7:0 respectively)
//   byte 3: reserved
// The PR/NPR/CPL bits are mutually exclusive and select the sub-stream.
struct IdePrefix {
  StreamId stream_id = 0U;
  KeySet key_set = KeySet::Zero;
  SubStream sub_stream = SubStream::Posted;
  bool mac_present = false;
  bool trusted = false;
  bool pcrc_present = false;
  std::uint8_t reserved = 0U;
};

Status parseIdePrefix(ByteSpan bytes, IdePrefix& out) noexcept;
Status makeIdePrefix(const IdePrefix& prefix,
                     std::array<std::uint8_t, kIdePrefixSize>& out) noexcept;

struct TlpHeader {
  std::uint8_t fmt = 0U;
  std::uint8_t type = 0U;
  std::uint16_t requester_id = 0U;
  std::uint16_t completer_id = 0U;
  std::uint64_t address = 0U;
  std::uint32_t length_dwords = 0U;
  std::uint32_t payload_bytes = 0U;
  std::size_t header_bytes = 0U;
  bool has_data = false;
  bool digest_present = false;
  TlpCategory category = TlpCategory::Unknown;
  TlpKind kind = TlpKind::Other;
};

struct ParsedTlp {
  bool has_ide_prefix = false;
  IdePrefix prefix{};
  TlpHeader header{};
  std::size_t prefix_offset = 0U;
  std::size_t header_offset = 0U;
  std::size_t payload_offset = 0U;
  std::size_t payload_size = 0U;
  std::size_t digest_offset = 0U;
  std::size_t mac_offset = 0U;
  std::array<std::uint8_t, kMacSize> mac{};
  ByteSpan aad{};
  ByteSpan ciphertext{};
};

Status parseTlp(ByteSpan packet, ParsedTlp& out) noexcept;

struct IdeAssociation {
  std::uint64_t address_base = 0U;
  std::uint64_t address_limit = 0U;
  std::uint16_t requester_id_first = 0U;
  std::uint16_t requester_id_last = 0U;
};

struct KeySlotConfig {
  std::uint8_t key_slot = 0U;
  std::uint64_t initial_counter = 0U;
  // The slot is closed after this many authenticated packets. A subsequent
  // packet carrying the old K bit latches the security fuse.
  std::uint64_t max_tlp_count = UINT64_MAX;
};

enum class IdeKmOperation : std::uint8_t {
  KeySetGo = 0,
  KeySetStop = 1,
};

struct IdeKmEvent {
  IdeKmOperation operation = IdeKmOperation::KeySetGo;
  StreamId stream_id = 0U;
  Direction direction = Direction::Downstream;
  KeySet key_set = KeySet::Zero;
  KeySlotConfig key_slot{};
};

struct StreamConfig {
  StreamId stream_id = 0U;
  StreamKind kind = StreamKind::Link;
  bool secure_downstream = true;
  bool secure_upstream = true;
  KeySet initial_key_set = KeySet::Zero;
  KeySlotConfig initial_key_slot{};
  std::vector<IdeAssociation> associations{};
};

// The callback receives the key selector and IV. It must verify the 12-byte
// truncated AES-GCM tag and write plaintext for the ciphertext into output.
struct AesGcmParams {
  StreamId stream_id = 0U;
  Direction direction = Direction::Downstream;
  SubStream sub_stream = SubStream::Posted;
  KeySet key_set = KeySet::Zero;
  std::uint8_t key_slot = 0U;
  Iv96 iv{};
  ByteSpan aad{};
  std::array<std::uint8_t, kMacSize> tag{};
};

using AesGcmOpenCallback = bool (*)(void* context,
                                    const AesGcmParams& params,
                                    ByteSpan ciphertext,
                                    MutableByteSpan plaintext) noexcept;
using AesGcmSealCallback = bool (*)(void* context,
                                    const AesGcmParams& params,
                                    ByteSpan plaintext,
                                    MutableByteSpan ciphertext,
                                    std::array<std::uint8_t, kMacSize>& tag) noexcept;

struct AesGcmCallbacks {
  AesGcmOpenCallback open = nullptr;
  AesGcmSealCallback seal = nullptr;
};

struct VerifiedTlp {
  bool ide_protected = false;
  IdePrefix prefix{};
  TlpHeader header{};
  std::uint64_t invocation_counter = 0U;
  std::array<std::uint8_t, kMacSize> mac{};
  ByteSpan aad{};
  ByteSpan ciphertext{};
  std::size_t plaintext_size = 0U;
};

struct FuseRecord {
  bool latched = false;
  ErrorCode reason = ErrorCode::Ok;
  StreamId stream_id = 0U;
  Direction direction = Direction::Downstream;
  std::uint64_t invocation_counter = 0U;
};

[[nodiscard]] Iv96 makeInvocationIv(StreamId stream_id,
                                    Direction direction,
                                    SubStream sub_stream,
                                    std::uint64_t invocation_counter) noexcept;

class IdeVerifier {
 public:
  explicit IdeVerifier(AesGcmCallbacks callbacks = {},
                       void* crypto_context = nullptr);
  ~IdeVerifier();

  IdeVerifier(const IdeVerifier&) = delete;
  IdeVerifier& operator=(const IdeVerifier&) = delete;
  IdeVerifier(IdeVerifier&&) noexcept;
  IdeVerifier& operator=(IdeVerifier&&) noexcept;

  Status addStream(const StreamConfig& config) noexcept;
  Status setSecure(StreamId stream_id, Direction direction,
                   bool secure) noexcept;
  Status keySetGo(StreamId stream_id, Direction direction, KeySet key_set,
                  const KeySlotConfig& config) noexcept;
  Status keySetStop(StreamId stream_id, Direction direction,
                    KeySet key_set) noexcept;
  Status applyIdeKmEvent(const IdeKmEvent& event) noexcept;

  Status verifyTlp(StreamId expected_stream_id, Direction direction,
                   ByteSpan packet, MutableByteSpan plaintext = {},
                   VerifiedTlp* out = nullptr) noexcept;

  // Use this overload when the platform supplies the received invocation
  // counter out-of-band. A counter below the expected value is a replay or
  // rollback; a counter above it is a sequence gap.
  Status verifyTlpAtCounter(StreamId expected_stream_id, Direction direction,
                            ByteSpan packet, std::uint64_t received_counter,
                            MutableByteSpan plaintext = {},
                            VerifiedTlp* out = nullptr) noexcept;

  [[nodiscard]] bool fused() const noexcept;
  [[nodiscard]] FuseRecord fuseRecord() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pcie_ide

#endif  // PCIE_IDE_IDE_H
