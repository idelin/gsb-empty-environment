#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace sflow {

using ByteView = std::span<const std::byte>;

inline constexpr uint32_t kNoIndex = ~uint32_t{0};
inline constexpr uint32_t kEnterpriseStandard = 0;
inline constexpr uint16_t kFormatFlowSample = 1;
inline constexpr uint16_t kFormatCounterSample = 2;
inline constexpr uint16_t kFormatExpandedFlowSample = 3;
inline constexpr uint16_t kFormatExpandedCounterSample = 4;
inline constexpr uint16_t kFormatRawPacketHeader = 1;
inline constexpr uint16_t kFormatEthernetFrame = 2;
inline constexpr uint16_t kFormatIpv4 = 3;
inline constexpr uint16_t kFormatIpv6 = 4;
inline constexpr uint16_t kFormatGenericInterfaceCounters = 1;
inline constexpr uint16_t kFormatEthernetInterfaceCounters = 2;

enum class AddressFamily : uint32_t {
  ipv4 = 1,
  ipv6 = 2,
};

enum class SampleKind : uint8_t {
  flow,
  counter,
  expanded_flow,
  expanded_counter,
  unknown,
};

enum class ErrorCode : uint8_t {
  invalid_version,
  invalid_address_family,
  truncated_header,
  truncated_sample,
  record_overrun,
  sample_length_mismatch,
  record_length_mismatch,
  invalid_padding,
  limit_exceeded,
};

const char* to_string(ErrorCode code) noexcept;
const char* to_string(SampleKind kind) noexcept;

struct Tag {
  uint32_t enterprise = 0;
  uint16_t format = 0;
  uint32_t raw = 0;
};

Tag decode_tag(uint32_t raw) noexcept;
SampleKind sample_kind(const Tag& tag) noexcept;

struct SourceId {
  uint32_t type = 0;
  uint32_t index = 0;
  uint32_t raw = 0;
};

struct InputOutput {
  uint32_t format = 0;
  uint32_t value = 0;
  uint32_t raw = 0;
};

struct RawPacketHeader {
  uint32_t header_protocol = 0;
  uint32_t frame_length = 0;
  uint32_t stripped = 0;
  uint32_t header_length = 0;
  ByteView header;
};

struct EthernetFrameData {
  uint32_t length = 0;
  std::array<std::byte, 6> source_mac{};
  std::array<std::byte, 6> destination_mac{};
  uint32_t ether_type = 0;
};

struct Ipv4Data {
  uint32_t length = 0;
  uint32_t protocol = 0;
  uint32_t source_address = 0;
  uint32_t destination_address = 0;
  uint32_t source_port = 0;
  uint32_t destination_port = 0;
  uint32_t tcp_flags = 0;
  uint32_t tos = 0;
};

struct Ipv6Data {
  uint32_t length = 0;
  uint32_t protocol = 0;
  std::array<std::byte, 16> source_address{};
  std::array<std::byte, 16> destination_address{};
  uint32_t source_port = 0;
  uint32_t destination_port = 0;
  uint32_t tcp_flags = 0;
  uint32_t priority = 0;
};

struct GenericInterfaceCounters {
  uint32_t if_index = 0;
  uint32_t if_type = 0;
  uint64_t if_speed = 0;
  uint32_t if_direction = 0;
  uint32_t if_status = 0;
  uint64_t in_octets = 0;
  uint32_t in_unicast_packets = 0;
  uint32_t in_multicast_packets = 0;
  uint32_t in_broadcast_packets = 0;
  uint32_t in_discards = 0;
  uint32_t in_errors = 0;
  uint32_t in_unknown_protocols = 0;
  uint64_t out_octets = 0;
  uint32_t out_unicast_packets = 0;
  uint32_t out_multicast_packets = 0;
  uint32_t out_broadcast_packets = 0;
  uint32_t out_discards = 0;
  uint32_t out_errors = 0;
  uint32_t promiscuous_mode = 0;
};

struct EthernetInterfaceCounters {
  uint32_t alignment_errors = 0;
  uint32_t fcs_errors = 0;
  uint32_t single_collision_frames = 0;
  uint32_t multiple_collision_frames = 0;
  uint32_t sqe_test_errors = 0;
  uint32_t deferred_transmissions = 0;
  uint32_t late_collisions = 0;
  uint32_t excessive_collisions = 0;
  uint32_t internal_mac_transmit_errors = 0;
  uint32_t carrier_sense_errors = 0;
  uint32_t frame_too_longs = 0;
  uint32_t internal_mac_receive_errors = 0;
  uint32_t symbol_errors = 0;
};

struct UnknownRecord {
  ByteView data;
};

using RecordBody =
    std::variant<RawPacketHeader, EthernetFrameData, Ipv4Data, Ipv6Data,
                 GenericInterfaceCounters, EthernetInterfaceCounters,
                 UnknownRecord>;

struct Record {
  Tag tag;
  uint32_t declared_length = 0;
  RecordBody body;
};

struct FlowSample {
  uint32_t sequence_number = 0;
  SourceId source_id;
  uint32_t sampling_rate = 0;
  uint32_t sample_pool = 0;
  uint32_t drops = 0;
  InputOutput input;
  InputOutput output;
  uint32_t declared_record_count = 0;
  std::vector<Record> records;
};

struct CounterSample {
  uint32_t sequence_number = 0;
  SourceId source_id;
  uint32_t declared_record_count = 0;
  std::vector<Record> records;
};

struct ExpandedFlowSample {
  uint32_t sequence_number = 0;
  SourceId source_id;
  uint32_t sampling_rate = 0;
  uint32_t sample_pool = 0;
  uint32_t drops = 0;
  InputOutput input;
  InputOutput output;
  uint32_t declared_record_count = 0;
  std::vector<Record> records;
};

struct ExpandedCounterSample {
  uint32_t sequence_number = 0;
  SourceId source_id;
  uint32_t declared_record_count = 0;
  std::vector<Record> records;
};

struct UnknownSample {
  ByteView data;
};

using SampleBody =
    std::variant<FlowSample, CounterSample, ExpandedFlowSample,
                 ExpandedCounterSample, UnknownSample>;

struct Sample {
  Tag tag;
  uint32_t declared_length = 0;
  uint64_t body_offset = 0;
  SampleKind kind = SampleKind::unknown;
  SampleBody body;
};

struct AgentAddress {
  AddressFamily family = AddressFamily::ipv4;
  std::array<std::byte, 16> bytes{};

  std::size_t size() const noexcept {
    return family == AddressFamily::ipv4 ? 4 : 16;
  }
};

struct Datagram {
  uint64_t stream_offset = 0;
  uint32_t version = 0;
  AgentAddress agent_address;
  uint32_t sub_agent_id = 0;
  uint32_t sequence_number = 0;
  uint32_t uptime = 0;
  uint32_t declared_sample_count = 0;
  std::vector<Sample> samples;
};

struct DecodeError {
  ErrorCode code = ErrorCode::invalid_version;
  uint64_t offset = 0;
  uint64_t datagram_offset = 0;
  uint32_t sample_index = kNoIndex;
  uint32_t record_index = kNoIndex;
  std::string detail;
};

struct DecoderConfig {
  std::size_t max_datagram_bytes = 1U * 1024U * 1024U;
  uint32_t max_samples_per_datagram = 16384;
  uint32_t max_records_per_datagram = 16384;
  bool validate_padding = true;
};

struct DecoderStats {
  uint64_t bytes_received = 0;
  uint64_t bytes_consumed = 0;
  uint64_t bytes_discarded = 0;
  uint64_t datagrams = 0;
  uint64_t samples = 0;
  uint64_t records = 0;
  uint64_t errors = 0;
  uint64_t recoveries = 0;
};

struct FinishResult {
  bool empty_stream = false;
  bool truncated = false;
  bool clean = false;
  uint64_t datagrams = 0;
  uint64_t errors = 0;
};

class Decoder {
 public:
  using DatagramHandler = std::function<void(const Datagram&)>;
  using ErrorHandler = std::function<void(const DecodeError&)>;

  explicit Decoder(DecoderConfig config = {});
  ~Decoder();

  Decoder(Decoder&&) noexcept;
  Decoder& operator=(Decoder&&) noexcept;
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  void set_datagram_handler(DatagramHandler handler);
  void set_error_handler(ErrorHandler handler);

  void feed(ByteView bytes);
  FinishResult finish();
  void reset();

  const DecoderStats& stats() const noexcept;
  std::size_t buffered_bytes() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sflow
