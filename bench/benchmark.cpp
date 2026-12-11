#include "sflow/decoder.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

namespace {

using Bytes = std::vector<std::byte>;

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

void pad4(Bytes& out) {
  while ((out.size() & 3U) != 0) {
    out.push_back(std::byte{0});
  }
}

Bytes make_record(uint32_t enterprise, uint16_t format, const Bytes& body) {
  Bytes out;
  put_u32(out, (enterprise << 12U) | format);
  put_u32(out, static_cast<uint32_t>(body.size()));
  append(out, body);
  pad4(out);
  return out;
}

Bytes make_sample(uint16_t format, const Bytes& body) {
  Bytes out;
  put_u32(out, format);
  put_u32(out, static_cast<uint32_t>(body.size()));
  append(out, body);
  pad4(out);
  return out;
}

Bytes representative_datagram(std::size_t datagram_index) {
  Bytes raw_body;
  put_u32(raw_body, 1);
  put_u32(raw_body, 1518);
  put_u32(raw_body, 4);
  put_u32(raw_body, 128);
  for (uint32_t i = 0; i < 128; ++i) {
    raw_body.push_back(byte(static_cast<uint8_t>(i * 37U)));
  }
  const Bytes raw = make_record(0, 1, raw_body);

  Bytes ethernet_body;
  put_u32(ethernet_body, 1518);
  for (uint32_t i = 0; i < 6; ++i) {
    ethernet_body.push_back(byte(static_cast<uint8_t>(i)));
  }
  ethernet_body.push_back(std::byte{0});
  ethernet_body.push_back(std::byte{0});
  for (uint32_t i = 6; i < 12; ++i) {
    ethernet_body.push_back(byte(static_cast<uint8_t>(i)));
  }
  ethernet_body.push_back(std::byte{0});
  ethernet_body.push_back(std::byte{0});
  put_u32(ethernet_body, 0x0800);
  const Bytes ethernet = make_record(0, 2, ethernet_body);

  Bytes private_body;
  for (uint32_t i = 0; i < 17; ++i) {
    private_body.push_back(byte(static_cast<uint8_t>(i + 1)));
  }
  const Bytes private_record = make_record(4242, 7, private_body);

  Bytes flow_body;
  put_u32(flow_body, static_cast<uint32_t>(datagram_index));
  put_u32(flow_body, 1);
  put_u32(flow_body, 1000);
  put_u32(flow_body, 1'000'000);
  put_u32(flow_body, 0);
  put_u32(flow_body, 3);
  put_u32(flow_body, 4);
  put_u32(flow_body, 3);
  append(flow_body, raw);
  append(flow_body, ethernet);
  append(flow_body, private_record);
  const Bytes flow = make_sample(1, flow_body);

  Bytes counters;
  put_u32(counters, 7);
  put_u32(counters, 6);
  put_u64(counters, 100'000'000'000ULL);
  put_u32(counters, 1);
  put_u32(counters, 3);
  put_u64(counters, 9'000'000'000ULL);
  for (uint32_t i = 0; i < 6; ++i) {
    put_u32(counters, i);
  }
  put_u64(counters, 8'000'000'000ULL);
  for (uint32_t i = 0; i < 6; ++i) {
    put_u32(counters, i);
  }
  Bytes counter_body;
  put_u32(counter_body, static_cast<uint32_t>(datagram_index));
  put_u32(counter_body, 1);
  put_u32(counter_body, 1);
  append(counter_body,
         make_record(0, 1, counters));
  const Bytes counter = make_sample(2, counter_body);

  Bytes datagram;
  put_u32(datagram, 5);
  put_u32(datagram, 1);
  datagram.push_back(byte(192));
  datagram.push_back(byte(0));
  datagram.push_back(byte(2));
  datagram.push_back(byte(1));
  put_u32(datagram, 99);
  put_u32(datagram, static_cast<uint32_t>(datagram_index));
  put_u32(datagram, static_cast<uint32_t>(datagram_index * 10U));
  put_u32(datagram, 2);
  append(datagram, flow);
  append(datagram, counter);
  return datagram;
}

}  // namespace

int main(int argc, char** argv) {
  bool assert_threshold = false;
  std::size_t repetitions = 2000;
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--assert") {
      assert_threshold = true;
    } else {
      repetitions = static_cast<std::size_t>(std::strtoull(argv[i], nullptr,
                                                           10));
    }
  }

  const Bytes datagram = representative_datagram(1);
  Bytes block;
  block.reserve(datagram.size() * 4096);
  for (std::size_t i = 0; i < 4096; ++i) {
    append(block, datagram);
  }

  uint64_t datagrams = 0;
  uint64_t records = 0;
  sflow::Decoder decoder;
  decoder.set_datagram_handler([&](const sflow::Datagram& value) {
    ++datagrams;
    for (const auto& sample : value.samples) {
      if (const auto* flow = std::get_if<sflow::FlowSample>(&sample.body)) {
        records += flow->records.size();
      } else if (const auto* counter =
                     std::get_if<sflow::CounterSample>(&sample.body)) {
        records += counter->records.size();
      }
    }
  });

  const auto start = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < repetitions; ++i) {
    decoder.feed(sflow::ByteView(block));
  }
  const auto finish = decoder.finish();
  const auto stop = std::chrono::steady_clock::now();

  const double seconds =
      std::chrono::duration<double>(stop - start).count();
  const double megabytes =
      static_cast<double>(decoder.stats().bytes_received) / (1024.0 * 1024.0);
  const double rate = megabytes / seconds;
  const double datagram_rate =
      static_cast<double>(datagrams) / seconds / 1'000'000.0;

  std::cout << std::fixed << std::setprecision(2)
            << "payload: " << megabytes << " MiB\n"
            << "elapsed: " << seconds << " s\n"
            << "throughput: " << rate << " MiB/s\n"
            << "datagrams: " << datagrams << " (" << datagram_rate
            << " M/s)\n"
            << "decoded records: " << records << '\n'
            << "buffered bytes: " << decoder.buffered_bytes() << '\n'
            << "errors: " << finish.errors << '\n';

  if (!finish.clean || finish.truncated) {
    std::cerr << "benchmark stream did not decode cleanly\n";
    return 1;
  }
  if (assert_threshold && rate < 400.0) {
    std::cerr << "throughput below required 400 MiB/s\n";
    return 2;
  }
  return 0;
}
