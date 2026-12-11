#include "sflow/decoder.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace sflow {
namespace {

constexpr uint32_t kVersion5 = 5;
constexpr std::size_t kIpv4HeaderSize = 28;
constexpr std::size_t kIpv6HeaderSize = 40;
constexpr std::size_t kMaxHeaderSize = kIpv6HeaderSize;
constexpr std::size_t kFlowSampleSize = 32;
constexpr std::size_t kCounterSampleSize = 12;
constexpr std::size_t kExpandedFlowSampleSize = 44;
constexpr std::size_t kExpandedCounterSampleSize = 16;
constexpr std::size_t kRecordHeaderSize = 8;
constexpr std::size_t kReadChunk = 256U * 1024U;

uint8_t byte_value(std::byte b) noexcept {
  return std::to_integer<uint8_t>(b);
}

uint32_t read_u32(ByteView data, std::size_t offset) noexcept {
  return (uint32_t{byte_value(data[offset])} << 24U) |
         (uint32_t{byte_value(data[offset + 1])} << 16U) |
         (uint32_t{byte_value(data[offset + 2])} << 8U) |
         uint32_t{byte_value(data[offset + 3])};
}

uint64_t read_u64(ByteView data, std::size_t offset) noexcept {
  return (uint64_t{read_u32(data, offset)} << 32U) |
         uint64_t{read_u32(data, offset + 4)};
}

uint64_t align4(uint64_t value) noexcept {
  return (value + 3U) & ~uint64_t{3};
}

SourceId decode_source_id(uint32_t raw) noexcept {
  return SourceId{raw >> 24U, raw & 0x00ffffffU, raw};
}

InputOutput decode_input_output(uint32_t raw) noexcept {
  return InputOutput{raw >> 24U, raw & 0x00ffffffU, raw};
}

bool matches_prefix(ByteView data, std::size_t offset,
                    const std::array<uint8_t, 4>& expected,
                    std::size_t count) noexcept {
  if (offset + count > data.size() || count > expected.size()) {
    return false;
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (byte_value(data[offset + i]) != expected[i]) {
      return false;
    }
  }
  return true;
}

enum class NeedPhase : uint8_t {
  header,
  sample,
};

struct Failure {
  ErrorCode code = ErrorCode::invalid_version;
  std::size_t offset = 0;
  std::size_t minimum_size = 0;
  NeedPhase phase = NeedPhase::header;
  uint32_t sample_index = kNoIndex;
  uint32_t record_index = kNoIndex;
  std::string detail;
};

enum class ParseStatus : uint8_t {
  complete,
  need_more,
  error,
};

struct ParseAttempt {
  ParseStatus status = ParseStatus::error;
  std::size_t consumed = 0;
  Failure failure;
};

ParseAttempt make_need(std::size_t minimum_size, std::size_t first_missing,
                       NeedPhase phase, uint32_t sample_index,
                       uint32_t record_index, std::string detail) {
  ParseAttempt result;
  result.status = ParseStatus::need_more;
  result.failure.minimum_size = minimum_size;
  result.failure.offset = first_missing;
  result.failure.phase = phase;
  result.failure.sample_index = sample_index;
  result.failure.record_index = record_index;
  result.failure.detail = std::move(detail);
  return result;
}

ParseAttempt make_error(ErrorCode code, std::size_t offset,
                        uint32_t sample_index, uint32_t record_index,
                        std::string detail) {
  ParseAttempt result;
  result.status = ParseStatus::error;
  result.failure.code = code;
  result.failure.offset = offset;
  result.failure.sample_index = sample_index;
  result.failure.record_index = record_index;
  result.failure.detail = std::move(detail);
  return result;
}

enum class RecordDomain : uint8_t {
  flow,
  counter,
};

struct ParseState {
  ByteView data;
  const DecoderConfig& config;
  Datagram& datagram;
  Failure failure;
  bool failed = false;
  uint32_t total_records = 0;

  bool fail(ErrorCode code, std::size_t offset, uint32_t sample_index,
            uint32_t record_index, std::string detail) {
    if (!failed) {
      failure.code = code;
      failure.offset = offset;
      failure.sample_index = sample_index;
      failure.record_index = record_index;
      failure.detail = std::move(detail);
      failed = true;
    }
    return false;
  }

  bool check_padding(std::size_t data_end, std::size_t padded_end,
                     uint32_t sample_index, uint32_t record_index,
                     const char* detail) {
    if (!config.validate_padding || padded_end <= data_end) {
      return true;
    }
    for (std::size_t i = data_end; i < padded_end; ++i) {
      if (data[i] != std::byte{0}) {
        return fail(ErrorCode::invalid_padding, i, sample_index,
                    record_index, detail);
      }
    }
    return true;
  }
};

struct CandidateScan {
  bool found = false;
  std::size_t offset = 0;
  std::size_t partial = std::numeric_limits<std::size_t>::max();
};

CandidateScan find_candidate(ByteView data, std::size_t start) noexcept {
  static constexpr std::array<uint8_t, 4> version{0, 0, 0, 5};
  static constexpr std::array<uint8_t, 4> af_ipv4{0, 0, 0, 1};
  static constexpr std::array<uint8_t, 4> af_ipv6{0, 0, 0, 2};

  CandidateScan result;
  for (std::size_t i = start; i < data.size(); ++i) {
    const std::size_t remaining = data.size() - i;
    if (remaining < version.size()) {
      if (result.partial == std::numeric_limits<std::size_t>::max() &&
          matches_prefix(data, i, version, remaining)) {
        result.partial = i;
      }
      continue;
    }
    if (read_u32(data, i) != kVersion5) {
      continue;
    }
    if (remaining < 8) {
      const std::size_t address_bytes = remaining - 4;
      if (result.partial == std::numeric_limits<std::size_t>::max() &&
          (matches_prefix(data, i + 4, af_ipv4, address_bytes) ||
           matches_prefix(data, i + 4, af_ipv6, address_bytes))) {
        result.partial = i;
      }
      continue;
    }

    const uint32_t address_family = read_u32(data, i + 4);
    if (address_family != 1 && address_family != 2) {
      continue;
    }
    const std::size_t header_size =
        address_family == 1 ? kIpv4HeaderSize : kIpv6HeaderSize;
    if (remaining < header_size) {
      if (result.partial == std::numeric_limits<std::size_t>::max()) {
        result.partial = i;
      }
      continue;
    }
    result.found = true;
    result.offset = i;
    return result;
  }
  return result;
}

std::size_t version_prefix_keep(ByteView data) noexcept {
  static constexpr std::array<uint8_t, 4> version{0, 0, 0, 5};
  const std::size_t limit = std::min<std::size_t>(3, data.size());
  for (std::size_t count = limit; count > 0; --count) {
    if (matches_prefix(data, data.size() - count, version, count)) {
      return count;
    }
  }
  return 0;
}

bool parse_record(ParseState& state, const Tag& tag, ByteView body,
                  std::size_t content_offset, std::size_t length_field_offset,
                  uint32_t sample_index, uint32_t record_index,
                  RecordDomain domain, Record& output) {
  output.tag = tag;
  output.declared_length =
      static_cast<uint32_t>(std::min<std::size_t>(
          body.size(), std::numeric_limits<uint32_t>::max()));

  if (tag.enterprise == kEnterpriseStandard && domain == RecordDomain::flow) {
    switch (tag.format) {
      case kFormatRawPacketHeader: {
        if (body.size() < 16) {
          return state.fail(ErrorCode::record_length_mismatch,
                            length_field_offset, sample_index, record_index,
                            "raw packet header record is shorter than 16 bytes");
        }
        RawPacketHeader header;
        header.header_protocol = read_u32(body, 0);
        header.frame_length = read_u32(body, 4);
        header.stripped = read_u32(body, 8);
        header.header_length = read_u32(body, 12);
        const uint64_t minimum =
            16U + uint64_t{header.header_length};
        const uint64_t padded = align4(minimum);
        const uint64_t actual = body.size();
        if (actual < minimum || actual > padded) {
          return state.fail(
              ErrorCode::record_length_mismatch, length_field_offset,
              sample_index, record_index,
              "raw packet header length does not match declared record length");
        }
        if (actual == padded && padded != minimum) {
          for (std::size_t i = static_cast<std::size_t>(minimum);
               i < body.size(); ++i) {
            if (state.config.validate_padding &&
                body[i] != std::byte{0}) {
              return state.fail(ErrorCode::invalid_padding,
                                content_offset + i, sample_index,
                                record_index,
                                "non-zero padding inside raw packet header "
                                "record");
            }
          }
        }
        header.header =
            body.subspan(16, static_cast<std::size_t>(header.header_length));
        output.body = header;
        return true;
      }
      case kFormatEthernetFrame: {
        if (body.size() != 20 && body.size() != 24) {
          return state.fail(ErrorCode::record_length_mismatch,
                            length_field_offset, sample_index, record_index,
                            "ethernet frame record must be 24 bytes (padded "
                            "MAC fields) or 20 bytes (compact MAC fields)");
        }
        EthernetFrameData frame;
        frame.length = read_u32(body, 0);
        std::memcpy(frame.source_mac.data(), body.data() + 4, 6);
        const std::size_t destination_offset =
            body.size() == 24 ? 12 : 10;
        const std::size_t type_offset = body.size() == 24 ? 20 : 16;
        if (body.size() == 24 && state.config.validate_padding) {
          for (const std::size_t padding_offset :
               {std::size_t{10}, std::size_t{11}, std::size_t{18},
                std::size_t{19}}) {
            if (body[padding_offset] != std::byte{0}) {
              return state.fail(
                  ErrorCode::invalid_padding,
                  content_offset + padding_offset, sample_index,
                  record_index,
                  "non-zero padding inside ethernet MAC fields");
            }
          }
        }
        std::memcpy(frame.destination_mac.data(),
                    body.data() + destination_offset, 6);
        frame.ether_type = read_u32(body, type_offset);
        output.body = frame;
        return true;
      }
      case kFormatIpv4: {
        if (body.size() != 32) {
          return state.fail(ErrorCode::record_length_mismatch,
                            length_field_offset, sample_index, record_index,
                            "IPv4 record must be exactly 32 bytes");
        }
        Ipv4Data ipv4;
        ipv4.length = read_u32(body, 0);
        ipv4.protocol = read_u32(body, 4);
        ipv4.source_address = read_u32(body, 8);
        ipv4.destination_address = read_u32(body, 12);
        ipv4.source_port = read_u32(body, 16);
        ipv4.destination_port = read_u32(body, 20);
        ipv4.tcp_flags = read_u32(body, 24);
        ipv4.tos = read_u32(body, 28);
        output.body = ipv4;
        return true;
      }
      case kFormatIpv6: {
        if (body.size() != 56) {
          return state.fail(ErrorCode::record_length_mismatch,
                            length_field_offset, sample_index, record_index,
                            "IPv6 record must be exactly 56 bytes");
        }
        Ipv6Data ipv6;
        ipv6.length = read_u32(body, 0);
        ipv6.protocol = read_u32(body, 4);
        std::memcpy(ipv6.source_address.data(), body.data() + 8, 16);
        std::memcpy(ipv6.destination_address.data(), body.data() + 24, 16);
        ipv6.source_port = read_u32(body, 40);
        ipv6.destination_port = read_u32(body, 44);
        ipv6.tcp_flags = read_u32(body, 48);
        ipv6.priority = read_u32(body, 52);
        output.body = ipv6;
        return true;
      }
      default:
        output.body = UnknownRecord{body};
        return true;
    }
  }

  if (tag.enterprise == kEnterpriseStandard &&
      domain == RecordDomain::counter) {
    switch (tag.format) {
      case kFormatGenericInterfaceCounters: {
        if (body.size() != 88) {
          return state.fail(
              ErrorCode::record_length_mismatch, length_field_offset,
              sample_index, record_index,
              "generic interface counters record must be exactly 88 bytes");
        }
        GenericInterfaceCounters counters;
        counters.if_index = read_u32(body, 0);
        counters.if_type = read_u32(body, 4);
        counters.if_speed = read_u64(body, 8);
        counters.if_direction = read_u32(body, 16);
        counters.if_status = read_u32(body, 20);
        counters.in_octets = read_u64(body, 24);
        counters.in_unicast_packets = read_u32(body, 32);
        counters.in_multicast_packets = read_u32(body, 36);
        counters.in_broadcast_packets = read_u32(body, 40);
        counters.in_discards = read_u32(body, 44);
        counters.in_errors = read_u32(body, 48);
        counters.in_unknown_protocols = read_u32(body, 52);
        counters.out_octets = read_u64(body, 56);
        counters.out_unicast_packets = read_u32(body, 64);
        counters.out_multicast_packets = read_u32(body, 68);
        counters.out_broadcast_packets = read_u32(body, 72);
        counters.out_discards = read_u32(body, 76);
        counters.out_errors = read_u32(body, 80);
        counters.promiscuous_mode = read_u32(body, 84);
        output.body = counters;
        return true;
      }
      case kFormatEthernetInterfaceCounters: {
        if (body.size() != 52) {
          return state.fail(
              ErrorCode::record_length_mismatch, length_field_offset,
              sample_index, record_index,
              "ethernet interface counters record must be exactly 52 bytes");
        }
        EthernetInterfaceCounters counters;
        counters.alignment_errors = read_u32(body, 0);
        counters.fcs_errors = read_u32(body, 4);
        counters.single_collision_frames = read_u32(body, 8);
        counters.multiple_collision_frames = read_u32(body, 12);
        counters.sqe_test_errors = read_u32(body, 16);
        counters.deferred_transmissions = read_u32(body, 20);
        counters.late_collisions = read_u32(body, 24);
        counters.excessive_collisions = read_u32(body, 28);
        counters.internal_mac_transmit_errors = read_u32(body, 32);
        counters.carrier_sense_errors = read_u32(body, 36);
        counters.frame_too_longs = read_u32(body, 40);
        counters.internal_mac_receive_errors = read_u32(body, 44);
        counters.symbol_errors = read_u32(body, 48);
        output.body = counters;
        return true;
      }
      default:
        output.body = UnknownRecord{body};
        return true;
    }
  }

  output.body = UnknownRecord{body};
  return true;
}

bool parse_records(ParseState& state, std::size_t& position,
                   std::size_t sample_end, uint32_t declared_count,
                   uint32_t sample_index, RecordDomain domain,
                   std::vector<Record>& records) {
  records.clear();
  if (declared_count > state.config.max_records_per_datagram) {
    return state.fail(ErrorCode::limit_exceeded, position, sample_index,
                      kNoIndex, "record count exceeds configured limit");
  }

  for (uint32_t record_index = 0; record_index < declared_count;
       ++record_index) {
    if (state.total_records >= state.config.max_records_per_datagram) {
      return state.fail(ErrorCode::limit_exceeded, position, sample_index,
                        record_index,
                        "total record count exceeds configured limit");
    }
    if (position > sample_end ||
        sample_end - position < kRecordHeaderSize) {
      return state.fail(ErrorCode::sample_length_mismatch, sample_end,
                        sample_index, record_index,
                        "sample ends before all declared records are present");
    }

    const std::size_t record_start = position;
    const std::size_t length_offset = record_start + 4;
    const uint32_t raw_tag = read_u32(state.data, record_start);
    const uint32_t declared_length =
        read_u32(state.data, length_offset);
    const uint64_t body_end = uint64_t{record_start} + kRecordHeaderSize +
                              uint64_t{declared_length};
    const uint64_t padded_end = align4(body_end);
    if (body_end > sample_end || padded_end > sample_end) {
      return state.fail(ErrorCode::record_overrun, length_offset,
                        sample_index, record_index,
                        "record extends beyond its containing sample");
    }

    const Tag tag = decode_tag(raw_tag);
    const ByteView body = state.data.subspan(
        record_start + kRecordHeaderSize, declared_length);
    Record record;
    if (!parse_record(state, tag, body, record_start + kRecordHeaderSize,
                      length_offset, sample_index, record_index, domain,
                      record)) {
      return false;
    }
    if (!state.check_padding(static_cast<std::size_t>(body_end),
                             static_cast<std::size_t>(padded_end),
                             sample_index, record_index,
                             "non-zero record padding")) {
      return false;
    }

    records.push_back(std::move(record));
    ++state.total_records;
    position = static_cast<std::size_t>(padded_end);
  }

  if (position != sample_end) {
    return state.fail(
        ErrorCode::sample_length_mismatch, position, sample_index, kNoIndex,
        "declared sample length does not match its records");
  }
  return true;
}

bool parse_flow_sample(ParseState& state, ByteView body,
                       std::size_t body_offset, uint32_t sample_index,
                       bool expanded, Sample& sample) {
  const std::size_t fixed_size =
      expanded ? kExpandedFlowSampleSize : kFlowSampleSize;
  if (body.size() < fixed_size) {
    state.fail(ErrorCode::sample_length_mismatch, body_offset + body.size(),
               sample_index, kNoIndex, "flow sample body is too short");
    return false;
  }

  FlowSample flow;
  flow.sequence_number = read_u32(body, 0);
  if (!expanded) {
    flow.source_id = decode_source_id(read_u32(body, 4));
    flow.sampling_rate = read_u32(body, 8);
    flow.sample_pool = read_u32(body, 12);
    flow.drops = read_u32(body, 16);
    flow.input = decode_input_output(read_u32(body, 20));
    flow.output = decode_input_output(read_u32(body, 24));
    flow.declared_record_count = read_u32(body, 28);
  } else {
    const uint32_t source_type = read_u32(body, 4);
    const uint32_t source_index = read_u32(body, 8);
    flow.source_id =
        SourceId{source_type, source_index,
                 (source_type << 24U) | (source_index & 0x00ffffffU)};
    flow.sampling_rate = read_u32(body, 12);
    flow.sample_pool = read_u32(body, 16);
    flow.drops = read_u32(body, 20);
    const uint32_t input_format = read_u32(body, 24);
    const uint32_t input_value = read_u32(body, 28);
    const uint32_t output_format = read_u32(body, 32);
    const uint32_t output_value = read_u32(body, 36);
    flow.input = InputOutput{
        input_format, input_value,
        (input_format << 24U) | (input_value & 0x00ffffffU)};
    flow.output = InputOutput{
        output_format, output_value,
        (output_format << 24U) | (output_value & 0x00ffffffU)};
    flow.declared_record_count = read_u32(body, 40);
  }

  std::size_t absolute_position = body_offset + fixed_size;
  const std::size_t absolute_end = body_offset + body.size();
  if (!parse_records(state, absolute_position, absolute_end,
                     flow.declared_record_count, sample_index,
                     RecordDomain::flow, flow.records)) {
    return false;
  }

  if (expanded) {
    ExpandedFlowSample expanded_flow;
    expanded_flow.sequence_number = flow.sequence_number;
    expanded_flow.source_id = flow.source_id;
    expanded_flow.sampling_rate = flow.sampling_rate;
    expanded_flow.sample_pool = flow.sample_pool;
    expanded_flow.drops = flow.drops;
    expanded_flow.input = flow.input;
    expanded_flow.output = flow.output;
    expanded_flow.declared_record_count = flow.declared_record_count;
    expanded_flow.records = std::move(flow.records);
    sample.body = std::move(expanded_flow);
  } else {
    sample.body = std::move(flow);
  }
  return true;
}

bool parse_counter_sample(ParseState& state, ByteView body,
                          std::size_t body_offset, uint32_t sample_index,
                          bool expanded, Sample& sample) {
  const std::size_t fixed_size =
      expanded ? kExpandedCounterSampleSize : kCounterSampleSize;
  if (body.size() < fixed_size) {
    state.fail(ErrorCode::sample_length_mismatch, body_offset + body.size(),
               sample_index, kNoIndex, "counter sample body is too short");
    return false;
  }

  CounterSample counter;
  counter.sequence_number = read_u32(body, 0);
  if (!expanded) {
    counter.source_id = decode_source_id(read_u32(body, 4));
    counter.declared_record_count = read_u32(body, 8);
  } else {
    const uint32_t source_type = read_u32(body, 4);
    const uint32_t source_index = read_u32(body, 8);
    counter.source_id =
        SourceId{source_type, source_index,
                 (source_type << 24U) | (source_index & 0x00ffffffU)};
    counter.declared_record_count = read_u32(body, 12);
  }

  std::size_t absolute_position = body_offset + fixed_size;
  const std::size_t absolute_end = body_offset + body.size();
  if (!parse_records(state, absolute_position, absolute_end,
                     counter.declared_record_count, sample_index,
                     RecordDomain::counter, counter.records)) {
    return false;
  }

  if (expanded) {
    ExpandedCounterSample expanded_counter;
    expanded_counter.sequence_number = counter.sequence_number;
    expanded_counter.source_id = counter.source_id;
    expanded_counter.declared_record_count =
        counter.declared_record_count;
    expanded_counter.records = std::move(counter.records);
    sample.body = std::move(expanded_counter);
  } else {
    sample.body = std::move(counter);
  }
  return true;
}

bool parse_sample(ParseState& state, std::size_t sample_header_offset,
                  const Tag& tag, uint32_t declared_length,
                  uint32_t sample_index, Sample& sample) {
  const std::size_t body_offset = sample_header_offset + 8;
  const ByteView body = state.data.subspan(body_offset, declared_length);
  sample.tag = tag;
  sample.declared_length = declared_length;
  sample.body_offset = state.datagram.stream_offset + body_offset;
  sample.kind = sample_kind(tag);

  switch (sample.kind) {
    case SampleKind::flow:
      return parse_flow_sample(state, body, body_offset, sample_index, false,
                               sample);
    case SampleKind::counter:
      return parse_counter_sample(state, body, body_offset, sample_index,
                                  false, sample);
    case SampleKind::expanded_flow:
      return parse_flow_sample(state, body, body_offset, sample_index, true,
                               sample);
    case SampleKind::expanded_counter:
      return parse_counter_sample(state, body, body_offset, sample_index,
                                  true, sample);
    case SampleKind::unknown:
      sample.body = UnknownSample{body};
      return true;
  }
  return false;
}

ParseAttempt parse_datagram(ByteView data, const DecoderConfig& config,
                            uint64_t stream_offset, Datagram& output) {
  output = Datagram{};
  output.stream_offset = stream_offset;

  if (data.size() < 4) {
    return make_need(4, data.size(), NeedPhase::header, kNoIndex, kNoIndex,
                     "truncated version field");
  }
  const uint32_t version = read_u32(data, 0);
  if (version != kVersion5) {
    return make_error(ErrorCode::invalid_version, 0, kNoIndex, kNoIndex,
                      "sFlow version must be 5");
  }
  if (data.size() < 8) {
    return make_need(8, data.size(), NeedPhase::header, kNoIndex, kNoIndex,
                     "truncated address family field");
  }
  const uint32_t address_family = read_u32(data, 4);
  if (address_family != 1 && address_family != 2) {
    return make_error(ErrorCode::invalid_address_family, 4, kNoIndex,
                      kNoIndex,
                      "address family must be 1 (IPv4) or 2 (IPv6)");
  }

  const std::size_t header_size =
      address_family == 1 ? kIpv4HeaderSize : kIpv6HeaderSize;
  if (header_size > config.max_datagram_bytes) {
    return make_error(ErrorCode::limit_exceeded, 0, kNoIndex, kNoIndex,
                      "datagram header exceeds configured datagram limit");
  }
  if (data.size() < header_size) {
    return make_need(header_size, data.size(), NeedPhase::header, kNoIndex,
                     kNoIndex, "truncated datagram header");
  }

  output.version = version;
  output.agent_address.family =
      address_family == 1 ? AddressFamily::ipv4 : AddressFamily::ipv6;
  const std::size_t address_size = address_family == 1 ? 4 : 16;
  std::memcpy(output.agent_address.bytes.data(), data.data() + 8,
              address_size);
  std::size_t cursor = 8 + address_size;
  output.sub_agent_id = read_u32(data, cursor);
  cursor += 4;
  output.sequence_number = read_u32(data, cursor);
  cursor += 4;
  output.uptime = read_u32(data, cursor);
  cursor += 4;
  const std::size_t sample_count_offset = cursor;
  output.declared_sample_count = read_u32(data, cursor);
  cursor += 4;

  if (output.declared_sample_count >
      config.max_samples_per_datagram) {
    return make_error(ErrorCode::limit_exceeded, sample_count_offset,
                      kNoIndex, kNoIndex,
                      "sample count exceeds configured limit");
  }

  ParseState state{data, config, output, Failure{}, false, 0};
  output.samples.reserve(output.declared_sample_count);
  for (uint32_t sample_index = 0;
       sample_index < output.declared_sample_count; ++sample_index) {
    if (cursor > data.size() || data.size() - cursor < 8) {
      return make_need(cursor + 8, data.size(), NeedPhase::sample,
                       sample_index, kNoIndex, "truncated sample header");
    }
    const std::size_t sample_header_offset = cursor;
    const uint32_t raw_tag = read_u32(data, cursor);
    const uint32_t declared_length = read_u32(data, cursor + 4);
    const uint64_t body_end =
        uint64_t{cursor} + 8U + uint64_t{declared_length};
    const uint64_t sample_end = align4(body_end);
    if (sample_end > config.max_datagram_bytes) {
      return make_error(ErrorCode::limit_exceeded, cursor + 4,
                        sample_index, kNoIndex,
                        "sample extends beyond configured datagram limit");
    }
    if (sample_end > data.size()) {
      return make_need(static_cast<std::size_t>(sample_end), data.size(),
                       NeedPhase::sample, sample_index, kNoIndex,
                       "truncated sample body");
    }

    Sample sample;
    const Tag tag = decode_tag(raw_tag);
    if (!parse_sample(state, sample_header_offset, tag, declared_length,
                      sample_index, sample)) {
      return make_error(state.failure.code, state.failure.offset,
                        state.failure.sample_index,
                        state.failure.record_index,
                        std::move(state.failure.detail));
    }
    if (!state.check_padding(static_cast<std::size_t>(body_end),
                             static_cast<std::size_t>(sample_end),
                             sample_index, kNoIndex,
                             "non-zero sample padding")) {
      return make_error(state.failure.code, state.failure.offset,
                        state.failure.sample_index,
                        state.failure.record_index,
                        std::move(state.failure.detail));
    }

    output.samples.push_back(std::move(sample));
    cursor = static_cast<std::size_t>(sample_end);
  }

  ParseAttempt result;
  result.status = ParseStatus::complete;
  result.consumed = cursor;
  return result;
}

std::size_t count_records(const Datagram& datagram) noexcept {
  std::size_t count = 0;
  for (const Sample& sample : datagram.samples) {
    if (const auto* flow = std::get_if<FlowSample>(&sample.body)) {
      count += flow->records.size();
    } else if (const auto* counter =
                   std::get_if<CounterSample>(&sample.body)) {
      count += counter->records.size();
    } else if (const auto* expanded =
                   std::get_if<ExpandedFlowSample>(&sample.body)) {
      count += expanded->records.size();
    } else if (const auto* expanded_counter =
                   std::get_if<ExpandedCounterSample>(&sample.body)) {
      count += expanded_counter->records.size();
    }
  }
  return count;
}

}  // namespace

const char* to_string(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::invalid_version:
      return "invalid_version";
    case ErrorCode::invalid_address_family:
      return "invalid_address_family";
    case ErrorCode::truncated_header:
      return "truncated_header";
    case ErrorCode::truncated_sample:
      return "truncated_sample";
    case ErrorCode::record_overrun:
      return "record_overrun";
    case ErrorCode::sample_length_mismatch:
      return "sample_length_mismatch";
    case ErrorCode::record_length_mismatch:
      return "record_length_mismatch";
    case ErrorCode::invalid_padding:
      return "invalid_padding";
    case ErrorCode::limit_exceeded:
      return "limit_exceeded";
  }
  return "unknown";
}

const char* to_string(SampleKind kind) noexcept {
  switch (kind) {
    case SampleKind::flow:
      return "flow";
    case SampleKind::counter:
      return "counter";
    case SampleKind::expanded_flow:
      return "expanded_flow";
    case SampleKind::expanded_counter:
      return "expanded_counter";
    case SampleKind::unknown:
      return "unknown";
  }
  return "unknown";
}

Tag decode_tag(uint32_t raw) noexcept {
  return Tag{raw >> 12U, static_cast<uint16_t>(raw & 0x00000fffU), raw};
}

SampleKind sample_kind(const Tag& tag) noexcept {
  if (tag.enterprise != kEnterpriseStandard) {
    return SampleKind::unknown;
  }
  switch (tag.format) {
    case kFormatFlowSample:
      return SampleKind::flow;
    case kFormatCounterSample:
      return SampleKind::counter;
    case kFormatExpandedFlowSample:
      return SampleKind::expanded_flow;
    case kFormatExpandedCounterSample:
      return SampleKind::expanded_counter;
    default:
      return SampleKind::unknown;
  }
}

struct Decoder::Impl {
  explicit Impl(DecoderConfig config) : config(config) {
    if (config.max_datagram_bytes < kMaxHeaderSize) {
      throw std::invalid_argument(
          "max_datagram_bytes must be at least 40");
    }
    max_buffer = config.max_datagram_bytes + 64;
    buffer.reserve(64U * 1024U);
  }

  DecoderConfig config;
  DatagramHandler datagram_handler;
  ErrorHandler error_handler;
  std::vector<std::byte> buffer;
  std::size_t position = 0;
  std::size_t needed = 0;
  std::size_t max_buffer = 0;
  uint64_t stream_offset = 0;
  uint64_t bytes_received = 0;
  DecoderStats stats;
  bool resyncing = false;
  bool finished = false;
  bool truncated = false;
  FinishResult finish_result;

  ByteView pending() const noexcept {
    return ByteView(buffer).subspan(position);
  }

  std::size_t pending_size() const noexcept {
    return buffer.size() - position;
  }

  void compact() {
    if (position == 0) {
      return;
    }
    if (position == buffer.size()) {
      buffer.clear();
      position = 0;
      return;
    }
    if (position >= 256U * 1024U && position * 2 >= buffer.size()) {
      buffer.erase(buffer.begin(), buffer.begin() +
                                       static_cast<std::ptrdiff_t>(position));
      position = 0;
    }
  }

  void discard_prefix(std::size_t count) {
    count = std::min(count, pending_size());
    stats.bytes_discarded += count;
    stream_offset += count;
    position += count;
    compact();
  }

  void report(ErrorCode code, std::size_t relative_offset,
              uint32_t sample_index, uint32_t record_index,
              std::string detail) {
    ++stats.errors;
    if (!error_handler) {
      return;
    }
    DecodeError error;
    error.code = code;
    error.offset = stream_offset + relative_offset;
    error.datagram_offset = stream_offset;
    error.sample_index = sample_index;
    error.record_index = record_index;
    error.detail = std::move(detail);
    error_handler(error);
  }

  CandidateScan find_usable_candidate(ByteView view,
                                      std::size_t search_from) {
    CandidateScan result;
    std::size_t search = search_from;
    for (;;) {
      const CandidateScan candidate =
          find_candidate(view, search);
      if (candidate.partial != std::numeric_limits<std::size_t>::max() &&
          result.partial == std::numeric_limits<std::size_t>::max()) {
        result.partial = candidate.partial;
      }
      if (!candidate.found) {
        return result;
      }

      Datagram scratch;
      const ParseAttempt validation =
          parse_datagram(view.subspan(candidate.offset), config, 0, scratch);
      if (validation.status != ParseStatus::error) {
        return candidate;
      }
      search = candidate.offset + 1;
    }
  }

  bool begin_resync(ByteView view, bool final, std::size_t search_from) {
    const CandidateScan candidate =
        find_usable_candidate(view, search_from);
    if (candidate.found) {
      if (candidate.offset != 0) {
        discard_prefix(candidate.offset);
      }
      resyncing = false;
      needed = 0;
      ++stats.recoveries;
      return true;
    }

    std::size_t keep = 0;
    if (!final) {
      if (candidate.partial != std::numeric_limits<std::size_t>::max()) {
        keep = view.size() - candidate.partial;
      } else {
        keep = version_prefix_keep(view);
      }
    } else if (candidate.partial !=
               std::numeric_limits<std::size_t>::max()) {
      truncated = true;
    }
    if (keep < view.size()) {
      discard_prefix(view.size() - keep);
    }
    resyncing = true;
    needed = 0;
    return false;
  }

  void handle_resync(bool final) {
    const ByteView view = pending();
    if (view.empty()) {
      resyncing = false;
      needed = 0;
      return;
    }
    const CandidateScan candidate = find_usable_candidate(view, 0);
    if (candidate.found) {
      if (candidate.offset != 0) {
        discard_prefix(candidate.offset);
      }
      resyncing = false;
      needed = 0;
      ++stats.recoveries;
      return;
    }

    std::size_t keep = 0;
    if (!final) {
      if (candidate.partial != std::numeric_limits<std::size_t>::max()) {
        keep = view.size() - candidate.partial;
      } else {
        keep = version_prefix_keep(view);
      }
    } else if (candidate.partial !=
               std::numeric_limits<std::size_t>::max()) {
      truncated = true;
    }
    if (keep < view.size()) {
      discard_prefix(view.size() - keep);
    }
  }

  void emit(Datagram& datagram) {
    ++stats.datagrams;
    stats.samples += datagram.samples.size();
    stats.records += count_records(datagram);
    if (datagram_handler) {
      datagram_handler(datagram);
    }
  }

  void force_limit_resync(bool final) {
    const ByteView view = pending();
    report(ErrorCode::limit_exceeded, std::min<std::size_t>(view.size(),
                                                             config.max_datagram_bytes),
           kNoIndex, kNoIndex,
           "buffered datagram exceeds configured limit");
    if (!begin_resync(view, final, 1)) {
      return;
    }
  }

  void pump(bool final) {
    for (;;) {
      if (pending_size() == 0) {
        needed = 0;
        resyncing = false;
        return;
      }

      if (resyncing) {
        handle_resync(final);
        if (resyncing) {
          return;
        }
        continue;
      }

      if (!final && needed != 0 && pending_size() < needed) {
        return;
      }

      const ByteView view = pending();
      Datagram datagram;
      ParseAttempt attempt =
          parse_datagram(view, config, stream_offset, datagram);

      if (attempt.status == ParseStatus::complete) {
        emit(datagram);
        stats.bytes_consumed += attempt.consumed;
        stream_offset += attempt.consumed;
        position += attempt.consumed;
        needed = 0;
        compact();
        continue;
      }

      if (attempt.status == ParseStatus::need_more) {
        if (!final) {
          if (attempt.failure.minimum_size > config.max_datagram_bytes) {
            report(ErrorCode::limit_exceeded, attempt.failure.offset,
                   attempt.failure.sample_index,
                   attempt.failure.record_index,
                   "declared datagram length exceeds configured limit");
            if (begin_resync(view, false, 1)) {
              continue;
            }
          } else {
            needed = attempt.failure.minimum_size;
          }
          return;
        }

        const ErrorCode code =
            attempt.failure.phase == NeedPhase::header
                ? ErrorCode::truncated_header
                : ErrorCode::truncated_sample;
        report(code, attempt.failure.offset, attempt.failure.sample_index,
               attempt.failure.record_index,
               "stream ended before the declared datagram was complete");
        truncated = true;
        if (begin_resync(view, true, 1)) {
          continue;
        }
        return;
      }

      report(attempt.failure.code, attempt.failure.offset,
             attempt.failure.sample_index, attempt.failure.record_index,
             std::move(attempt.failure.detail));
      if (begin_resync(view, final, 1)) {
        continue;
      }
      return;
    }
  }

  void feed(ByteView input) {
    if (finished) {
      throw std::logic_error("Decoder::feed called after finish()");
    }
    if (input.empty()) {
      return;
    }
    bytes_received += input.size();
    stats.bytes_received += input.size();

    while (!input.empty()) {
      compact();
      if (position == buffer.size() && !buffer.empty()) {
        buffer.clear();
        position = 0;
      }

      const std::size_t room = max_buffer - pending_size();
      if (room == 0) {
        force_limit_resync(false);
        if (pending_size() == max_buffer && room == 0) {
          discard_prefix(1);
          resyncing = true;
        }
        continue;
      }

      const std::size_t take =
          std::min({input.size(), room, kReadChunk});
      buffer.insert(buffer.end(), input.begin(),
                    input.begin() + static_cast<std::ptrdiff_t>(take));
      input = input.subspan(take);
      pump(false);
    }
  }

  FinishResult finish() {
    if (finished) {
      return finish_result;
    }
    pump(true);
    finished = true;
    if (pending_size() != 0) {
      if (resyncing) {
        truncated = true;
      }
      discard_prefix(pending_size());
    }
    finish_result.empty_stream =
        bytes_received == 0 && stats.datagrams == 0;
    finish_result.truncated = truncated;
    finish_result.clean = !truncated && stats.errors == 0;
    finish_result.datagrams = stats.datagrams;
    finish_result.errors = stats.errors;
    return finish_result;
  }

  void reset() {
    buffer.clear();
    position = 0;
    needed = 0;
    stream_offset = 0;
    bytes_received = 0;
    stats = DecoderStats{};
    resyncing = false;
    finished = false;
    truncated = false;
    finish_result = FinishResult{};
  }
};

Decoder::Decoder(DecoderConfig config)
    : impl_(std::make_unique<Impl>(config)) {}

Decoder::~Decoder() = default;

Decoder::Decoder(Decoder&&) noexcept = default;

Decoder& Decoder::operator=(Decoder&&) noexcept = default;

void Decoder::set_datagram_handler(DatagramHandler handler) {
  impl_->datagram_handler = std::move(handler);
}

void Decoder::set_error_handler(ErrorHandler handler) {
  impl_->error_handler = std::move(handler);
}

void Decoder::feed(ByteView bytes) {
  impl_->feed(bytes);
}

FinishResult Decoder::finish() {
  return impl_->finish();
}

void Decoder::reset() {
  impl_->reset();
}

const DecoderStats& Decoder::stats() const noexcept {
  return impl_->stats;
}

std::size_t Decoder::buffered_bytes() const noexcept {
  return impl_->pending_size();
}

}  // namespace sflow
