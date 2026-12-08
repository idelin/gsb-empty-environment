// bytepipe CLI: clean byte streams from files or stdin using the streaming
// preprocessor. Outputs one cleaned record per line terminated by '\n'.
//
// Usage: bytepipe [options] [file...]
//   --delim <byte>        Delimiter as decimal (10), hex (0x0A), or char
//                         ('\n', '\t', ...) (default: LF)
//   --no-crlf              Do not strip CR before LF
//   --no-unescape          Do not decode backslash escapes
//   --no-utf8              Do not sanitize invalid UTF-8 / surrogates
//   --keep-final-empty     Emit the empty tail after a trailing delimiter
//                          (strict bytes.split semantics; CLI default is
//                          line-reader semantics)
//   --chunk <bytes>        Input read chunk size (default 65536)
//   --help                 Show this help

#include "bytepipe/bytepipe.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void print_help(const char* argv0) {
  std::fprintf(stderr,
               "usage: %s [--delim <byte>] [--no-crlf] [--no-unescape] "
               "[--no-utf8] [--keep-final-empty] [--chunk N] [file...]\n",
               argv0);
}

std::uint8_t parse_delimiter(const std::string& s) {
  if (s.size() == 1) return static_cast<std::uint8_t>(s[0]);
  if (s == "\\n") return '\n';
  if (s == "\\r") return '\r';
  if (s == "\\t") return '\t';
  if (s == "\\0") return '\0';
  if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
    return static_cast<std::uint8_t>(std::strtoul(s.c_str(), nullptr, 16));
  }
  return static_cast<std::uint8_t>(std::strtoul(s.c_str(), nullptr, 10));
}

struct FileInput {
  std::FILE* fp = nullptr;
  bool close = false;
};

int process_file(const char* path, const bytepipe::Options& opt,
                 std::size_t chunk_size) {
  std::FILE* fp = (path == nullptr || std::strcmp(path, "-") == 0)
                      ? stdin
                      : std::fopen(path, "rb");
  if (fp == nullptr) {
    std::fprintf(stderr, "bytepipe: cannot open %s\n", path ? path : "<stdin>");
    return 1;
  }

  bytepipe::ByteStreamPreprocessor processor(opt);
  std::vector<std::uint8_t> chunk(chunk_size);

  auto write_record = [](bytepipe::ByteSpan r) {
    if (r.size != 0) std::fwrite(r.data, 1, r.size, stdout);
    std::fputc('\n', stdout);
  };

  for (;;) {
    std::size_t got = std::fread(chunk.data(), 1, chunk.size(), fp);
    if (got != 0) processor.feed(chunk.data(), got, write_record);
    if (got < chunk.size()) break;
  }
  processor.finish(write_record);

  if (fp != stdin) std::fclose(fp);
  return std::ferror(stdout) ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
  bytepipe::Options opt;
  opt.emit_final_empty = false; // CLI: line-reader output semantics
  std::size_t chunk_size = 64u * 1024u;
  std::vector<const char*> files;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      print_help(argv[0]);
      return 0;
    } else if (arg == "--delim") {
      if (++i >= argc) {
        std::fprintf(stderr, "bytepipe: --delim requires a value\n");
        return 2;
      }
      opt.delimiter = parse_delimiter(argv[i]);
    } else if (arg == "--no-crlf") {
      opt.strip_crlf = false;
    } else if (arg == "--no-unescape") {
      opt.unescape_backslash = false;
    } else if (arg == "--no-utf8") {
      opt.sanitize_utf8 = false;
    } else if (arg == "--keep-final-empty") {
      opt.emit_final_empty = true;
    } else if (arg == "--chunk") {
      if (++i >= argc) {
        std::fprintf(stderr, "bytepipe: --chunk requires a value\n");
        return 2;
      }
      chunk_size = static_cast<std::size_t>(std::strtoull(argv[i], nullptr, 10));
      if (chunk_size == 0) chunk_size = 64u * 1024u;
    } else if (!arg.empty() && arg[0] == '-') {
      std::fprintf(stderr, "bytepipe: unknown option %s\n", arg.c_str());
      print_help(argv[0]);
      return 2;
    } else {
      files.push_back(argv[i]);
    }
  }

  if (files.empty()) files.push_back("-");
  int rc = 0;
  for (const char* path : files) {
    rc = process_file(path, opt, chunk_size);
    if (rc != 0) break;
  }
  if (std::fclose(stdout) != 0) return 1;
  return rc;
}
