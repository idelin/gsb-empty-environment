#include "hessian2/stream.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace hessian2;

namespace {

void print_escaped(std::string_view value) {
  std::fputc('"', stdout);
  for (unsigned char byte : value) {
    switch (byte) {
      case '\\': std::fputs("\\\\", stdout); break;
      case '"': std::fputs("\\\"", stdout); break;
      case '\n': std::fputs("\\n", stdout); break;
      case '\r': std::fputs("\\r", stdout); break;
      case '\t': std::fputs("\\t", stdout); break;
      default:
        if (byte < 0x20 || byte == 0x7F) {
          std::fprintf(stdout, "\\x%02x", byte);
        } else {
          std::fputc(static_cast<char>(byte), stdout);
        }
        break;
    }
  }
  std::fputc('"', stdout);
}

void print_hex_prefix(std::span<const std::byte> data, std::size_t limit = 32) {
  const std::size_t shown = std::min(data.size(), limit);
  for (std::size_t i = 0; i < shown; ++i) {
    std::fprintf(stdout, "%02x", static_cast<unsigned>(data[i]) & 0xFFU);
  }
  if (data.size() > shown) std::fputs("...", stdout);
}

class DumpSink final : public EventSink {
 public:
  bool stats_only = false;
  std::uint64_t event_count = 0;

  void on_event(const Event& event) override {
    ++event_count;
    if (stats_only) return;

    std::printf("%s start=%llu end=%llu", event_kind_name(event.kind),
                static_cast<unsigned long long>(event.start),
                static_cast<unsigned long long>(event.end));

    if (event.kind == EventKind::ClassDefinition) {
      std::printf(" class_id=%u field_count=%u type=", event.class_id, event.length);
      print_escaped(event.text);
      std::printf(" fields=[");
      for (std::size_t i = 0; i < event.field_names.size(); ++i) {
        if (i != 0) std::fputs(", ", stdout);
        print_escaped(event.field_names[i]);
      }
      std::fputc(']', stdout);
    } else if (event.kind == EventKind::ObjectBegin) {
      std::printf(" ref_id=%u class_id=%u field_count=%u type=", event.ref_id,
                  event.class_id, event.length);
      print_escaped(event.text);
    } else if (event.kind == EventKind::ListBegin || event.kind == EventKind::MapBegin) {
      std::printf(" ref_id=%u length=%u variable=%s", event.ref_id, event.length,
                  event.variable ? "true" : "false");
      if (!event.text.empty()) {
        std::printf(" type=");
        print_escaped(event.text);
      }
    } else if (event.kind == EventKind::ListEnd || event.kind == EventKind::MapEnd ||
               event.kind == EventKind::ObjectEnd) {
      std::printf(" ref_id=%u", event.ref_id);
    } else if (event.kind == EventKind::Reference) {
      std::printf(" ref_id=%u index=%lld", event.ref_id,
                  static_cast<long long>(event.integer));
    } else if (event.kind == EventKind::Int || event.kind == EventKind::Long ||
               event.kind == EventKind::Date) {
      std::printf(" value=%lld", static_cast<long long>(event.integer));
    } else if (event.kind == EventKind::Double) {
      std::printf(" value=%.17g", event.real);
    } else if (event.kind == EventKind::True || event.kind == EventKind::False) {
      std::printf(" value=%s", event.flag ? "true" : "false");
    } else if (event.kind == EventKind::String) {
      std::printf(" length=%u text=", event.length);
      print_escaped(event.text);
    } else if (event.kind == EventKind::StringChunk) {
      std::printf(" chunk=%u code_units=%u final=%s data_offset=%llu text=",
                  event.chunk_index, event.length, event.final_chunk ? "true" : "false",
                  static_cast<unsigned long long>(event.data_offset));
      print_escaped(event.text);
    } else if (event.kind == EventKind::Binary) {
      std::printf(" length=%u data_offset=%llu hex=", event.length,
                  static_cast<unsigned long long>(event.data_offset));
      print_hex_prefix(event.data);
    } else if (event.kind == EventKind::BinaryChunk) {
      std::printf(" chunk=%u bytes=%u final=%s data_offset=%llu hex=", event.chunk_index,
                  event.length, event.final_chunk ? "true" : "false",
                  static_cast<unsigned long long>(event.data_offset));
      print_hex_prefix(event.data);
    }
    std::fputc('\n', stdout);
  }
};

void print_usage() {
  std::fprintf(stderr,
               "usage: hessian-dump [--stats] [--chunk=BYTES] [FILE]\n"
               "Reads Hessian 2.0 bytes from FILE or stdin and prints events.\n");
}

}  // namespace

int main(int argc, char** argv) {
  bool stats_only = false;
  std::size_t chunk_size = 64ULL * 1024ULL;
  const char* path = nullptr;

  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    if (argument == "--stats") {
      stats_only = true;
    } else if (argument.rfind("--chunk=", 0) == 0) {
      chunk_size = static_cast<std::size_t>(std::strtoull(argument.c_str() + 8, nullptr, 10));
      if (chunk_size == 0) chunk_size = 64ULL * 1024ULL;
    } else if (argument == "--help" || argument == "-h") {
      print_usage();
      return 0;
    } else if (path == nullptr) {
      path = argv[i];
    } else {
      std::fprintf(stderr, "unexpected argument: %s\n", argument.c_str());
      print_usage();
      return 2;
    }
  }

  FILE* input = stdin;
  if (path != nullptr) {
    input = std::fopen(path, "rb");
    if (input == nullptr) {
      std::perror("fopen");
      return 2;
    }
  }

  DumpSink sink;
  sink.stats_only = stats_only;
  StreamParser parser(sink);
  std::vector<char> buffer(chunk_size);
  std::size_t total = 0;

  std::size_t count = 0;
  while ((count = std::fread(buffer.data(), 1, buffer.size(), input)) > 0) {
    if (count == 0) break;
    total += count;
    const FeedStatus status = parser.feed(
        reinterpret_cast<const std::byte*>(buffer.data()), count);
    if (status == FeedStatus::Error) {
      const Error& error = parser.error();
      std::fprintf(stderr,
                   "hessian-dump: %s at offset %llu: %s\n",
                   error_code_name(error.code),
                   static_cast<unsigned long long>(error.offset), error.message.c_str());
      if (path != nullptr) std::fclose(input);
      return 1;
    }
  }

  if (std::ferror(input)) {
    std::perror("fread");
    if (path != nullptr) std::fclose(input);
    return 2;
  }
  if (path != nullptr) std::fclose(input);

  if (!parser.finish()) {
    const Error& error = parser.error();
    std::fprintf(stderr,
                 "hessian-dump: %s at offset %llu: %s\n",
                 error_code_name(error.code),
                 static_cast<unsigned long long>(error.offset), error.message.c_str());
    return 1;
  }

  if (stats_only) {
    std::printf("bytes=%zu events=%llu roots=%llu\n", total,
                static_cast<unsigned long long>(sink.event_count),
                static_cast<unsigned long long>(parser.roots_completed()));
  } else {
    std::fprintf(stderr, "hessian-dump: %zu bytes, %llu events, %llu roots\n", total,
                 static_cast<unsigned long long>(sink.event_count),
                 static_cast<unsigned long long>(parser.roots_completed()));
  }
  return 0;
}
