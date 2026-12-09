#include "arrow_ipc/stream_parser.hpp"
#include "arrow_fixture_writer.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace gsb::arrow_ipc::test {

namespace {

class Rng {
public:
  explicit Rng(std::uint64_t seed) : state_(seed == 0 ? 0x123456789abcdef0ULL : seed) {}

  std::uint64_t next() noexcept {
    std::uint64_t x = state_;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state_ = x;
    return x;
  }

  std::uint32_t below(std::uint32_t bound) noexcept {
    if (bound == 0) return 0;
    return static_cast<std::uint32_t>(next() % bound);
  }

  std::uint8_t byte() noexcept { return static_cast<std::uint8_t>(next() & 0xffU); }

  std::string random_string(std::size_t max_length) {
    static const char alphabet[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_ ";
    const std::size_t length = static_cast<std::size_t>(below(static_cast<std::uint32_t>(max_length + 1)));
    std::string result;
    result.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
      result.push_back(alphabet[below(sizeof(alphabet) - 1)]);
    }
    return result;
  }

  std::vector<std::uint8_t> random_bytes(std::size_t count) {
    std::vector<std::uint8_t> result(count);
    for (std::uint8_t& value : result) value = byte();
    return result;
  }

private:
  std::uint64_t state_;
};

std::vector<std::uint8_t> fixed_width_buffer(Rng& rng, int width,
                                             std::int64_t rows) {
  return rng.random_bytes(static_cast<std::size_t>(rows) *
                          static_cast<std::size_t>(width));
}

struct StringParts {
  std::vector<std::uint8_t> offsets;
  std::vector<std::uint8_t> values;
};

StringParts encode_strings_local(const std::vector<std::string>& values) {
  StringParts result;
  std::uint32_t offset = 0;
  auto append_offset = [&](std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      result.offsets.push_back(
          static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  };
  append_offset(0);
  for (const std::string& value : values) {
    result.values.insert(result.values.end(), value.data(),
                         value.data() + value.size());
    offset += static_cast<std::uint32_t>(value.size());
    append_offset(offset);
  }
  return result;
}

StringParts string_parts(Rng& rng, std::int64_t rows) {
  std::vector<std::string> values;
  values.reserve(static_cast<std::size_t>(rows));
  for (std::int64_t i = 0; i < rows; ++i) {
    values.push_back(rng.random_string(10));
  }
  return encode_strings_local(values);
}

std::vector<std::uint8_t> int32_indices(Rng& rng, std::int64_t rows,
                                        std::int64_t dictionary_size) {
  std::vector<std::uint8_t> result;
  result.reserve(static_cast<std::size_t>(rows) * 4);
  for (std::int64_t i = 0; i < rows; ++i) {
    const std::uint32_t value =
        static_cast<std::uint32_t>(rng.below(static_cast<std::uint32_t>(
            std::max<std::int64_t>(1, dictionary_size))));
    for (int byte_index = 0; byte_index < 4; ++byte_index) {
      result.push_back(
          static_cast<std::uint8_t>((value >> (8 * byte_index)) & 0xffU));
    }
  }
  return result;
}

struct GeneratedStream {
  std::vector<std::uint8_t> bytes;
  std::size_t schema_fields = 0;
  std::size_t record_batches = 0;
  std::size_t dictionary_messages = 0;
};

GeneratedStream generate_valid_stream(Rng& rng) {
  ArrowStreamWriter writer;
  const std::size_t field_count = 1 + rng.below(4);
  std::vector<FieldSpec> schema;
  std::unordered_map<std::int64_t, std::int64_t> dictionary_sizes;
  std::int64_t next_dictionary_id = 100;

  for (std::size_t i = 0; i < field_count; ++i) {
    FieldSpec field;
    field.name = "f" + std::to_string(i);
    field.nullable = rng.below(2) == 0;
    const ArrowType types[] = {
        ArrowType::Int8,   ArrowType::UInt8,  ArrowType::Int16,
        ArrowType::UInt16, ArrowType::Int32, ArrowType::UInt32,
        ArrowType::Int64,  ArrowType::UInt64, ArrowType::Float32,
        ArrowType::Float64, ArrowType::Bool, ArrowType::Utf8};
    field.type = types[rng.below(sizeof(types) / sizeof(types[0]))];
    if (field.type == ArrowType::Utf8 && rng.below(3) == 0) {
      field.dictionary_id = next_dictionary_id++;
      field.dictionary_index_bits = 32;
      field.dictionary_index_signed = true;
      dictionary_sizes[*field.dictionary_id] = 0;
    }
    schema.push_back(std::move(field));
  }

  writer.write_schema(schema);

  std::size_t dictionary_messages = 0;
  for (const FieldSpec& field : schema) {
    if (!field.dictionary_id.has_value()) continue;
    const std::int64_t count = 1 + rng.below(10);
    const StringParts dictionary = string_parts(rng, count);
    BatchSpec batch;
    batch.row_count = count;
    batch.nodes = {{count, 0}};
    batch.buffers = {{}, dictionary.offsets, dictionary.values};
    writer.write_dictionary_batch(*field.dictionary_id, false, batch);
    dictionary_sizes[*field.dictionary_id] = count;
    ++dictionary_messages;
  }

  const std::size_t batch_count = 1 + rng.below(6);
  for (std::size_t batch_index = 0; batch_index < batch_count; ++batch_index) {
    for (const FieldSpec& field : schema) {
      if (!field.dictionary_id.has_value()) continue;
      const std::int64_t id = *field.dictionary_id;
      const int action = rng.below(10);
      if (action < 3) {
        const std::int64_t added = static_cast<std::int64_t>(rng.below(5));
        const StringParts delta = string_parts(rng, added);
        BatchSpec dictionary_batch;
        dictionary_batch.row_count = added;
        dictionary_batch.nodes = {{added, 0}};
        dictionary_batch.buffers = {{}, delta.offsets, delta.values};
        writer.write_dictionary_batch(id, true, dictionary_batch);
        dictionary_sizes[id] += added;
        ++dictionary_messages;
      } else if (action == 3) {
        const std::int64_t reset_count = 1 + rng.below(10);
        const StringParts reset = string_parts(rng, reset_count);
        BatchSpec dictionary_batch;
        dictionary_batch.row_count = reset_count;
        dictionary_batch.nodes = {{reset_count, 0}};
        dictionary_batch.buffers = {{}, reset.offsets, reset.values};
        writer.write_dictionary_batch(id, false, dictionary_batch);
        dictionary_sizes[id] = reset_count;
        ++dictionary_messages;
      }
    }

    const std::int64_t rows = static_cast<std::int64_t>(rng.below(25));
    BatchSpec record_batch;
    record_batch.row_count = rows;
    for (const FieldSpec& field : schema) {
      record_batch.nodes.push_back(FieldNodeInfo{rows, 0});
      record_batch.buffers.push_back({});  // validity bitmap buffer

      if (field.dictionary_id.has_value()) {
        record_batch.buffers.push_back(int32_indices(
            rng, rows, dictionary_sizes[*field.dictionary_id]));
      } else if (field.type == ArrowType::Utf8) {
        const StringParts values = string_parts(rng, rows);
        record_batch.buffers.push_back(values.offsets);
        record_batch.buffers.push_back(values.values);
      } else if (field.type == ArrowType::Bool) {
        record_batch.buffers.push_back(
            rng.random_bytes(static_cast<std::size_t>((rows + 7) / 8)));
      } else {
        int width = 0;
        switch (field.type) {
          case ArrowType::Int8:
          case ArrowType::UInt8: width = 1; break;
          case ArrowType::Int16:
          case ArrowType::UInt16: width = 2; break;
          case ArrowType::Int32:
          case ArrowType::UInt32:
          case ArrowType::Float32: width = 4; break;
          case ArrowType::Int64:
          case ArrowType::UInt64:
          case ArrowType::Float64: width = 8; break;
          default: width = 4; break;
        }
        record_batch.buffers.push_back(fixed_width_buffer(rng, width, rows));
      }
    }
    writer.write_record_batch(record_batch);
  }

  writer.write_end();
  return GeneratedStream{writer.bytes(), field_count, batch_count,
                        dictionary_messages};
}

bool parse_bytes_no_crash(const std::vector<std::uint8_t>& bytes, Rng& rng,
                          int split_strategy) {
  RecordingSink sink;
  StreamParser parser(&sink);
  bool ok = true;
  if (split_strategy < 0) {
    const auto span = std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
    ok = parser.feed(span);
  } else {
    const std::vector<std::vector<std::byte>> chunks =
        split_stream(bytes, split_strategy, rng.next());
    for (const auto& chunk : chunks) {
      if (!parser.feed(chunk)) {
        ok = false;
        break;
      }
    }
  }
  if (ok && !parser.finish()) ok = false;
  if (!ok) {
    // Malformed inputs are expected in mutation testing. The only contract is
    // that feed/finish returned and error metadata is populated.
    return parser.failed();
  }
  return true;
}

std::vector<std::uint8_t> mutate(Rng& rng,
                                 const std::vector<std::uint8_t>& base) {
  std::vector<std::uint8_t> result = base;
  const int operations = 1 + rng.below(4);
  for (int operation = 0; operation < operations; ++operation) {
    const int kind = rng.below(6);
    if (kind == 0 && !result.empty()) {
      const std::size_t position = rng.below(static_cast<std::uint32_t>(result.size()));
      result[position] ^= static_cast<std::uint8_t>(1U << rng.below(8));
    } else if (kind == 1 && !result.empty()) {
      result.resize(rng.below(static_cast<std::uint32_t>(result.size() + 1)));
    } else if (kind == 2) {
      const std::size_t position =
          rng.below(static_cast<std::uint32_t>(result.size() + 1));
      result.insert(result.begin() + static_cast<std::ptrdiff_t>(position),
                    rng.byte());
    } else if (kind == 3 && result.size() >= 4) {
      const std::size_t position =
          rng.below(static_cast<std::uint32_t>(result.size() - 3));
      for (int i = 0; i < 4; ++i) result[position + i] = rng.byte();
    } else if (kind == 4) {
      const auto extra = rng.random_bytes(1 + rng.below(16));
      result.insert(result.end(), extra.begin(), extra.end());
    } else if (!result.empty()) {
      const std::size_t position = rng.below(static_cast<std::uint32_t>(result.size()));
      result.erase(result.begin() + static_cast<std::ptrdiff_t>(position));
    }
  }
  return result;
}

}  // namespace

}  // namespace gsb::arrow_ipc::test

int main(int argc, char** argv) {
  using namespace gsb::arrow_ipc;
  using namespace gsb::arrow_ipc::test;

  std::uint64_t seed = 0x5eed1234cafeULL;
  int iterations = 4000;
  if (const char* environment_seed = std::getenv("ARROW_IPC_STRESS_SEED")) {
    seed = std::strtoull(environment_seed, nullptr, 10);
  }
  if (const char* environment_iterations =
          std::getenv("ARROW_IPC_STRESS_ITERATIONS")) {
    iterations = std::atoi(environment_iterations);
  }
  if (argc > 1) iterations = std::atoi(argv[1]);

  Rng rng(seed);
  for (int iteration = 0; iteration < iterations; ++iteration) {
    GeneratedStream generated = generate_valid_stream(rng);
    const int strategy = static_cast<int>(rng.below(5));

    RecordingSink sink;
    StreamParser parser(&sink);
    bool valid_ok = true;
    if (strategy < 0) {
      valid_ok = parser.feed(std::span<const std::byte>(
          reinterpret_cast<const std::byte*>(generated.bytes.data()),
          generated.bytes.size()));
    } else {
      const auto chunks = split_stream(generated.bytes, strategy, rng.next());
      for (const auto& chunk : chunks) {
        if (!parser.feed(chunk)) {
          valid_ok = false;
          break;
        }
      }
    }
    if (valid_ok && !parser.finish()) valid_ok = false;
    if (!valid_ok) {
      std::cerr << "Valid generated stream failed at iteration " << iteration
                << " seed=" << seed << " strategy=" << strategy
                << " error=" << parser.error().to_string() << '\n';
      return 1;
    }
    if (sink.schemas.size() != 1 || sink.ends.size() != 1 ||
        sink.batches.size() != generated.record_batches) {
      std::cerr << "Unexpected event counts at iteration " << iteration
                << ": schema=" << sink.schemas.size()
                << " batches=" << sink.batches.size()
                << " expected=" << generated.record_batches
                << " ends=" << sink.ends.size() << '\n';
      return 2;
    }

    for (int mutation_index = 0; mutation_index < 3; ++mutation_index) {
      const std::vector<std::uint8_t> mutated = mutate(rng, generated.bytes);
      const int mutation_strategy = static_cast<int>(rng.below(5));
      if (!parse_bytes_no_crash(mutated, rng, mutation_strategy)) {
        std::cerr << "Mutation parse did not return a failed parser state\n";
        return 3;
      }
    }

    const std::vector<std::uint8_t> random_input = rng.random_bytes(512);
    if (!parse_bytes_no_crash(random_input, rng,
                               static_cast<int>(rng.below(5)))) {
      std::cerr << "Random input parse did not return a failed parser state\n";
      return 4;
    }

    if ((iteration + 1) % 1000 == 0) {
      std::cout << "stress iteration " << iteration + 1 << '/' << iterations
                << '\n';
    }
  }

  std::cout << "Random stress passed: " << iterations
            << " generated streams, 3 mutations each, plus random inputs\n";
  return 0;
}
