#include "sflow/decoder.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using sflow::ByteView;
using Bytes = std::vector<std::byte>;

int failures = 0;

void check(bool condition, const char* expression, const char* file,
           int line) {
  if (!condition) {
    ++failures;
    std::cerr << file << ':' << line << ": check failed: " << expression
              << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

std::byte byte(uint8_t value) {
  return static_cast<std::byte>(value);
}

void put_u32(Bytes& out, uint32_t value) {
  out.push_back(byte(static_cast<uint8_t>(value >> 24U)));
  out.push_back(byte(static_cast<uint8_t>(value >> 16U)));
  out.push_back(byte(static_cast<uint8_t>(value >> 8U)));
  out.push_back(byte(static_cast<uint8_t>(value)));
}

void put_u64(Bytes& out, uint64_t value) {
  put_u32(out, static_cast<uint32_t>(value >> 32U));
  put_u32(out, static_cast<uint32_t>(value));
}

void append(Bytes& out, const Bytes& bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void append(Bytes& out, std::initializer_list<uint8_t> values) {
  for (const uint8_t value : values) {
    out.push_back(byte(value));
  }
}

void pad4(Bytes& out) {
  while ((out.size() & 3U) != 0) {
    out.push_back(std::byte{0});
  }
}

uint32_t tag_value(uint32_t enterprise, uint16_t format) {
  return (enterprise << 12U) | format;
}

Bytes make_record(uint32_t enterprise, uint16_t format, const Bytes& body) {
  Bytes out;
  put_u32(out, tag_value(enterprise, format));
  put_u32(out, static_cast<uint32_t>(body.size()));
  append(out, body);
  pad4(out);
  return out;
}

Bytes make_sample(uint32_t enterprise, uint16_t format, const Bytes& body) {
  Bytes out;
  put_u32(out, tag_value(enterprise, format));
  put_u32(out, static_cast<uint32_t>(body.size()));
  append(out, body);
  pad4(out);
  return out;
}

void append_records(Bytes& target,
                    const std::vector<Bytes>& records) {
  for (const Bytes& record : records) {
    append(target, record);
  }
}

Bytes make_flow_body(uint32_t sequence, uint32_t source, uint32_t rate,
                     uint32_t pool, uint32_t drops, uint32_t input,
                     uint32_t output,
                     const std::vector<Bytes>& records) {
  Bytes body;
  put_u32(body, sequence);
  put_u32(body, source);
  put_u32(body, rate);
  put_u32(body, pool);
  put_u32(body, drops);
  put_u32(body, input);
  put_u32(body, output);
  put_u32(body, static_cast<uint32_t>(records.size()));
  append_records(body, records);
  return body;
}

Bytes make_expanded_flow_body(
    uint32_t sequence, uint32_t source_type, uint32_t source_index,
    uint32_t rate, uint32_t pool, uint32_t drops, uint32_t input_format,
    uint32_t input_value, uint32_t output_format, uint32_t output_value,
    const std::vector<Bytes>& records) {
  Bytes body;
  put_u32(body, sequence);
  put_u32(body, source_type);
  put_u32(body, source_index);
  put_u32(body, rate);
  put_u32(body, pool);
  put_u32(body, drops);
  put_u32(body, input_format);
  put_u32(body, input_value);
  put_u32(body, output_format);
  put_u32(body, output_value);
  put_u32(body, static_cast<uint32_t>(records.size()));
  append_records(body, records);
  return body;
}

Bytes make_counter_body(uint32_t sequence, uint32_t source,
                        const std::vector<Bytes>& records) {
  Bytes body;
  put_u32(body, sequence);
  put_u32(body, source);
  put_u32(body, static_cast<uint32_t>(records.size()));
  append_records(body, records);
  return body;
}

Bytes make_expanded_counter_body(uint32_t sequence, uint32_t source_type,
                                 uint32_t source_index,
                                 const std::vector<Bytes>& records) {
  Bytes body;
  put_u32(body, sequence);
  put_u32(body, source_type);
  put_u32(body, source_index);
  put_u32(body, static_cast<uint32_t>(records.size()));
  append_records(body, records);
  return body;
}

Bytes make_raw_header_record(uint32_t protocol, uint32_t frame_length,
                             uint32_t stripped, const Bytes& header) {
  Bytes body;
  put_u32(body, protocol);
  put_u32(body, frame_length);
  put_u32(body, stripped);
  put_u32(body, static_cast<uint32_t>(header.size()));
  append(body, header);
  return make_record(0, sflow::kFormatRawPacketHeader, body);
}

Bytes make_ethernet_record(uint32_t length,
                           const std::array<uint8_t, 6>& source,
                           const std::array<uint8_t, 6>& destination,
                           uint32_t ether_type) {
  Bytes body;
  put_u32(body, length);
  for (const uint8_t value : source) {
    body.push_back(byte(value));
  }
  body.push_back(std::byte{0});
  body.push_back(std::byte{0});
  for (const uint8_t value : destination) {
    body.push_back(byte(value));
  }
  body.push_back(std::byte{0});
  body.push_back(std::byte{0});
  put_u32(body, ether_type);
  return make_record(0, sflow::kFormatEthernetFrame, body);
}

Bytes make_ipv4_record() {
  Bytes body;
  put_u32(body, 1500);
  put_u32(body, 6);
  put_u32(body, 0x0a000001);
  put_u32(body, 0xc0a80102);
  put_u32(body, 443);
  put_u32(body, 50000);
  put_u32(body, 0x18);
  put_u32(body, 0x2e);
  return make_record(0, sflow::kFormatIpv4, body);
}

Bytes make_generic_counters() {
  Bytes body;
  put_u32(body, 17);
  put_u32(body, 6);
  put_u64(body, 10'000'000'000ULL);
  put_u32(body, 1);
  put_u32(body, 3);
  put_u64(body, 123'456'789ULL);
  put_u32(body, 1001);
  put_u32(body, 2);
  put_u32(body, 3);
  put_u32(body, 4);
  put_u32(body, 5);
  put_u32(body, 6);
  put_u64(body, 987'654'321ULL);
  put_u32(body, 2001);
  put_u32(body, 12);
  put_u32(body, 13);
  put_u32(body, 14);
  put_u32(body, 15);
  put_u32(body, 1);
  return make_record(0, sflow::kFormatGenericInterfaceCounters, body);
}

Bytes make_ethernet_counters() {
  Bytes body;
  for (uint32_t i = 0; i < 13; ++i) {
    put_u32(body, i + 1);
  }
  return make_record(0, sflow::kFormatEthernetInterfaceCounters, body);
}

Bytes make_datagram(bool ipv6, uint32_t sequence, uint32_t uptime,
                    const std::vector<Bytes>& samples) {
  Bytes out;
  put_u32(out, 5);
  put_u32(out, ipv6 ? 2 : 1);
  if (ipv6) {
    for (uint32_t i = 0; i < 16; ++i) {
      out.push_back(byte(static_cast<uint8_t>(0x20 + i)));
    }
  } else {
    append(out, {10, 20, 30, 40});
  }
  put_u32(out, 99);
  put_u32(out, sequence);
  put_u32(out, uptime);
  put_u32(out, static_cast<uint32_t>(samples.size()));
  for (const Bytes& sample : samples) {
    append(out, sample);
  }
  return out;
}

uint64_t fnv_byte(uint64_t hash, uint8_t value) {
  return (hash ^ value) * 1099511628211ULL;
}

uint64_t fnv_u32(uint64_t hash, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    hash = fnv_byte(hash, static_cast<uint8_t>(value >> shift));
  }
  return hash;
}

uint64_t fnv_u64(uint64_t hash, uint64_t value) {
  hash = fnv_u32(hash, static_cast<uint32_t>(value >> 32U));
  return fnv_u32(hash, static_cast<uint32_t>(value));
}

uint64_t fnv_bytes(uint64_t hash, ByteView bytes) {
  for (const std::byte value : bytes) {
    hash = fnv_byte(hash, std::to_integer<uint8_t>(value));
  }
  return hash;
}

void hash_record(uint64_t& hash, const sflow::Record& record);

void hash_sample(uint64_t& hash, const sflow::Sample& sample) {
  hash = fnv_u32(hash, sample.tag.raw);
  hash = fnv_u32(hash, sample.declared_length);
  hash = fnv_u64(hash, sample.body_offset);
  hash = fnv_byte(hash, static_cast<uint8_t>(sample.kind));
  if (const auto* flow = std::get_if<sflow::FlowSample>(&sample.body)) {
    hash = fnv_u32(hash, flow->sequence_number);
    hash = fnv_u32(hash, flow->source_id.raw);
    hash = fnv_u32(hash, flow->sampling_rate);
    hash = fnv_u32(hash, flow->sample_pool);
    hash = fnv_u32(hash, flow->drops);
    hash = fnv_u32(hash, flow->input.raw);
    hash = fnv_u32(hash, flow->output.raw);
    for (const auto& record : flow->records) {
      hash_record(hash, record);
    }
  } else if (const auto* counter =
                 std::get_if<sflow::CounterSample>(&sample.body)) {
    hash = fnv_u32(hash, counter->sequence_number);
    hash = fnv_u32(hash, counter->source_id.raw);
    for (const auto& record : counter->records) {
      hash_record(hash, record);
    }
  } else if (const auto* expanded =
                 std::get_if<sflow::ExpandedFlowSample>(&sample.body)) {
    hash = fnv_u32(hash, expanded->sequence_number);
    hash = fnv_u32(hash, expanded->source_id.type);
    hash = fnv_u32(hash, expanded->source_id.index);
    hash = fnv_u32(hash, expanded->sampling_rate);
    for (const auto& record : expanded->records) {
      hash_record(hash, record);
    }
  } else if (const auto* expanded =
                 std::get_if<sflow::ExpandedCounterSample>(&sample.body)) {
    hash = fnv_u32(hash, expanded->sequence_number);
    hash = fnv_u32(hash, expanded->source_id.type);
    hash = fnv_u32(hash, expanded->source_id.index);
    for (const auto& record : expanded->records) {
      hash_record(hash, record);
    }
  } else if (const auto* unknown =
                 std::get_if<sflow::UnknownSample>(&sample.body)) {
    hash = fnv_bytes(hash, unknown->data);
  }
}

void hash_record(uint64_t& hash, const sflow::Record& record) {
  hash = fnv_u32(hash, record.tag.raw);
  hash = fnv_u32(hash, record.declared_length);
  if (const auto* raw = std::get_if<sflow::RawPacketHeader>(&record.body)) {
    hash = fnv_u32(hash, raw->header_protocol);
    hash = fnv_u32(hash, raw->frame_length);
    hash = fnv_u32(hash, raw->stripped);
    hash = fnv_u32(hash, raw->header_length);
    hash = fnv_bytes(hash, raw->header);
  } else if (const auto* frame =
                 std::get_if<sflow::EthernetFrameData>(&record.body)) {
    hash = fnv_u32(hash, frame->length);
    hash = fnv_bytes(hash, frame->source_mac);
    hash = fnv_bytes(hash, frame->destination_mac);
    hash = fnv_u32(hash, frame->ether_type);
  } else if (const auto* ipv4 =
                 std::get_if<sflow::Ipv4Data>(&record.body)) {
    hash = fnv_u32(hash, ipv4->source_address);
    hash = fnv_u32(hash, ipv4->destination_address);
    hash = fnv_u32(hash, ipv4->source_port);
    hash = fnv_u32(hash, ipv4->destination_port);
  } else if (const auto* counters =
                 std::get_if<sflow::GenericInterfaceCounters>(
                     &record.body)) {
    hash = fnv_u32(hash, counters->if_index);
    hash = fnv_u64(hash, counters->if_speed);
    hash = fnv_u64(hash, counters->in_octets);
    hash = fnv_u64(hash, counters->out_octets);
  } else if (const auto* counters =
                 std::get_if<sflow::EthernetInterfaceCounters>(
                     &record.body)) {
    hash = fnv_u32(hash, counters->fcs_errors);
    hash = fnv_u32(hash, counters->symbol_errors);
  } else if (const auto* unknown =
                 std::get_if<sflow::UnknownRecord>(&record.body)) {
    hash = fnv_bytes(hash, unknown->data);
  }
}

struct ErrorKey {
  sflow::ErrorCode code;
  uint64_t offset;
  uint64_t datagram_offset;
  uint32_t sample_index;
  uint32_t record_index;

  bool operator==(const ErrorKey&) const = default;
};

struct Capture {
  std::vector<uint64_t> datagrams;
  std::vector<ErrorKey> errors;
  sflow::FinishResult finish;
  sflow::DecoderStats stats;

  bool operator==(const Capture& other) const {
    return datagrams == other.datagrams && errors == other.errors &&
           finish.empty_stream == other.finish.empty_stream &&
           finish.truncated == other.finish.truncated &&
           finish.clean == other.finish.clean &&
           finish.datagrams == other.finish.datagrams &&
           finish.errors == other.finish.errors &&
           stats.bytes_received == other.stats.bytes_received &&
           stats.bytes_consumed == other.stats.bytes_consumed &&
           stats.bytes_discarded == other.stats.bytes_discarded &&
           stats.datagrams == other.stats.datagrams &&
           stats.samples == other.stats.samples &&
           stats.records == other.stats.records &&
           stats.errors == other.stats.errors &&
           stats.recoveries == other.stats.recoveries;
  }
};

Capture decode(ByteView bytes, std::size_t chunk_size = 0,
               sflow::DecoderConfig config = {}) {
  Capture capture;
  sflow::Decoder decoder(config);
  decoder.set_datagram_handler([&](const sflow::Datagram& datagram) {
    uint64_t hash = 1469598103934665603ULL;
    hash = fnv_u64(hash, datagram.stream_offset);
    hash = fnv_u32(hash, datagram.version);
    hash = fnv_byte(hash,
                    static_cast<uint8_t>(datagram.agent_address.family));
    hash = fnv_bytes(hash, datagram.agent_address.bytes);
    hash = fnv_u32(hash, datagram.sub_agent_id);
    hash = fnv_u32(hash, datagram.sequence_number);
    hash = fnv_u32(hash, datagram.uptime);
    hash = fnv_u32(hash, datagram.declared_sample_count);
    for (const auto& sample : datagram.samples) {
      hash_sample(hash, sample);
    }
    capture.datagrams.push_back(hash);
  });
  decoder.set_error_handler([&](const sflow::DecodeError& error) {
    capture.errors.push_back(
        ErrorKey{error.code, error.offset, error.datagram_offset,
                 error.sample_index, error.record_index});
  });

  if (chunk_size == 0) {
    decoder.feed(bytes);
  } else {
    while (!bytes.empty()) {
      const std::size_t take = std::min(chunk_size, bytes.size());
      decoder.feed(bytes.first(take));
      bytes = bytes.subspan(take);
    }
  }
  capture.finish = decoder.finish();
  capture.stats = decoder.stats();
  return capture;
}

void test_empty_stream_and_zero_sample() {
  const Capture empty = decode(ByteView{});
  CHECK(empty.finish.empty_stream);
  CHECK(!empty.finish.truncated);
  CHECK(empty.finish.clean);
  CHECK(empty.finish.datagrams == 0);
  CHECK(empty.datagrams.empty());

  const Bytes packet = make_datagram(false, 42, 1000, {});
  bool called = false;
  sflow::Decoder decoder;
  decoder.set_datagram_handler([&](const sflow::Datagram& datagram) {
    called = true;
    CHECK(datagram.version == 5);
    CHECK(datagram.agent_address.family == sflow::AddressFamily::ipv4);
    CHECK(std::to_integer<uint8_t>(datagram.agent_address.bytes[0]) == 10);
    CHECK(std::to_integer<uint8_t>(datagram.agent_address.bytes[3]) == 40);
    CHECK(datagram.sub_agent_id == 99);
    CHECK(datagram.sequence_number == 42);
    CHECK(datagram.uptime == 1000);
    CHECK(datagram.declared_sample_count == 0);
    CHECK(datagram.samples.empty());
  });
  decoder.feed(ByteView(packet));
  const auto finish = decoder.finish();
  CHECK(called);
  CHECK(!finish.empty_stream);
  CHECK(!finish.truncated);
  CHECK(finish.clean);
  CHECK(finish.datagrams == 1);
}

void test_truncated_stream() {
  Bytes packet = make_datagram(false, 7, 8, {});
  packet.resize(packet.size() - 2);
  sflow::Decoder decoder;
  std::vector<sflow::DecodeError> errors;
  decoder.set_error_handler(
      [&](const sflow::DecodeError& error) { errors.push_back(error); });
  decoder.feed(ByteView(packet));
  const auto finish = decoder.finish();
  CHECK(!finish.empty_stream);
  CHECK(finish.truncated);
  CHECK(!finish.clean);
  CHECK(finish.errors == 1);
  CHECK(errors.size() == 1);
  if (!errors.empty()) {
    CHECK(errors[0].code == sflow::ErrorCode::truncated_header);
    CHECK(errors[0].offset == packet.size());
    CHECK(errors[0].datagram_offset == 0);
  }
}

void test_flow_sample_records() {
  Bytes packet_header;
  append(packet_header, {0x00, 0x11, 0x22, 0x33, 0x44, 0x55});
  append(packet_header, {0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb});
  append(packet_header, {0x08, 0x00});
  append(packet_header, {1, 2, 3, 4, 5, 6, 7});

  const Bytes raw =
      make_raw_header_record(1, 1518, 4, packet_header);
  const Bytes ethernet =
      make_ethernet_record(1518, {0, 1, 2, 3, 4, 5},
                           {6, 7, 8, 9, 10, 11}, 0x0800);
  const Bytes unknown =
      make_record(4242, 77, Bytes{byte(9), byte(8), byte(7),
                                  byte(6), byte(5), byte(4), byte(3)});
  const Bytes ipv4 = make_ipv4_record();
  const Bytes flow = make_sample(
      0, sflow::kFormatFlowSample,
      make_flow_body(123, (3U << 24U) | 17U, 1000, 50000, 2,
                     (1U << 24U) | 9U, (2U << 24U) | 10U,
                     {raw, ethernet, unknown, ipv4}));
  const Bytes packet = make_datagram(true, 55, 777, {flow});

  bool called = false;
  sflow::Decoder decoder;
  decoder.set_datagram_handler([&](const sflow::Datagram& datagram) {
    called = true;
    CHECK(datagram.agent_address.family == sflow::AddressFamily::ipv6);
    CHECK(datagram.samples.size() == 1);
    const auto* sample =
        std::get_if<sflow::FlowSample>(&datagram.samples[0].body);
    CHECK(sample != nullptr);
    if (sample == nullptr) {
      return;
    }
    CHECK(sample->sequence_number == 123);
    CHECK(sample->source_id.type == 3);
    CHECK(sample->source_id.index == 17);
    CHECK(sample->sampling_rate == 1000);
    CHECK(sample->sample_pool == 50000);
    CHECK(sample->drops == 2);
    CHECK(sample->input.format == 1);
    CHECK(sample->input.value == 9);
    CHECK(sample->output.format == 2);
    CHECK(sample->records.size() == 4);
    CHECK(sample->declared_record_count == 4);
    if (sample->records.size() != 4) {
      return;
    }
    const auto* raw_record =
        std::get_if<sflow::RawPacketHeader>(&sample->records[0].body);
    CHECK(raw_record != nullptr);
    if (raw_record != nullptr) {
      CHECK(raw_record->header_protocol == 1);
      CHECK(raw_record->frame_length == 1518);
      CHECK(raw_record->stripped == 4);
      CHECK(raw_record->header_length == packet_header.size());
      CHECK(raw_record->header.size() == packet_header.size());
      CHECK(std::equal(raw_record->header.begin(), raw_record->header.end(),
                       packet_header.begin()));
    }
    const auto* ethernet_record =
        std::get_if<sflow::EthernetFrameData>(
            &sample->records[1].body);
    CHECK(ethernet_record != nullptr);
    if (ethernet_record != nullptr) {
      CHECK(ethernet_record->length == 1518);
      CHECK(std::to_integer<uint8_t>(
                ethernet_record->source_mac[5]) == 5);
      CHECK(std::to_integer<uint8_t>(
                ethernet_record->destination_mac[5]) == 11);
      CHECK(ethernet_record->ether_type == 0x0800);
    }
    CHECK(sample->records[2].tag.enterprise == 4242);
    CHECK(sample->records[2].tag.format == 77);
    const auto* unknown_record =
        std::get_if<sflow::UnknownRecord>(&sample->records[2].body);
    CHECK(unknown_record != nullptr);
    if (unknown_record != nullptr) {
      CHECK(unknown_record->data.size() == 7);
      CHECK(std::to_integer<uint8_t>(unknown_record->data[0]) == 9);
    }
    const auto* ipv4_record =
        std::get_if<sflow::Ipv4Data>(&sample->records[3].body);
    CHECK(ipv4_record != nullptr);
    if (ipv4_record != nullptr) {
      CHECK(ipv4_record->protocol == 6);
      CHECK(ipv4_record->source_port == 443);
      CHECK(ipv4_record->destination_port == 50000);
    }
  });
  decoder.feed(ByteView(packet));
  const auto finish = decoder.finish();
  CHECK(called);
  CHECK(finish.clean);
  CHECK(decoder.stats().records == 4);
}

Bytes make_rich_packet() {
  const Bytes raw = make_raw_header_record(
      1, 64, 0, Bytes{byte(1), byte(2), byte(3), byte(4), byte(5)});
  const Bytes ethernet =
      make_ethernet_record(64, {1, 1, 1, 1, 1, 1},
                           {2, 2, 2, 2, 2, 2}, 0x86dd);
  const Bytes flow =
      make_sample(0, sflow::kFormatFlowSample,
                  make_flow_body(1, 1, 100, 200, 0, 1, 2, {raw}));
  const Bytes expanded_flow = make_sample(
      0, sflow::kFormatExpandedFlowSample,
      make_expanded_flow_body(2, 3, 4, 200, 400, 1, 5, 6, 7, 8,
                              {ethernet}));
  const Bytes counter = make_sample(
      0, sflow::kFormatCounterSample,
      make_counter_body(3, (2U << 24U) | 11U,
                        {make_generic_counters(),
                         make_ethernet_counters()}));
  const Bytes expanded_counter = make_sample(
      0, sflow::kFormatExpandedCounterSample,
      make_expanded_counter_body(4, 9, 10, {make_generic_counters()}));
  const Bytes private_sample =
      make_sample(777, 31, Bytes{byte(0xde), byte(0xad), byte(0xbe),
                                 byte(0xef), byte(1), byte(2), byte(3)});
  return make_datagram(false, 9, 10,
                       {flow, expanded_flow, counter, expanded_counter,
                        private_sample});
}

void test_expanded_and_counter_samples() {
  const Bytes packet = make_rich_packet();
  bool called = false;
  sflow::Decoder decoder;
  decoder.set_datagram_handler([&](const sflow::Datagram& datagram) {
    called = true;
    CHECK(datagram.samples.size() == 5);
    if (datagram.samples.size() != 5) {
      return;
    }
    CHECK(datagram.samples[0].kind == sflow::SampleKind::flow);
    CHECK(datagram.samples[1].kind == sflow::SampleKind::expanded_flow);
    CHECK(datagram.samples[2].kind == sflow::SampleKind::counter);
    CHECK(datagram.samples[3].kind ==
          sflow::SampleKind::expanded_counter);
    CHECK(datagram.samples[4].kind == sflow::SampleKind::unknown);

    const auto* expanded =
        std::get_if<sflow::ExpandedFlowSample>(&datagram.samples[1].body);
    CHECK(expanded != nullptr);
    if (expanded != nullptr) {
      CHECK(expanded->sequence_number == 2);
      CHECK(expanded->source_id.type == 3);
      CHECK(expanded->source_id.index == 4);
      CHECK(expanded->sampling_rate == 200);
      CHECK(expanded->input.format == 5);
      CHECK(expanded->input.value == 6);
      CHECK(expanded->output.format == 7);
      CHECK(expanded->output.value == 8);
      CHECK(expanded->records.size() == 1);
    }

    const auto* counter =
        std::get_if<sflow::CounterSample>(&datagram.samples[2].body);
    CHECK(counter != nullptr);
    if (counter != nullptr) {
      CHECK(counter->sequence_number == 3);
      CHECK(counter->source_id.type == 2);
      CHECK(counter->source_id.index == 11);
      CHECK(counter->records.size() == 2);
      if (counter->records.size() == 2) {
        const auto* generic =
            std::get_if<sflow::GenericInterfaceCounters>(
                &counter->records[0].body);
        CHECK(generic != nullptr);
        if (generic != nullptr) {
          CHECK(generic->if_index == 17);
          CHECK(generic->if_speed == 10'000'000'000ULL);
          CHECK(generic->in_octets == 123'456'789ULL);
          CHECK(generic->out_octets == 987'654'321ULL);
          CHECK(generic->promiscuous_mode == 1);
        }
        const auto* ethernet =
            std::get_if<sflow::EthernetInterfaceCounters>(
                &counter->records[1].body);
        CHECK(ethernet != nullptr);
        if (ethernet != nullptr) {
          CHECK(ethernet->alignment_errors == 1);
          CHECK(ethernet->fcs_errors == 2);
          CHECK(ethernet->symbol_errors == 13);
        }
      }
    }

    const auto* expanded_counter =
        std::get_if<sflow::ExpandedCounterSample>(
            &datagram.samples[3].body);
    CHECK(expanded_counter != nullptr);
    if (expanded_counter != nullptr) {
      CHECK(expanded_counter->sequence_number == 4);
      CHECK(expanded_counter->source_id.type == 9);
      CHECK(expanded_counter->source_id.index == 10);
      CHECK(expanded_counter->records.size() == 1);
    }

    const auto* unknown =
        std::get_if<sflow::UnknownSample>(&datagram.samples[4].body);
    CHECK(unknown != nullptr);
    if (unknown != nullptr) {
      CHECK(unknown->data.size() == 7);
      CHECK(std::to_integer<uint8_t>(unknown->data[0]) == 0xde);
    }
  });
  decoder.feed(ByteView(packet));
  const auto finish = decoder.finish();
  CHECK(called);
  CHECK(finish.clean);
  CHECK(decoder.stats().datagrams == 1);
  CHECK(decoder.stats().samples == 5);
  CHECK(decoder.stats().records == 5);
}

void test_fragment_equivalence() {
  const Bytes packet = make_rich_packet();
  const Capture whole = decode(ByteView(packet));
  CHECK(whole.finish.clean);
  for (const std::size_t chunk : {std::size_t{1}, std::size_t{2},
                                  std::size_t{3}, std::size_t{7},
                                  std::size_t{16}, std::size_t{64}}) {
    const Capture fragmented = decode(ByteView(packet), chunk);
    CHECK(fragmented == whole);
  }
}

void test_invalid_version_and_family_recovery() {
  Bytes invalid_version = make_datagram(false, 90, 0, {});
  invalid_version[3] = byte(4);
  const Bytes valid = make_datagram(false, 91, 0, {});
  Bytes stream;
  append(stream, invalid_version);
  append(stream, valid);

  const Capture capture = decode(ByteView(stream));
  CHECK(capture.errors.size() == 1);
  if (!capture.errors.empty()) {
    CHECK(capture.errors[0].code == sflow::ErrorCode::invalid_version);
    CHECK(capture.errors[0].offset == 0);
  }
  CHECK(capture.datagrams.size() == 1);
  CHECK(!capture.finish.truncated);
  CHECK(capture.stats.recoveries == 1);

  Bytes invalid_family = make_datagram(false, 92, 0, {});
  invalid_family[7] = byte(9);
  Bytes stream2;
  append(stream2, invalid_family);
  append(stream2, valid);
  const Capture capture2 = decode(ByteView(stream2), 3);
  CHECK(capture2.errors.size() == 1);
  if (!capture2.errors.empty()) {
    CHECK(capture2.errors[0].code ==
          sflow::ErrorCode::invalid_address_family);
    CHECK(capture2.errors[0].offset == 4);
  }
  CHECK(capture2.datagrams.size() == 1);
  CHECK(capture2.stats.recoveries == 1);
}

Bytes make_malformed_record_overrun_packet() {
  Bytes sample_body = make_flow_body(1, 1, 1, 1, 0, 1, 2, {});
  sample_body[28] = std::byte{0};
  sample_body[29] = std::byte{0};
  sample_body[30] = std::byte{0};
  sample_body[31] = byte(1);
  put_u32(sample_body, tag_value(0, sflow::kFormatEthernetFrame));
  put_u32(sample_body, 100);
  put_u32(sample_body, 42);
  return make_datagram(false, 1, 0,
                       {make_sample(0, sflow::kFormatFlowSample,
                                    sample_body)});
}

void test_record_overrun_recovery() {
  Bytes stream = make_malformed_record_overrun_packet();
  const std::size_t malformed_size = stream.size();
  append(stream, make_datagram(false, 2, 0, {}));

  const Capture capture = decode(ByteView(stream), 5);
  CHECK(capture.errors.size() == 1);
  if (!capture.errors.empty()) {
    CHECK(capture.errors[0].code == sflow::ErrorCode::record_overrun);
    CHECK(capture.errors[0].sample_index == 0);
    CHECK(capture.errors[0].record_index == 0);
    CHECK(capture.errors[0].offset == 28 + 8 + 32 + 4);
  }
  CHECK(capture.datagrams.size() == 1);
  CHECK(!capture.finish.truncated);
  CHECK(capture.stats.recoveries == 1);
  CHECK(malformed_size > 0);
}

void test_sample_length_mismatch() {
  Bytes sample_body = make_flow_body(1, 1, 1, 1, 0, 1, 2, {});
  sample_body[28] = std::byte{0};
  sample_body[29] = std::byte{0};
  sample_body[30] = std::byte{0};
  sample_body[31] = byte(2);
  Bytes stream =
      make_datagram(false, 1, 0,
                    {make_sample(0, sflow::kFormatFlowSample,
                                 sample_body)});
  append(stream, make_datagram(false, 2, 0, {}));

  const Capture capture = decode(ByteView(stream));
  CHECK(capture.errors.size() == 1);
  if (!capture.errors.empty()) {
    CHECK(capture.errors[0].code ==
          sflow::ErrorCode::sample_length_mismatch);
  }
  CHECK(capture.datagrams.size() == 1);
  CHECK(capture.stats.recoveries == 1);
}

void test_padding_diagnostic_recovery() {
  const Bytes valid = make_datagram(false, 2, 0, {});
  Bytes bad_sample = make_sample(555, 1, Bytes{byte(0xaa)});
  CHECK((bad_sample.size() & 3U) == 0);
  bad_sample[9] = byte(0x7f);
  Bytes stream = make_datagram(false, 1, 0, {bad_sample});
  append(stream, valid);

  const Capture capture = decode(ByteView(stream), 1);
  CHECK(capture.errors.size() == 1);
  if (!capture.errors.empty()) {
    CHECK(capture.errors[0].code == sflow::ErrorCode::invalid_padding);
    CHECK(capture.errors[0].offset == 28 + 8 + 1);
  }
  CHECK(capture.datagrams.size() == 1);
  CHECK(capture.stats.recoveries == 1);
}

void test_truncated_sample_after_valid_datagram() {
  const Bytes valid = make_datagram(false, 1, 0, {});
  Bytes partial = make_datagram(false, 2, 0, {});
  partial.resize(partial.size() - 1);
  Bytes stream;
  append(stream, valid);
  append(stream, partial);

  const Capture capture = decode(ByteView(stream), 9);
  CHECK(capture.datagrams.size() == 1);
  CHECK(capture.finish.truncated);
  CHECK(!capture.finish.clean);
  CHECK(capture.errors.size() == 1);
  if (!capture.errors.empty()) {
    CHECK(capture.errors[0].code == sflow::ErrorCode::truncated_header);
    CHECK(capture.errors[0].offset == stream.size());
  }
}

void test_truncated_sample_body() {
  const Bytes flow = make_sample(
      0, sflow::kFormatFlowSample,
      make_flow_body(1, 1, 1, 1, 1, 1, 1, {}));
  Bytes packet = make_datagram(false, 1, 1, {flow});
  packet.resize(packet.size() - 4);
  sflow::Decoder decoder;
  std::vector<sflow::DecodeError> errors;
  decoder.set_error_handler(
      [&](const sflow::DecodeError& error) { errors.push_back(error); });
  decoder.feed(ByteView(packet));
  const auto finish = decoder.finish();
  CHECK(finish.truncated);
  CHECK(finish.datagrams == 0);
  CHECK(errors.size() == 1);
  if (!errors.empty()) {
    CHECK(errors[0].code == sflow::ErrorCode::truncated_sample);
    CHECK(errors[0].offset == packet.size());
  }
}

void test_private_unknown_record_alignment() {
  const Bytes unknown =
      make_record(0xabcde, 0xfff,
                  Bytes{byte(1), byte(2), byte(3), byte(4),
                        byte(5)});
  const Bytes ethernet =
      make_ethernet_record(60, {1, 2, 3, 4, 5, 6},
                           {7, 8, 9, 10, 11, 12}, 0x0806);
  const Bytes flow = make_sample(
      0, sflow::kFormatFlowSample,
      make_flow_body(1, 1, 1, 1, 0, 1, 2, {unknown, ethernet}));
  const Bytes packet = make_datagram(false, 1, 0, {flow});
  const Capture whole = decode(ByteView(packet));
  const Capture fragmented = decode(ByteView(packet), 1);
  CHECK(whole == fragmented);
  CHECK(whole.finish.clean);
}

void test_malformed_fragment_equivalence() {
  Bytes stream;
  Bytes invalid_version = make_datagram(false, 90, 0, {});
  invalid_version[3] = byte(4);
  append(stream, invalid_version);
  append(stream, make_datagram(false, 91, 0, {}));
  append(stream, make_malformed_record_overrun_packet());
  append(stream, make_datagram(false, 92, 0, {}));
  append(stream, make_datagram(false, 93, 0, {}));

  const Capture whole = decode(ByteView(stream));
  CHECK(whole.errors.size() == 2);
  CHECK(whole.datagrams.size() == 3);
  for (const std::size_t chunk :
       {std::size_t{1}, std::size_t{2}, std::size_t{3},
        std::size_t{5}, std::size_t{17}, std::size_t{64}}) {
    const Capture fragmented = decode(ByteView(stream), chunk);
    CHECK(fragmented == whole);
  }
}

void test_random_input_invariants() {
  std::mt19937 generator(0x5f10c0deU);
  for (int stream_index = 0; stream_index < 256; ++stream_index) {
    const std::size_t size = generator() % 2048U;
    Bytes input(size);
    for (std::byte& value : input) {
      value = byte(static_cast<uint8_t>(generator()));
    }

    sflow::Decoder decoder;
    std::size_t cursor = 0;
    while (cursor < input.size()) {
      const std::size_t take =
          std::min<std::size_t>(1 + generator() % 31U, input.size() - cursor);
      decoder.feed(ByteView(input).subspan(cursor, take));
      cursor += take;
    }
    const auto finish = decoder.finish();
    const auto& stats = decoder.stats();
    CHECK(decoder.buffered_bytes() == 0);
    CHECK(stats.bytes_received == input.size());
    CHECK(stats.bytes_consumed + stats.bytes_discarded ==
          stats.bytes_received);
    CHECK(finish.datagrams == stats.datagrams);
    CHECK(finish.errors == stats.errors);
  }
}

}  // namespace

int main() {
  test_empty_stream_and_zero_sample();
  test_truncated_stream();
  test_flow_sample_records();
  test_expanded_and_counter_samples();
  test_fragment_equivalence();
  test_invalid_version_and_family_recovery();
  test_record_overrun_recovery();
  test_sample_length_mismatch();
  test_padding_diagnostic_recovery();
  test_truncated_sample_after_valid_datagram();
  test_truncated_sample_body();
  test_private_unknown_record_alignment();
  test_malformed_fragment_equivalence();
  test_random_input_invariants();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all decoder tests passed\n";
  return 0;
}
