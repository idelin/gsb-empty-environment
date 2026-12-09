#include "mcap_stream/mcap_stream.hpp"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace mcap_stream;

namespace {

void append_u16(std::vector<std::uint8_t>& output, std::uint16_t value) {
  output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
}

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    output.push_back(
        static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

void append_u64(std::vector<std::uint8_t>& output, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    output.push_back(
        static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

void append_string(std::vector<std::uint8_t>& output,
                   const std::string& value) {
  append_u32(output, static_cast<std::uint32_t>(value.size()));
  output.insert(output.end(), value.data(), value.data() + value.size());
}

void append_field_bytes(std::vector<std::uint8_t>& output,
                        const std::vector<std::uint8_t>& value) {
  append_u32(output, static_cast<std::uint32_t>(value.size()));
  output.insert(output.end(), value.begin(), value.end());
}

void write_record(std::ofstream& output, std::uint8_t opcode,
                  const std::vector<std::uint8_t>& body) {
  output.put(static_cast<char>(opcode));
  std::vector<std::uint8_t> length;
  append_u64(length, body.size());
  output.write(reinterpret_cast<const char*>(length.data()),
               static_cast<std::streamsize>(length.size()));
  output.write(reinterpret_cast<const char*>(body.data()),
               static_cast<std::streamsize>(body.size()));
}

void write_record(std::vector<std::uint8_t>& output, std::uint8_t opcode,
                  const std::vector<std::uint8_t>& body) {
  output.push_back(opcode);
  std::vector<std::uint8_t> length;
  append_u64(length, body.size());
  output.insert(output.end(), length.begin(), length.end());
  output.insert(output.end(), body.begin(), body.end());
}

std::vector<std::uint8_t> make_message_body(std::uint16_t channel_id,
                                            std::uint32_t sequence,
                                            std::uint64_t timestamp,
                                            const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> body;
  append_u16(body, channel_id);
  append_u32(body, sequence);
  append_u64(body, timestamp);
  append_u64(body, timestamp + 1);
  append_field_bytes(body, payload);
  return body;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: mcap_generate <output> [--mib N] "
                 "[--messages-per-chunk N] [--payload-size N]\n";
    return 2;
  }

  std::string path = argv[1];
  std::uint64_t target_mib = 256;
  std::uint32_t messages_per_chunk = 4096;
  std::uint32_t payload_size = 256;
  for (int i = 2; i + 1 < argc; i += 2) {
    const std::string option = argv[i];
    const std::string value = argv[i + 1];
    if (option == "--mib") {
      target_mib = std::strtoull(value.c_str(), nullptr, 10);
    } else if (option == "--messages-per-chunk") {
      messages_per_chunk =
          static_cast<std::uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else if (option == "--payload-size") {
      payload_size =
          static_cast<std::uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else {
      std::cerr << "unknown option " << option << '\n';
      return 2;
    }
  }
  if (target_mib == 0 || messages_per_chunk == 0 || payload_size == 0) {
    std::cerr << "sizes must be positive\n";
    return 2;
  }

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    std::cerr << "cannot create " << path << '\n';
    return 2;
  }

  const std::uint64_t target_bytes = target_mib * 1024ULL * 1024ULL;
  std::vector<std::uint8_t> payload(payload_size);
  for (std::uint32_t i = 0; i < payload_size; ++i) {
    payload[i] = static_cast<std::uint8_t>((i * 31U + 7U) & 0xFFU);
  }

  output.write(reinterpret_cast<const char*>(kMagic), kMagicSize);
  std::vector<std::uint8_t> header_body;
  append_string(header_body, "bench");
  append_string(header_body, "mcap-stream-bench");
  write_record(output, static_cast<std::uint8_t>(Opcode::Header), header_body);

  std::vector<std::uint8_t> schema_body;
  append_u16(schema_body, 1);
  append_string(schema_body, "sensor.payload");
  append_string(schema_body, "raw");
  append_field_bytes(schema_body, payload);
  write_record(output, static_cast<std::uint8_t>(Opcode::Schema), schema_body);

  std::vector<std::uint8_t> channel_body;
  append_u16(channel_body, 1);
  append_u16(channel_body, 1);
  append_string(channel_body, "/sensor/bench");
  append_string(channel_body, "raw");
  append_u32(channel_body, 0);
  write_record(output, static_cast<std::uint8_t>(Opcode::Channel),
               channel_body);

  std::uint64_t chunks = 0;
  std::uint64_t messages = 0;
  std::uint64_t timestamp = 1'000'000'000ULL;

  while (static_cast<std::uint64_t>(output.tellp()) < target_bytes) {
    std::vector<std::uint8_t> inner;
    inner.reserve(static_cast<std::size_t>(messages_per_chunk) * 320U);
    const std::uint64_t chunk_start = timestamp;
    for (std::uint32_t sequence = 0; sequence < messages_per_chunk;
         ++sequence) {
      std::vector<std::uint8_t> message_body = make_message_body(
          1, static_cast<std::uint32_t>(messages + sequence), timestamp,
          payload);
      write_record(inner, static_cast<std::uint8_t>(Opcode::Message),
                   message_body);
      timestamp += 1000;
    }
    const std::uint64_t chunk_end = timestamp - 1000;
    messages += messages_per_chunk;

    const std::uint32_t crc = crc32_ieee(inner);
    std::vector<std::uint8_t> chunk_body;
    append_u64(chunk_body, chunk_start);
    append_u64(chunk_body, chunk_end);
    append_u64(chunk_body, inner.size());
    append_u32(chunk_body, crc);
    append_u32(chunk_body, 0);
    append_u64(chunk_body, inner.size());
    chunk_body.insert(chunk_body.end(), inner.begin(), inner.end());
    write_record(output, static_cast<std::uint8_t>(Opcode::Chunk), chunk_body);
    ++chunks;
  }

  std::vector<std::uint8_t> data_end_body;
  append_u32(data_end_body, 0);
  write_record(output, static_cast<std::uint8_t>(Opcode::DataEnd),
               data_end_body);

  std::vector<std::uint8_t> footer_body;
  append_u64(footer_body, 0);
  append_u64(footer_body, 0);
  append_u32(footer_body, 0);
  write_record(output, static_cast<std::uint8_t>(Opcode::Footer),
               footer_body);
  output.write(reinterpret_cast<const char*>(kMagic), kMagicSize);
  const std::streamoff written_bytes = output.tellp();
  output.close();

  std::cout << "wrote " << path << " bytes="
            << static_cast<std::uint64_t>(written_bytes)
            << " chunks=" << chunks << " messages=" << messages << '\n';
  return 0;
}
