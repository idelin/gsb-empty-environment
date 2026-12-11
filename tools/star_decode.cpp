#include "pdbx/star/star_parser.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace pdbx::star;

namespace {

void write_json_escaped(std::ostream& out, std::string_view value) {
  out.put('"');
  for (char raw : value) {
    const unsigned char c = static_cast<unsigned char>(raw);
    switch (c) {
      case '"': out << "\\\""; break;
      case '\\': out << "\\\\"; break;
      case '\b': out << "\\b"; break;
      case '\f': out << "\\f"; break;
      case '\n': out << "\\n"; break;
      case '\r': out << "\\r"; break;
      case '\t': out << "\\t"; break;
      default:
        if (c < 0x20) {
          char buffer[7];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
          out << buffer;
        } else {
          out.put(static_cast<char>(c));
        }
        break;
    }
  }
  out.put('"');
}

void write_tsv_escaped(std::ostream& out, std::string_view value) {
  for (char raw : value) {
    const unsigned char c = static_cast<unsigned char>(raw);
    switch (c) {
      case '\\': out << "\\\\"; break;
      case '\t': out << "\\t"; break;
      case '\n': out << "\\n"; break;
      case '\r': out << "\\r"; break;
      default: out.put(raw); break;
    }
  }
}

const char* semantic_name(ValueSemantic semantic) noexcept {
  switch (semantic) {
    case ValueSemantic::Missing: return "missing";
    case ValueSemantic::Unknown: return "unknown";
    case ValueSemantic::Text: return "text";
  }
  return "text";
}

class DecodeHandler final : public StarEventHandler {
public:
  bool json_output = true;
  bool print_stats = false;
  std::uint64_t row_count = 0;
  std::uint64_t diagnostic_count = 0;

  void on_loop_start(const LoopStartEvent& event) override {
    columns_ = static_cast<std::uint32_t>(event.tags.size());
    cells_.clear();
    semantics_.clear();
    cells_.reserve(event.tags.size());
    semantics_.reserve(event.tags.size());
  }

  void on_loop_cell(const LoopCellEvent& event) override {
    cells_.emplace_back(event.value);
    semantics_.push_back(event.semantic);
  }

  void on_loop_record(const LoopRecordEvent& event) override {
    if (json_output) {
      std::cout << "{\"loop\":" << event.loop_index
                << ",\"row\":" << event.row_index << ",\"columns\":"
                << event.column_count << ",\"cells\":[";
      for (std::size_t i = 0; i < cells_.size(); ++i) {
        if (i != 0) std::cout << ',';
        write_json_escaped(std::cout, cells_[i]);
      }
      std::cout << "],\"semantics\":[";
      for (std::size_t i = 0; i < semantics_.size(); ++i) {
        if (i != 0) std::cout << ',';
        std::cout << '"' << semantic_name(semantics_[i]) << '"';
      }
      std::cout << "]}\n";
    } else {
      for (std::size_t i = 0; i < cells_.size(); ++i) {
        if (i != 0) std::cout.put('\t');
        write_tsv_escaped(std::cout, cells_[i]);
      }
      std::cout.put('\n');
    }
    ++row_count;
    cells_.clear();
    semantics_.clear();
  }

  void on_loop_end(const LoopEndEvent&) override {
    cells_.clear();
    semantics_.clear();
  }

  void on_diagnostic(const Diagnostic& diagnostic) override {
    ++diagnostic_count;
    std::cerr << "star-decode: " << error_code_name(diagnostic.code) << ' '
              << diagnostic.message << " at line "
              << diagnostic.location.line << " column "
              << diagnostic.location.column << " offset "
              << diagnostic.location.offset;
    if (!diagnostic.block.empty()) {
      std::cerr << " block=" << diagnostic.block;
    }
    std::cerr << '\n';
  }

  void on_finish(const ParseCounters& counters) override {
    if (!print_stats) return;
    std::cerr << "stats bytes=" << counters.input_bytes
              << " data_blocks=" << counters.data_blocks
              << " empty_data_blocks=" << counters.empty_data_blocks
              << " save_frames=" << counters.save_frames_opened << '/'
              << counters.save_frames_closed
              << " tags=" << counters.tag_declarations
              << " key_values=" << counters.key_values
              << " loops=" << counters.loops
              << " rows=" << counters.loop_records
              << " cells=" << counters.loop_cells
              << " diagnostics=" << counters.diagnostics
              << " recovered_blocks=" << counters.recovered_data_blocks
              << " empty_stream=" << counters.empty_stream
              << " unclosed_quotes=" << counters.unclosed_quotes
              << " truncated_text_blocks="
              << counters.truncated_text_blocks
              << '\n';
  }

private:
  std::vector<std::string> cells_;
  std::vector<ValueSemantic> semantics_;
  std::uint32_t columns_ = 0;
};

void print_usage(const char* program) {
  std::cerr
      << "Usage: " << program
      << " [options] [file]\n"
      << "  -f, --format <jsonl|tsv>  Loop record output format (default: jsonl)\n"
      << "      --chunk <bytes>        Input chunk size (default: 65536)\n"
      << "      --stats                Print parse counters to stderr\n"
      << "  -h, --help                 Show this help\n"
      << "\nReads stdin when file is omitted or '-'.\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  std::string input_path = "-";
  std::string format = "jsonl";
  std::size_t chunk_size = 64U * 1024U;
  bool print_stats = false;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "-h" || argument == "--help") {
      print_usage(argv[0]);
      return 0;
    }
    if (argument == "--stats") {
      print_stats = true;
    } else if (argument == "--format" || argument == "-f") {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << argument << '\n';
        return 2;
      }
      format = argv[++i];
    } else if (argument.rfind("--format=", 0) == 0) {
      format = argument.substr(std::string_view("--format=").size());
    } else if (argument == "--chunk") {
      if (i + 1 >= argc) {
        std::cerr << "missing value for --chunk\n";
        return 2;
      }
      chunk_size = static_cast<std::size_t>(std::stoull(argv[++i]));
      if (chunk_size == 0) {
        std::cerr << "--chunk must be positive\n";
        return 2;
      }
    } else if (argument.rfind("--chunk=", 0) == 0) {
      chunk_size = static_cast<std::size_t>(
          std::stoull(argument.substr(std::string_view("--chunk=").size())));
      if (chunk_size == 0) {
        std::cerr << "--chunk must be positive\n";
        return 2;
      }
    } else if (argument.size() > 1 && argument[0] == '-') {
      std::cerr << "unknown option: " << argument << '\n';
      print_usage(argv[0]);
      return 2;
    } else if (input_path == "-") {
      input_path = argument;
    } else {
      std::cerr << "unexpected positional argument: " << argument << '\n';
      return 2;
    }
  }

  if (format != "jsonl" && format != "tsv") {
    std::cerr << "unsupported format: " << format << " (expected jsonl or tsv)\n";
    return 2;
  }

  std::ifstream file;
  std::istream* input = &std::cin;
  if (input_path != "-") {
    file.open(input_path, std::ios::binary);
    if (!file.good()) {
      std::cerr << "cannot open '" << input_path << "': "
                << std::strerror(errno) << '\n';
      return 2;
    }
    input = &file;
  }

  DecodeHandler handler;
  handler.json_output = format == "jsonl";
  handler.print_stats = print_stats;

  Parser parser(&handler);
  std::vector<char> buffer(chunk_size);

  while (true) {
    input->read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize read_count = input->gcount();
    if (read_count > 0) {
      parser.feed(std::string_view(buffer.data(),
                                    static_cast<std::size_t>(read_count)));
    }
    if (!*input) {
      break;
    }
  }

  parser.finish();
  std::cout.flush();
  return handler.diagnostic_count == 0 ? 0 : 2;
}
