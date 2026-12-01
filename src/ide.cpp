#include "pcie_ide/ide.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace pcie_ide {
namespace {

constexpr std::size_t kSubStreamCount = 3U;
constexpr std::size_t kKeySetCount = 2U;
constexpr std::size_t kDirectionCount = 2U;
constexpr std::size_t kReplayWindowSize = 8U;

constexpr std::uint8_t kPrefixMacMask = 0x80U;
constexpr std::uint8_t kPrefixKeySetMask = 0x40U;
constexpr std::uint8_t kPrefixPostedMask = 0x20U;
constexpr std::uint8_t kPrefixNonPostedMask = 0x10U;
constexpr std::uint8_t kPrefixCompletionMask = 0x08U;
constexpr std::uint8_t kPrefixTrustedMask = 0x04U;
constexpr std::uint8_t kPrefixPcrcMask = 0x02U;
constexpr std::uint8_t kPrefixReservedMask = 0x01U;

constexpr std::size_t index(Direction direction) noexcept {
  return static_cast<std::size_t>(direction);
}

constexpr std::size_t index(SubStream sub_stream) noexcept {
  return static_cast<std::size_t>(sub_stream);
}

constexpr std::size_t index(KeySet key_set) noexcept {
  return static_cast<std::size_t>(key_set);
}

constexpr bool valid(Direction direction) noexcept {
  return index(direction) < kDirectionCount;
}

constexpr bool valid(SubStream sub_stream) noexcept {
  return index(sub_stream) < kSubStreamCount;
}

constexpr bool valid(KeySet key_set) noexcept {
  return index(key_set) < kKeySetCount;
}

constexpr std::uint16_t read16(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(bytes[0]) |
      static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(bytes[1]) << 8U));
}

constexpr std::uint32_t read32(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint32_t>(bytes[0]) |
         (static_cast<std::uint32_t>(bytes[1]) << 8U) |
         (static_cast<std::uint32_t>(bytes[2]) << 16U) |
         (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

constexpr bool addOverflows(std::uint64_t left,
                            std::uint64_t right) noexcept {
  return left > (std::numeric_limits<std::uint64_t>::max() - right);
}

struct CounterState {
  std::uint64_t next_counter = 0U;
  std::array<std::array<std::uint8_t, kMacSize>, kReplayWindowSize> tags{};
  std::size_t tag_count = 0U;
  std::size_t tag_next = 0U;

  void clear() noexcept {
    next_counter = 0U;
    tags = {};
    tag_count = 0U;
    tag_next = 0U;
  }

  [[nodiscard]] bool seenTag(
      const std::array<std::uint8_t, kMacSize>& tag) const noexcept {
    for (std::size_t i = 0U; i < tag_count; ++i) {
      if (tags[i] == tag) {
        return true;
      }
    }
    return false;
  }

  void rememberTag(const std::array<std::uint8_t, kMacSize>& tag) noexcept {
    tags[tag_next] = tag;
    tag_next = (tag_next + 1U) % kReplayWindowSize;
    if (tag_count < kReplayWindowSize) {
      ++tag_count;
    }
  }
};

struct KeySetState {
  bool active = false;
  bool stopped = false;
  bool exhausted = false;
  std::uint8_t key_slot = 0U;
  std::uint64_t max_tlp_count = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t accepted_count = 0U;
  std::array<CounterState, kSubStreamCount> counters{};
};

struct DirectionState {
  bool secure = true;
  std::array<KeySetState, kKeySetCount> key_sets{};
};

struct StreamState {
  StreamConfig config{};
  std::array<DirectionState, kDirectionCount> directions{};
};

void activate(KeySetState& state, const KeySlotConfig& config) noexcept {
  state.active = true;
  state.stopped = false;
  state.exhausted = false;
  state.key_slot = config.key_slot;
  state.max_tlp_count = config.max_tlp_count;
  state.accepted_count = 0U;
  for (CounterState& counter : state.counters) {
    counter.clear();
    counter.next_counter = config.initial_counter;
  }
}

std::uint32_t headerSize(std::uint8_t fmt) noexcept {
  return (fmt & 0x1U) != 0U ? 16U : 12U;
}

void classifyTlp(TlpHeader& header) noexcept {
  if ((header.type == 0x00U || header.type == 0x01U) &&
      (header.fmt == 0x00U || header.fmt == 0x01U)) {
    header.kind = TlpKind::MemoryRead;
    header.category = TlpCategory::NonPostedRequest;
    return;
  }
  if (header.type == 0x00U &&
      (header.fmt == 0x02U || header.fmt == 0x03U)) {
    header.kind = TlpKind::MemoryWrite;
    header.category = TlpCategory::PostedRequest;
    return;
  }
  if (header.type == 0x0AU || header.type == 0x0BU) {
    header.kind = TlpKind::Completion;
    header.category = TlpCategory::Completion;
    return;
  }
  if (header.type == 0x02U) {
    header.kind = TlpKind::Other;
    header.category = TlpCategory::NonPostedRequest;
    return;
  }
  if (header.type == 0x04U || header.type == 0x05U ||
      (header.type >= 0x0CU && header.type <= 0x0EU)) {
    header.kind = TlpKind::Other;
    header.category = TlpCategory::NonPostedRequest;
    return;
  }
  if ((header.type & 0x10U) != 0U) {
    header.kind = TlpKind::Other;
    header.category = TlpCategory::PostedRequest;
    return;
  }
  header.kind = TlpKind::Other;
  header.category = TlpCategory::Unknown;
}

SubStream expectedSubStream(TlpCategory category) noexcept {
  switch (category) {
    case TlpCategory::PostedRequest:
      return SubStream::Posted;
    case TlpCategory::NonPostedRequest:
      return SubStream::NonPosted;
    case TlpCategory::Completion:
      return SubStream::Completion;
    case TlpCategory::Unknown:
      break;
  }
  return SubStream::Posted;
}

bool associationMatchesAddressAndRid(const IdeAssociation& association,
                                     std::uint64_t address_first,
                                     std::uint64_t address_last,
                                     std::uint16_t requester_id) noexcept {
  return address_first >= association.address_base &&
         address_last <= association.address_limit &&
         requester_id >= association.requester_id_first &&
         requester_id <= association.requester_id_last;
}

}  // namespace

const char* Status::message() const noexcept {
  switch (code_) {
    case ErrorCode::Ok:
      return "ok";
    case ErrorCode::InvalidArgument:
      return "invalid argument";
    case ErrorCode::BufferTooShort:
      return "buffer too short";
    case ErrorCode::InvalidPrefixType:
      return "invalid IDE prefix type";
    case ErrorCode::ReservedBitsSet:
      return "reserved IDE prefix bits are not zero";
    case ErrorCode::InvalidSubStream:
      return "exactly one PR/NPR/CPL bit must be set";
    case ErrorCode::MacNotPresent:
      return "IDE prefix does not advertise a MAC";
    case ErrorCode::TrailingBytes:
      return "unexpected bytes after TLP authentication tag";
    case ErrorCode::MalformedTlp:
      return "malformed PCIe TLP";
    case ErrorCode::UnsupportedTlp:
      return "unsupported PCIe TLP";
    case ErrorCode::StreamNotConfigured:
      return "IDE stream is not configured";
    case ErrorCode::DuplicateStream:
      return "IDE stream is already configured";
    case ErrorCode::KeySetAlreadyActive:
      return "IDE key set is already active";
    case ErrorCode::KeySetNotActive:
      return "IDE key set is not active";
    case ErrorCode::KeySetStopped:
      return "packet uses a stopped IDE key set";
    case ErrorCode::KeySlotExhausted:
      return "packet uses an exhausted IDE key slot";
    case ErrorCode::PlaintextTlpRejected:
      return "plaintext TLP rejected on secure IDE stream";
    case ErrorCode::StreamIdMismatch:
      return "IDE prefix Stream ID does not match the bound stream";
    case ErrorCode::SubStreamMismatch:
      return "IDE prefix sub-stream does not match the TLP category";
    case ErrorCode::ReplayDetected:
      return "replayed IDE TLP authentication tag";
    case ErrorCode::SequenceRollback:
      return "IDE invocation counter rollback";
    case ErrorCode::SequenceGap:
      return "IDE invocation counter gap";
    case ErrorCode::MacVerificationFailed:
      return "IDE MAC verification failed";
    case ErrorCode::CryptoCallbackMissing:
      return "AES-GCM open callback is not configured";
    case ErrorCode::CryptoOutputTooSmall:
      return "plaintext output buffer is too small";
    case ErrorCode::AddressAssociationMissing:
      return "selective stream has no address association";
    case ErrorCode::AddressOutOfRange:
      return "TLP address is outside the stream address association";
    case ErrorCode::RequesterIdOutOfRange:
      return "TLP Requester ID is outside the stream association";
    case ErrorCode::CounterExhausted:
      return "IDE invocation counter exhausted";
    case ErrorCode::FuseLatched:
      return "security fuse is latched";
  }
  return "unknown error";
}

Status parseIdePrefix(ByteSpan bytes, IdePrefix& out) noexcept {
  if (bytes.data == nullptr || bytes.size < kIdePrefixSize) {
    return Status(ErrorCode::BufferTooShort);
  }

  const std::uint8_t byte0 = bytes.data[0];
  const std::uint8_t byte1 = bytes.data[1];
  const std::uint8_t byte2 = bytes.data[2];
  const std::uint8_t byte3 = bytes.data[3];

  const std::uint8_t prefix_type =
      static_cast<std::uint8_t>((byte0 >> 4U) & 0x0FU);
  const std::uint8_t prefix_format =
      static_cast<std::uint8_t>(byte0 & 0x0FU);
  if (prefix_type != kIdePrefixType || prefix_format != 0x02U) {
    return Status(ErrorCode::InvalidPrefixType);
  }

  const std::uint8_t reserved = static_cast<std::uint8_t>(
      byte3 | (byte2 & kPrefixReservedMask));
  if (reserved != 0U) {
    return Status(ErrorCode::ReservedBitsSet);
  }

  const unsigned posted =
      (byte2 & kPrefixPostedMask) != 0U ? 1U : 0U;
  const unsigned non_posted =
      (byte2 & kPrefixNonPostedMask) != 0U ? 1U : 0U;
  const unsigned completion =
      (byte2 & kPrefixCompletionMask) != 0U ? 1U : 0U;
  if ((posted + non_posted + completion) != 1U) {
    return Status(ErrorCode::InvalidSubStream);
  }

  out.stream_id = byte1;
  out.key_set = (byte2 & kPrefixKeySetMask) != 0U ? KeySet::One : KeySet::Zero;
  out.mac_present = (byte2 & kPrefixMacMask) != 0U;
  out.trusted = (byte2 & kPrefixTrustedMask) != 0U;
  out.pcrc_present = (byte2 & kPrefixPcrcMask) != 0U;
  out.reserved = 0U;
  if (posted != 0U) {
    out.sub_stream = SubStream::Posted;
  } else if (non_posted != 0U) {
    out.sub_stream = SubStream::NonPosted;
  } else {
    out.sub_stream = SubStream::Completion;
  }
  return Status();
}

Status makeIdePrefix(
    const IdePrefix& prefix,
    std::array<std::uint8_t, kIdePrefixSize>& out) noexcept {
  if (!valid(prefix.sub_stream) || !valid(prefix.key_set) || prefix.reserved != 0U) {
    return Status(ErrorCode::InvalidArgument);
  }

  out[0] = kIdePrefixByte0;
  out[1] = prefix.stream_id;
  out[2] = static_cast<std::uint8_t>(
      (prefix.mac_present ? kPrefixMacMask : 0U) |
      (prefix.key_set == KeySet::One ? kPrefixKeySetMask : 0U) |
      (prefix.sub_stream == SubStream::Posted ? kPrefixPostedMask : 0U) |
      (prefix.sub_stream == SubStream::NonPosted ? kPrefixNonPostedMask : 0U) |
      (prefix.sub_stream == SubStream::Completion ? kPrefixCompletionMask : 0U) |
      (prefix.trusted ? kPrefixTrustedMask : 0U) |
      (prefix.pcrc_present ? kPrefixPcrcMask : 0U));
  out[3] = 0U;
  return Status();
}

Status parseTlp(ByteSpan packet, ParsedTlp& out) noexcept {
  if (packet.data == nullptr || packet.size == 0U) {
    return Status(ErrorCode::InvalidArgument);
  }

  ParsedTlp parsed{};
  if ((packet.data[0] & 0xE0U) == 0x80U) {
    if (packet.size < kIdePrefixSize) {
      return Status(ErrorCode::BufferTooShort);
    }
    const Status prefix_status =
        parseIdePrefix(ByteSpan(packet.data, kIdePrefixSize), parsed.prefix);
    if (!prefix_status.ok()) {
      return prefix_status;
    }
    parsed.has_ide_prefix = true;
    parsed.prefix_offset = 0U;
    parsed.header_offset = kIdePrefixSize;
  } else {
    parsed.prefix_offset = 0U;
    parsed.header_offset = 0U;
  }

  if (packet.size < parsed.header_offset + 3U) {
    return Status(ErrorCode::BufferTooShort);
  }

  const std::uint8_t* header = packet.data + parsed.header_offset;
  const std::uint8_t fmt = static_cast<std::uint8_t>((header[0] >> 5U) & 0x07U);
  const std::uint8_t type = static_cast<std::uint8_t>(header[0] & 0x1FU);
  if (fmt >= 0x04U) {
    return Status(ErrorCode::MalformedTlp);
  }

  TlpHeader parsed_header{};
  parsed_header.fmt = fmt;
  parsed_header.type = type;
  parsed_header.header_bytes = headerSize(fmt);
  parsed_header.digest_present = (header[1] & 0x80U) != 0U;
  if (packet.size < parsed.header_offset + parsed_header.header_bytes) {
    return Status(ErrorCode::BufferTooShort);
  }

  const std::uint32_t length_dwords =
      (static_cast<std::uint32_t>(header[2] & 0x03U) << 8U) |
      static_cast<std::uint32_t>(header[3]);
  parsed_header.length_dwords = length_dwords == 0U ? 1024U : length_dwords;
  parsed_header.has_data = (fmt & 0x02U) != 0U;
  parsed_header.payload_bytes =
      parsed_header.has_data ? parsed_header.length_dwords * 4U : 0U;

  const std::uint16_t low_id = read16(header + 4U);
  if (type == 0x0AU || type == 0x0BU) {
    parsed_header.completer_id = low_id;
    parsed_header.requester_id =
        parsed_header.header_bytes >= 12U ? read16(header + 8U) : 0U;
  } else {
    parsed_header.requester_id = low_id;
  }

  classifyTlp(parsed_header);
  if (parsed_header.kind == TlpKind::MemoryRead ||
      parsed_header.kind == TlpKind::MemoryWrite) {
    const std::uint64_t low_address =
        static_cast<std::uint64_t>(read32(header + 8U) & 0xFFFFFFFCU);
    if (parsed_header.header_bytes == 16U) {
      parsed_header.address =
          low_address |
          (static_cast<std::uint64_t>(read32(header + 12U)) << 32U);
    } else {
      parsed_header.address = low_address;
    }
  }

  const std::size_t payload_offset =
      parsed.header_offset + parsed_header.header_bytes;
  const std::size_t digest_bytes = parsed_header.digest_present ? 4U : 0U;
  const std::size_t mac_bytes =
      parsed.has_ide_prefix && parsed.prefix.mac_present ? kMacSize : 0U;
  if (addOverflows(static_cast<std::uint64_t>(payload_offset),
                   static_cast<std::uint64_t>(parsed_header.payload_bytes)) ||
      addOverflows(
          static_cast<std::uint64_t>(payload_offset) +
              static_cast<std::uint64_t>(parsed_header.payload_bytes),
          static_cast<std::uint64_t>(digest_bytes + mac_bytes))) {
    return Status(ErrorCode::MalformedTlp);
  }

  const std::size_t expected_size =
      payload_offset + static_cast<std::size_t>(parsed_header.payload_bytes) +
      digest_bytes + mac_bytes;
  if (packet.size < expected_size) {
    return Status(ErrorCode::BufferTooShort);
  }
  if (packet.size > expected_size) {
    return Status(ErrorCode::TrailingBytes);
  }

  parsed.payload_offset = payload_offset;
  parsed.payload_size = parsed_header.payload_bytes;
  parsed.digest_offset = payload_offset + parsed_header.payload_bytes;
  parsed.aad = ByteSpan(packet.data, payload_offset);
  parsed.ciphertext =
      ByteSpan(packet.data + parsed.payload_offset, parsed.payload_size);
  if (mac_bytes != 0U) {
    parsed.mac_offset = expected_size - kMacSize;
    std::copy(packet.data + parsed.mac_offset, packet.data + expected_size,
              parsed.mac.begin());
  } else {
    parsed.mac_offset = expected_size;
    parsed.mac = {};
  }

  parsed.header = parsed_header;
  out = parsed;
  return Status();
}

Iv96 makeInvocationIv(StreamId stream_id, Direction direction,
                      SubStream sub_stream,
                      std::uint64_t invocation_counter) noexcept {
  Iv96 iv{};
  iv[2] = stream_id;
  iv[3] = static_cast<std::uint8_t>(
      (static_cast<std::uint8_t>(direction) << 7U) |
      (static_cast<std::uint8_t>(sub_stream) << 4U));
  for (std::size_t i = 0U; i < 8U; ++i) {
    const unsigned shift = static_cast<unsigned>((7U - i) * 8U);
    iv[4U + i] = static_cast<std::uint8_t>(
        (invocation_counter >> shift) & 0xFFU);
  }
  return iv;
}

struct IdeVerifier::Impl {
  AesGcmCallbacks callbacks{};
  void* crypto_context = nullptr;
  std::vector<StreamState> streams{};
  FuseRecord fuse{};

  StreamState* findStream(StreamId stream_id) noexcept {
    for (StreamState& stream : streams) {
      if (stream.config.stream_id == stream_id) {
        return &stream;
      }
    }
    return nullptr;
  }

  [[nodiscard]] const StreamState* findStream(
      StreamId stream_id) const noexcept {
    for (const StreamState& stream : streams) {
      if (stream.config.stream_id == stream_id) {
        return &stream;
      }
    }
    return nullptr;
  }

  Status latch(ErrorCode reason, StreamId stream_id, Direction direction,
               std::uint64_t counter) noexcept {
    if (!fuse.latched) {
      fuse.latched = true;
      fuse.reason = reason;
      fuse.stream_id = stream_id;
      fuse.direction = direction;
      fuse.invocation_counter = counter;
    }
    return Status(reason);
  }

  Status checkAssociation(const StreamState& stream, const TlpHeader& header,
                          StreamId stream_id, Direction direction,
                          std::uint64_t counter) noexcept {
    if (stream.config.kind != StreamKind::Selective ||
        (header.kind != TlpKind::MemoryRead &&
         header.kind != TlpKind::MemoryWrite)) {
      return Status();
    }
    if (stream.config.associations.empty()) {
      return latch(ErrorCode::AddressAssociationMissing, stream_id, direction,
                   counter);
    }

    const std::uint64_t byte_count =
        static_cast<std::uint64_t>(header.length_dwords) * 4U;
    if (byte_count == 0U || addOverflows(header.address, byte_count - 1U)) {
      return latch(ErrorCode::AddressOutOfRange, stream_id, direction,
                   counter);
    }
    const std::uint64_t address_last =
        header.address + (byte_count - 1U);

    bool rid_matched = false;
    bool address_matched = false;
    for (const IdeAssociation& association : stream.config.associations) {
      if (associationMatchesAddressAndRid(
              association, header.address, address_last,
              header.requester_id)) {
        return Status();
      }
      const bool rid_ok =
          header.requester_id >= association.requester_id_first &&
          header.requester_id <= association.requester_id_last;
      const bool address_ok =
          header.address >= association.address_base &&
          address_last <= association.address_limit;
      rid_matched = rid_matched || rid_ok;
      address_matched = address_matched || address_ok;
    }

    if (rid_matched && !address_matched) {
      return latch(ErrorCode::AddressOutOfRange, stream_id, direction,
                   counter);
    }
    if (address_matched && !rid_matched) {
      return latch(ErrorCode::RequesterIdOutOfRange, stream_id, direction,
                   counter);
    }
    return latch(ErrorCode::AddressOutOfRange, stream_id, direction, counter);
  }
};

IdeVerifier::IdeVerifier(AesGcmCallbacks callbacks, void* crypto_context)
    : impl_(std::make_unique<Impl>()) {
  impl_->callbacks = callbacks;
  impl_->crypto_context = crypto_context;
}

IdeVerifier::~IdeVerifier() = default;

IdeVerifier::IdeVerifier(IdeVerifier&&) noexcept = default;
IdeVerifier& IdeVerifier::operator=(IdeVerifier&&) noexcept = default;

Status IdeVerifier::addStream(const StreamConfig& config) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (impl_->findStream(config.stream_id) != nullptr) {
    return Status(ErrorCode::DuplicateStream);
  }
  if (!valid(config.initial_key_set) ||
      config.initial_key_slot.max_tlp_count == 0U) {
    return Status(ErrorCode::InvalidArgument);
  }
  for (const IdeAssociation& association : config.associations) {
    if (association.address_base > association.address_limit ||
        association.requester_id_first > association.requester_id_last) {
      return Status(ErrorCode::InvalidArgument);
    }
  }

  StreamState stream{};
  stream.config = config;
  for (DirectionState& direction : stream.directions) {
    direction.secure = true;
    for (KeySetState& key_set : direction.key_sets) {
      key_set = KeySetState{};
    }
  }

  Direction direction = Direction::Downstream;
  stream.directions[index(direction)].secure = config.secure_downstream;
  activate(stream.directions[index(direction)]
               .key_sets[index(config.initial_key_set)],
           config.initial_key_slot);
  direction = Direction::Upstream;
  stream.directions[index(direction)].secure = config.secure_upstream;
  activate(stream.directions[index(direction)]
               .key_sets[index(config.initial_key_set)],
           config.initial_key_slot);

  impl_->streams.push_back(std::move(stream));
  return Status();
}

Status IdeVerifier::setSecure(StreamId stream_id, Direction direction,
                              bool secure) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (!valid(direction)) {
    return Status(ErrorCode::InvalidArgument);
  }
  StreamState* stream = impl_->findStream(stream_id);
  if (stream == nullptr) {
    return Status(ErrorCode::StreamNotConfigured);
  }
  stream->directions[index(direction)].secure = secure;
  return Status();
}

Status IdeVerifier::keySetGo(StreamId stream_id, Direction direction,
                             KeySet key_set,
                             const KeySlotConfig& config) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (!valid(direction) || !valid(key_set) ||
      config.max_tlp_count == 0U) {
    return Status(ErrorCode::InvalidArgument);
  }
  StreamState* stream = impl_->findStream(stream_id);
  if (stream == nullptr) {
    return Status(ErrorCode::StreamNotConfigured);
  }

  KeySetState& state =
      stream->directions[index(direction)].key_sets[index(key_set)];
  if (state.active) {
    return Status(ErrorCode::KeySetAlreadyActive);
  }
  activate(state, config);
  return Status();
}

Status IdeVerifier::keySetStop(StreamId stream_id, Direction direction,
                               KeySet key_set) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (!valid(direction) || !valid(key_set)) {
    return Status(ErrorCode::InvalidArgument);
  }
  StreamState* stream = impl_->findStream(stream_id);
  if (stream == nullptr) {
    return Status(ErrorCode::StreamNotConfigured);
  }

  KeySetState& state =
      stream->directions[index(direction)].key_sets[index(key_set)];
  if (!state.active) {
    return Status(ErrorCode::KeySetNotActive);
  }
  state.active = false;
  state.stopped = true;
  return Status();
}

Status IdeVerifier::applyIdeKmEvent(const IdeKmEvent& event) noexcept {
  switch (event.operation) {
    case IdeKmOperation::KeySetGo:
      return keySetGo(event.stream_id, event.direction, event.key_set,
                      event.key_slot);
    case IdeKmOperation::KeySetStop:
      return keySetStop(event.stream_id, event.direction, event.key_set);
  }
  return Status(ErrorCode::InvalidArgument);
}

Status IdeVerifier::verifyTlp(StreamId expected_stream_id,
                              Direction direction, ByteSpan packet,
                              MutableByteSpan plaintext,
                              VerifiedTlp* out) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (!valid(direction) || packet.data == nullptr || packet.size == 0U) {
    return Status(ErrorCode::InvalidArgument);
  }

  StreamState* stream = impl_->findStream(expected_stream_id);
  if (stream == nullptr) {
    return Status(ErrorCode::StreamNotConfigured);
  }
  const bool secure = stream->directions[index(direction)].secure;

  ParsedTlp parsed{};
  const Status parse_status = parseTlp(packet, parsed);
  if (!parse_status.ok()) {
    if (secure) {
      return impl_->latch(parse_status.code(), expected_stream_id, direction,
                          0U);
    }
    return parse_status;
  }

  if (!parsed.has_ide_prefix) {
    if (secure) {
      return impl_->latch(ErrorCode::PlaintextTlpRejected, expected_stream_id,
                          direction, 0U);
    }
    if (out != nullptr) {
      *out = VerifiedTlp{};
      out->ide_protected = false;
      out->header = parsed.header;
      out->aad = parsed.aad;
      out->ciphertext = parsed.ciphertext;
      out->plaintext_size = parsed.payload_size;
    }
    return Status();
  }

  if (parsed.prefix.stream_id != expected_stream_id) {
    return impl_->latch(ErrorCode::StreamIdMismatch, expected_stream_id,
                        direction, 0U);
  }
  if (parsed.prefix.pcrc_present) {
    return impl_->latch(ErrorCode::UnsupportedTlp, expected_stream_id,
                        direction, 0U);
  }
  if (!parsed.prefix.mac_present) {
    return impl_->latch(ErrorCode::MacNotPresent, expected_stream_id,
                        direction, 0U);
  }
  if (parsed.header.category == TlpCategory::Unknown ||
      expectedSubStream(parsed.header.category) != parsed.prefix.sub_stream) {
    return impl_->latch(ErrorCode::SubStreamMismatch, expected_stream_id,
                        direction, 0U);
  }

  DirectionState& direction_state =
      stream->directions[index(direction)];
  KeySetState& key_set =
      direction_state.key_sets[index(parsed.prefix.key_set)];
  if (key_set.stopped) {
    return impl_->latch(ErrorCode::KeySetStopped, expected_stream_id,
                        direction, 0U);
  }
  if (key_set.exhausted) {
    return impl_->latch(ErrorCode::KeySlotExhausted, expected_stream_id,
                        direction, 0U);
  }
  if (!key_set.active) {
    return impl_->latch(ErrorCode::KeySetNotActive, expected_stream_id,
                        direction, 0U);
  }

  CounterState& counter =
      key_set.counters[index(parsed.prefix.sub_stream)];
  if (counter.seenTag(parsed.mac)) {
    return impl_->latch(ErrorCode::ReplayDetected, expected_stream_id,
                        direction, counter.next_counter);
  }

  const std::uint64_t invocation_counter = counter.next_counter;
  if ((plaintext.data == nullptr && plaintext.size != 0U) ||
      (plaintext.data != nullptr && plaintext.size < parsed.payload_size)) {
    return Status(ErrorCode::CryptoOutputTooSmall);
  }
  if (impl_->callbacks.open == nullptr) {
    return Status(ErrorCode::CryptoCallbackMissing);
  }

  AesGcmParams params{};
  params.stream_id = expected_stream_id;
  params.direction = direction;
  params.sub_stream = parsed.prefix.sub_stream;
  params.key_set = parsed.prefix.key_set;
  params.key_slot = key_set.key_slot;
  params.iv = makeInvocationIv(expected_stream_id, direction,
                               parsed.prefix.sub_stream,
                               invocation_counter);
  params.aad = parsed.aad;
  params.tag = parsed.mac;

  const MutableByteSpan output =
      parsed.payload_size == 0U || plaintext.data == nullptr
          ? MutableByteSpan()
          : MutableByteSpan(plaintext.data, parsed.payload_size);
  if (!impl_->callbacks.open(impl_->crypto_context, params,
                             parsed.ciphertext, output)) {
    return impl_->latch(ErrorCode::MacVerificationFailed,
                        expected_stream_id, direction, invocation_counter);
  }

  const Status association_status = impl_->checkAssociation(
      *stream, parsed.header, expected_stream_id, direction,
      invocation_counter);
  if (!association_status.ok()) {
    return association_status;
  }

  counter.rememberTag(parsed.mac);
  ++key_set.accepted_count;
  if (invocation_counter == std::numeric_limits<std::uint64_t>::max() ||
      key_set.accepted_count >= key_set.max_tlp_count) {
    key_set.active = false;
    key_set.exhausted = true;
  } else {
    counter.next_counter = invocation_counter + 1U;
  }

  if (out != nullptr) {
    *out = VerifiedTlp{};
    out->ide_protected = true;
    out->prefix = parsed.prefix;
    out->header = parsed.header;
    out->invocation_counter = invocation_counter;
    out->mac = parsed.mac;
    out->aad = parsed.aad;
    out->ciphertext = parsed.ciphertext;
    out->plaintext_size = parsed.payload_size;
  }
  return Status();
}

Status IdeVerifier::verifyTlpAtCounter(
    StreamId expected_stream_id, Direction direction, ByteSpan packet,
    std::uint64_t received_counter, MutableByteSpan plaintext,
    VerifiedTlp* out) noexcept {
  if (impl_->fuse.latched) {
    return Status(ErrorCode::FuseLatched);
  }
  if (!valid(direction) || packet.data == nullptr) {
    return Status(ErrorCode::InvalidArgument);
  }

  StreamState* stream = impl_->findStream(expected_stream_id);
  if (stream == nullptr) {
    return Status(ErrorCode::StreamNotConfigured);
  }

  ParsedTlp parsed{};
  const Status parse_status = parseTlp(packet, parsed);
  if (!parse_status.ok()) {
    if (stream->directions[index(direction)].secure) {
      return impl_->latch(parse_status.code(), expected_stream_id, direction,
                          received_counter);
    }
    return parse_status;
  }
  if (!parsed.has_ide_prefix) {
    if (stream->directions[index(direction)].secure) {
      return impl_->latch(ErrorCode::PlaintextTlpRejected, expected_stream_id,
                          direction, received_counter);
    }
    return verifyTlp(expected_stream_id, direction, packet, plaintext, out);
  }
  if (parsed.prefix.stream_id != expected_stream_id) {
    return impl_->latch(ErrorCode::StreamIdMismatch, expected_stream_id,
                        direction, received_counter);
  }
  if (parsed.prefix.pcrc_present) {
    return impl_->latch(ErrorCode::UnsupportedTlp, expected_stream_id,
                        direction, received_counter);
  }
  if (!parsed.prefix.mac_present) {
    return impl_->latch(ErrorCode::MacNotPresent, expected_stream_id,
                        direction, received_counter);
  }
  if (parsed.header.category == TlpCategory::Unknown ||
      expectedSubStream(parsed.header.category) != parsed.prefix.sub_stream) {
    return impl_->latch(ErrorCode::SubStreamMismatch, expected_stream_id,
                        direction, received_counter);
  }

  KeySetState& key_set =
      stream->directions[index(direction)]
          .key_sets[index(parsed.prefix.key_set)];
  if (key_set.stopped) {
    return impl_->latch(ErrorCode::KeySetStopped, expected_stream_id,
                        direction, received_counter);
  }
  if (key_set.exhausted) {
    return impl_->latch(ErrorCode::KeySlotExhausted, expected_stream_id,
                        direction, received_counter);
  }
  if (!key_set.active) {
    return impl_->latch(ErrorCode::KeySetNotActive, expected_stream_id,
                        direction, received_counter);
  }
  const CounterState& counter =
      key_set.counters[index(parsed.prefix.sub_stream)];
  if (received_counter < counter.next_counter) {
    return impl_->latch(ErrorCode::SequenceRollback, expected_stream_id,
                        direction, received_counter);
  }
  if (received_counter > counter.next_counter) {
    return impl_->latch(ErrorCode::SequenceGap, expected_stream_id,
                        direction, received_counter);
  }
  return verifyTlp(expected_stream_id, direction, packet, plaintext, out);
}

bool IdeVerifier::fused() const noexcept {
  return impl_->fuse.latched;
}

FuseRecord IdeVerifier::fuseRecord() const noexcept {
  return impl_->fuse;
}

}  // namespace pcie_ide
