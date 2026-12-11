// amf3dump: command-line audit/archive inspector for concatenated AMF3 streams.
//
// Examples:
//   amf3dump capture.amf3                     # indented event trace (streaming)
//   amf3dump --chunk 1 capture.amf3           # force 1-byte shards (equivalence)
//   amf3dump --stats capture.amf3             # counts + payload checksum
//   amf3dump --json capture.amf3               # full DOM JSON document
//   amf3dump --recover --json bad.amf3        # resync after errors
//   cat capture.amf3 | amf3dump -             # read stdin

#include "amf3/json.hpp"

#include "../tests/amf_encoder.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace amf3;

class FileChunkSource : public IChunkSource {
public:
  FileChunkSource(FILE* file, std::size_t chunk_size)
      : file_(file), buffer_(chunk_size) {}

  std::span<const std::uint8_t> next_chunk() override {
    const std::size_t read = std::fread(buffer_.data(), 1, buffer_.size(), file_);
    return std::span<const std::uint8_t>(buffer_.data(), read);
  }

private:
  FILE* file_;
  std::vector<std::uint8_t> buffer_;
};

std::vector<std::uint8_t> read_all(FILE* file) {
  std::vector<std::uint8_t> data;
  std::uint8_t block[65536];
  while (true) {
    const std::size_t read = std::fread(block, 1, sizeof(block), file);
    if (read) data.insert(data.end(), block, block + read);
    if (read < sizeof(block)) break;
  }
  return data;
}

std::vector<std::uint8_t> read_file_all(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    std::fprintf(stderr, "amf3dump: cannot open '%s': %s\n", path.c_str(),
                 std::strerror(errno));
    return {};
  }
  std::vector<std::uint8_t> data = read_all(file);
  std::fclose(file);
  return data;
}

int run_selftest() {
  using namespace amf3_test;
  struct Case {
    std::vector<std::uint8_t> bytes;
    const char* expected_type;
  };
  std::vector<Case> cases;

  AmfEncoder empty_string;
  empty_string.marker(Marker::String);
  empty_string.string_inline("");
  cases.push_back({empty_string.take(), "string"});

  AmfEncoder null_value;
  null_value.null_value();
  cases.push_back({null_value.take(), "null"});

  AmfEncoder bools;
  bools.bool_value(true);
  cases.push_back({bools.take(), "bool"});

  AmfEncoder integers;
  integers.integer_signed(42);
  integers.integer_signed(-1);
  cases.push_back({integers.take(), "integer"});

  AmfEncoder doubles;
  doubles.double_value(3.141592653589793);
  cases.push_back({doubles.take(), "double"});

  AmfEncoder object;
  object.object_header(2, true, false);
  object.object_class("selftest.Obj");
  object.object_member_name("a");
  object.object_member_name("b");
  object.integer_signed(1);
  object.integer_signed(2);
  object.string_inline("k");
  object.bool_value(true);
  object.object_dynamic_end();
  const std::vector<std::uint8_t> rich = object.take();
  cases.push_back({rich, "object"});

  AmfEncoder array;
  array.array_begin(0);
  array.array_key("x");
  array.integer_signed(7);
  array.array_end_sparse();
  cases.push_back({array.take(), "array"});

  AmfEncoder dictionary;
  dictionary.dictionary_begin(1);
  dictionary.null_value();
  dictionary.bool_value(true);
  cases.push_back({dictionary.take(), "dictionary"});

  AmfEncoder vector;
  vector.vector_int_begin(2);
  vector.vector_int_element(1);
  vector.vector_int_element(-1);
  cases.push_back({vector.take(), "vector"});

  for (const Case& test : cases) {
    DecodeResult result = decode_buffer(test.bytes);
    if (!result.ok() || result.messages.empty()) {
      std::fprintf(stderr, "selftest failed for %s vector: %s\n",
                   test.expected_type,
                   result.error ? result.error->format().c_str() : "no message");
      return 1;
    }
    const std::string type = detail::JsonValueWriter::type_name(
        result.messages[0].root.type());
    if (type != test.expected_type) {
      std::fprintf(stderr, "selftest type mismatch: expected %s got %s\n",
                   test.expected_type, type.c_str());
      return 1;
    }
  }

  // Chunking equivalence at every split of the rich object (single root).
  const DecodeResult whole = decode_buffer(rich);
  for (std::size_t split = 1; split < rich.size(); ++split) {
    std::vector<std::vector<std::uint8_t>> chunks = {
        std::vector<std::uint8_t>(rich.begin(), rich.begin() + static_cast<long>(split)),
        std::vector<std::uint8_t>(rich.begin() + static_cast<long>(split),
                                   rich.end())};
    DecodeResult chunked = decode_chunks(chunks);
    if (!chunked.ok() || render_json(chunked) != render_json(whole)) {
      std::fprintf(stderr, "selftest chunk mismatch at split %zu: %s\n", split,
                   chunked.error ? chunked.error->format().c_str() : "json");
      return 1;
    }
  }

  std::printf("amf3dump selftest OK (%zu vectors, %zu split checks)\n",
              cases.size(), rich.size() - 1);
  return 0;
}

struct Config {
  std::string format = "trace";  // trace | stats | json
  bool recover = false;
  std::size_t chunk_size = 65536;
  std::uint32_t max_depth = kMaxNestingDepth;
  std::vector<std::string> inputs;
};

void print_usage(const char* argv0) {
  std::printf(
      "Usage: %s [options] [file ...]\n"
      "  -f, --format <trace|stats|json>  Output format (default: trace)\n"
      "      --trace | --stats | --json   Shorthand for --format <name>\n"
      "  -r, --recover                     Resynchronize after decode errors\n"
      "  -c, --chunk <bytes>               Source chunk size for streaming "
      "(default 65536; try 1)\n"
      "  -d, --max-depth <n>               Nesting limit (default 128)\n"
      "      --selftest-vectors            Run built-in vector/chunk checks\n"
      "  -h, --help                        Show this help\n"
      "  -V, --version                     Print library version\n"
      "Files are concatenated AMF3 top-level messages; '-' means stdin.\n",
      argv0);
}

int process_streaming(const std::string& path, FILE* file, const Config& config) {
  Options options;
  options.max_nesting_depth = config.max_depth;
  FileChunkSource source(file, config.chunk_size);

  if (config.format == "stats") {
    StatsVisitor visitor;
    StreamOutcome outcome = decode_source(source, visitor, options);
    visitor.write_report(std::cout);
    if (!outcome.ok && outcome.error.has_value()) {
      std::fprintf(stderr, "amf3dump: %s: %s\n", path.c_str(),
                   outcome.error->format().c_str());
      return 1;
    }
    if (outcome.empty) std::fprintf(stderr, "amf3dump: %s: empty stream\n", path.c_str());
    return outcome.ok ? 0 : 1;
  }

  TraceVisitor visitor(std::cout);
  StreamOutcome outcome = decode_source(source, visitor, options);
  if (!outcome.ok && outcome.error.has_value()) {
    std::fprintf(stderr, "amf3dump: %s: %s\n", path.c_str(),
                 outcome.error->format().c_str());
    return 1;
  }
  if (outcome.empty) std::fprintf(stderr, "amf3dump: %s: empty stream\n", path.c_str());
  return outcome.ok ? 0 : 1;
}

int process_buffer(const std::string& path, const std::vector<std::uint8_t>& data,
                   const Config& config) {
  Options options;
  options.max_nesting_depth = config.max_depth;
  options.recover = config.recover;

  DecodeResult result = config.recover ? decode_buffer_resilient(data, options)
                                     : decode_buffer(data, options);

  if (config.format == "json") {
    std::cout << render_json(result);
  } else {
    render_trace_result(std::cout, result);
  }

  if (!result.ok()) {
    const Diagnostic& diagnostic =
        result.error.has_value() ? *result.error
                                 : result.diagnostics.back();
    std::fprintf(stderr, "amf3dump: %s: %s\n", path.c_str(),
                 diagnostic.format().c_str());
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Config config;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need_value = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "amf3dump: option %s requires a value\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "-h" || arg == "--help") {
      print_usage(argv[0]);
      return 0;
    }
    if (arg == "-V" || arg == "--version") {
      std::printf("amf3dump %s\n", amf3::kVersionString);
      return 0;
    }
    if (arg == "--selftest-vectors") return run_selftest();
    if (arg == "-r" || arg == "--recover") {
      config.recover = true;
    } else if (arg == "-f" || arg == "--format") {
      config.format = need_value(arg.c_str());
    } else if (arg.rfind("--format=", 0) == 0) {
      config.format = arg.substr(9);
    } else if (arg == "--trace") {
      config.format = "trace";
    } else if (arg == "--stats") {
      config.format = "stats";
    } else if (arg == "--json") {
      config.format = "json";
    } else if (arg == "-c" || arg == "--chunk") {
      config.chunk_size = static_cast<std::size_t>(std::strtoull(need_value(arg.c_str()), nullptr, 10));
      if (config.chunk_size == 0) config.chunk_size = 1;
    } else if (arg.rfind("--chunk=", 0) == 0) {
      config.chunk_size = static_cast<std::size_t>(std::strtoull(arg.substr(8).c_str(), nullptr, 10));
      if (config.chunk_size == 0) config.chunk_size = 1;
    } else if (arg == "-d" || arg == "--max-depth") {
      config.max_depth = static_cast<std::uint32_t>(std::strtoul(need_value(arg.c_str()), nullptr, 10));
    } else if (arg.rfind("--max-depth=", 0) == 0) {
      config.max_depth = static_cast<std::uint32_t>(std::strtoul(arg.substr(12).c_str(), nullptr, 10));
    } else if (arg.rfind("--", 0) == 0 ||
               (arg.size() > 1 && arg[0] == '-' && arg[1] != '-')) {
      std::fprintf(stderr, "amf3dump: unknown option %s\n", arg.c_str());
      print_usage(argv[0]);
      return 2;
    } else {
      config.inputs.push_back(arg);
    }
  }

  if (config.format != "trace" && config.format != "stats" &&
      config.format != "json") {
    std::fprintf(stderr, "amf3dump: unknown format '%s'\n", config.format.c_str());
    return 2;
  }

  if (config.inputs.empty()) config.inputs.push_back("-");

  int exit_code = 0;
  for (const std::string& path : config.inputs) {
    if (path == "-") {
      if (config.format == "json" || config.recover) {
        std::vector<std::uint8_t> data = read_all(stdin);
        if (process_buffer("stdin", data, config) != 0) exit_code = 1;
      } else {
        if (process_streaming("stdin", stdin, config) != 0) exit_code = 1;
      }
    } else {
      if (!std::filesystem::exists(path)) {
        std::fprintf(stderr, "amf3dump: cannot stat '%s'\n", path.c_str());
        exit_code = 1;
        continue;
      }
      if (config.format == "json" || config.recover) {
        std::vector<std::uint8_t> data = read_file_all(path);
        if (data.empty()) {
          // Distinguish a genuinely empty file from an open failure.
          FILE* probe = std::fopen(path.c_str(), "rb");
          if (probe == nullptr) {
            exit_code = 1;
            continue;
          }
          std::fclose(probe);
        }
        if (process_buffer(path, data, config) != 0) exit_code = 1;
      } else {
        FILE* file = std::fopen(path.c_str(), "rb");
        if (file == nullptr) {
          std::fprintf(stderr, "amf3dump: cannot open '%s': %s\n", path.c_str(),
                       std::strerror(errno));
          exit_code = 1;
          continue;
        }
        if (process_streaming(path, file, config) != 0) exit_code = 1;
        std::fclose(file);
      }
    }
  }
  return exit_code;
}
