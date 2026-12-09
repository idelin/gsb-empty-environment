#include "mcap_fixture.hpp"

#include "mcap_stream/mcap_stream.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace mcap_stream;
using namespace mcap_test;

namespace {

class NullHandler final : public EventHandler {};

struct Outcome {
  bool ok = false;
  ErrorKind kind = ErrorKind::Ok;
  std::uint64_t offset = 0;
  std::uint8_t opcode = 0;
  std::uint8_t inner_opcode = 0;
};

Outcome run_mode(const std::vector<std::uint8_t>& data, int mode,
                 std::uint64_t seed) {
  NullHandler handler;
  Parser parser(handler);
  Status status = Status::success();

  if (mode == 0) {
    status = parser.feed(data);
  } else if (mode == 1) {
    for (std::size_t i = 0; i < data.size() && status.ok(); ++i) {
      status = parser.feed(data.data() + i, 1);
    }
  } else {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<std::size_t> chunk_size(1, 64);
    std::size_t offset = 0;
    while (offset < data.size() && status.ok()) {
      std::size_t size = std::min(chunk_size(rng), data.size() - offset);
      status = parser.feed(data.data() + offset, size);
      offset += size;
    }
  }

  if (status.ok()) {
    status = parser.finish();
  }
  if (status.ok()) {
    return Outcome{true};
  }
  const ErrorDetail& error = status.error();
  return Outcome{false, error.kind, error.offset, error.opcode,
                 error.inner_opcode};
}

bool same_outcome(const Outcome& left, const Outcome& right) {
  if (left.ok != right.ok) {
    return false;
  }
  if (left.ok) {
    return true;
  }
  return left.kind == right.kind && left.offset == right.offset &&
         left.opcode == right.opcode &&
         left.inner_opcode == right.inner_opcode;
}

void mutate(std::vector<std::uint8_t>& data, std::mt19937_64& rng) {
  const int operations = 1 + static_cast<int>(rng() % 5);
  for (int operation = 0; operation < operations; ++operation) {
    if (data.empty()) {
      data.push_back(static_cast<std::uint8_t>(rng() & 0xFFU));
      continue;
    }
    const std::size_t position = static_cast<std::size_t>(rng() % data.size());
    switch (rng() % 6) {
      case 0:
        data[position] ^=
            static_cast<std::uint8_t>(1U << (rng() % 8));
        break;
      case 1:
        data[position] = static_cast<std::uint8_t>(rng() & 0xFFU);
        break;
      case 2:
        data.insert(data.begin() + static_cast<std::ptrdiff_t>(position),
                     static_cast<std::uint8_t>(rng() & 0xFFU));
        break;
      case 3:
        if (data.size() > 1) {
          data.erase(data.begin() + static_cast<std::ptrdiff_t>(position));
        }
        break;
      case 4:
        data.resize(static_cast<std::size_t>(rng() % (data.size() + 1)));
        break;
      default: {
        const std::size_t second =
            static_cast<std::size_t>(rng() % data.size());
        data[position] = data[second];
        break;
      }
    }
  }
}

bool check_data(const std::vector<std::uint8_t>& data, std::uint64_t seed,
                std::uint64_t iteration) {
  const Outcome whole = run_mode(data, 0, seed);
  const Outcome bytewise = run_mode(data, 1, seed ^ 0x9E3779B97F4A7C15ULL);
  const Outcome random_chunks = run_mode(data, 2, seed ^ 0xD1B54A32D192ED03ULL);
  if (!same_outcome(whole, bytewise) || !same_outcome(whole, random_chunks)) {
    std::cerr << "Chunking outcome mismatch at iteration " << iteration
              << " size=" << data.size() << '\n';
    std::cerr << "whole: kind=" << error_kind_name(whole.kind)
              << " offset=" << whole.offset
              << " opcode=" << static_cast<int>(whole.opcode)
              << " inner=" << static_cast<int>(whole.inner_opcode) << '\n';
    std::cerr << "byte:  kind=" << error_kind_name(bytewise.kind)
              << " offset=" << bytewise.offset
              << " opcode=" << static_cast<int>(bytewise.opcode)
              << " inner=" << static_cast<int>(bytewise.inner_opcode) << '\n';
    std::cerr << "chunk: kind=" << error_kind_name(random_chunks.kind)
              << " offset=" << random_chunks.offset
              << " opcode=" << static_cast<int>(random_chunks.opcode)
              << " inner=" << static_cast<int>(random_chunks.inner_opcode)
              << '\n';
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t iterations = 20'000;
  std::uint64_t seed = 0xF00D123456789ABCULL;
  if (argc > 1) {
    iterations = static_cast<std::uint64_t>(std::strtoull(argv[1], nullptr, 10));
  }
  if (argc > 2) {
    seed = static_cast<std::uint64_t>(std::strtoull(argv[2], nullptr, 10));
  }

  const ComplexFixture complex = make_complex_fixture();
  ByteWriter crc_inner;
  append_record(crc_inner, static_cast<std::uint8_t>(Opcode::Schema),
                schema_body(7, "fuzz/schema", "protobuf", "schema"));
  append_record(crc_inner, static_cast<std::uint8_t>(Opcode::Channel),
                channel_body(7, 7, "/fuzz/topic", "bytes"));
  append_record(crc_inner, static_cast<std::uint8_t>(Opcode::Message),
                message_body(7, 1, 42, 43, "fuzz-message"));
  const ChunkFixture chunk = make_chunk_with_records(crc_inner);
  const std::vector<std::uint8_t> magic_only(kMagic, kMagic + kMagicSize);
  const std::vector<std::vector<std::uint8_t>> bases = {
      complex.bytes, chunk.file, magic_only};

  std::mt19937_64 rng(seed);
  for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
    std::vector<std::uint8_t> data =
        bases[static_cast<std::size_t>(rng() % bases.size())];
    mutate(data, rng);
    if (!check_data(data, seed + iteration, iteration)) {
      return 2;
    }
  }

  std::uint64_t bit_flips = 0;
  for (const auto& base : bases) {
    for (std::size_t position = 0; position < base.size(); ++position) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<std::uint8_t> mutated = base;
        mutated[position] =
            static_cast<std::uint8_t>(mutated[position] ^ (1U << bit));
        if (!check_data(mutated, seed + bit_flips, bit_flips)) {
          std::cerr << "bit-flip position=" << position << " bit=" << bit
                    << '\n';
          return 3;
        }
        ++bit_flips;
      }
    }
  }

  std::cout << "fuzz check passed: " << iterations << " mutations and "
            << bit_flips << " single-bit flips\n";
  return 0;
}
