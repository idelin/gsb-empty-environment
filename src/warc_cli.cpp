#include "warc/warc.hpp"
#include "warc/warc_file.hpp"

#include <cctype>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string json_escape(std::string_view value) {
  std::string result;
  result.reserve(value.size() + 2);
  for (char c : value) {
    switch (c) {
      case '"': result += "\\\""; break;
      case '\\': result += "\\\\"; break;
      case '\b': result += "\\b"; break;
      case '\f': result += "\\f"; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                        static_cast<unsigned char>(c));
          result += buffer;
        } else {
          result.push_back(c);
        }
        break;
    }
  }
  return result;
}

std::size_t parse_buffer_size(const std::string& text) {
  std::size_t value = 0;
  std::size_t used = 0;
  try {
    value = static_cast<std::size_t>(std::stoull(text, &used));
  } catch (...) {
    return 64U * 1024U;
  }
  if (used < text.size()) {
    const char suffix = static_cast<char>(std::toupper(
        static_cast<unsigned char>(text[used])));
    if (suffix == 'K') value *= 1024U;
    if (suffix == 'M') value *= 1024U * 1024U;
    if (suffix == 'G') value *= 1024U * 1024U * 1024U;
  }
  return value == 0 ? 64U * 1024U : value;
}

warc::FinishResult parse_standard_input(warc::Events events,
                                        warc::Options options,
                                        std::size_t buffer_size) {
  warc::Parser parser(std::move(events), std::move(options));
  std::vector<std::uint8_t> buffer(buffer_size);
  while (std::cin) {
    std::cin.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
    const std::streamsize count = std::cin.gcount();
    if (count > 0) {
      parser.feed(warc::ByteSpan(buffer.data(),
                                 static_cast<std::size_t>(count)));
    }
  }
  return parser.finish();
}

void print_usage(std::ostream& output) {
  output <<
      "Usage: warc-validate [options] [WARC-FILE ...]\n"
      "\n"
      "Incrementally validate uncompressed WARC 1.0/1.1 streams.\n"
      "With no file, standard input is read in fixed-size chunks.\n"
      "\n"
      "Options:\n"
      "  --json                  Emit a JSON summary and error list.\n"
      "  --chunk-size BYTES      Read/feed buffer size (default: 65536;\n"
      "                          suffixes K, M and G are accepted).\n"
      "  --no-verify-digests     Parse digest headers without checking them.\n"
      "  -h, --help              Show this help.\n"
      "\n"
      "Exit codes: 0 clean, 1 parse/truncation/digest error, 3 empty.\n";
}

}  // namespace

int main(int argc, char** argv) {
  bool json_output = false;
  bool verify_digests = true;
  std::size_t chunk_size = 64U * 1024U;
  std::vector<std::string> paths;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "-h" || argument == "--help") {
      print_usage(std::cout);
      return 0;
    } else if (argument == "--json") {
      json_output = true;
    } else if (argument == "--verify-digests") {
      verify_digests = true;
    } else if (argument == "--no-verify-digests") {
      verify_digests = false;
    } else if (argument == "--chunk-size") {
      if (i + 1 >= argc) {
        std::cerr << "warc-validate: --chunk-size requires a value\n";
        return 2;
      }
      chunk_size = parse_buffer_size(argv[++i]);
    } else if (argument.rfind("--chunk-size=", 0) == 0) {
      chunk_size = parse_buffer_size(argument.substr(
          std::string("--chunk-size=").size()));
    } else if (argument.rfind('-', 0) == 0 && argument.size() > 1) {
      std::cerr << "warc-validate: unknown option: " << argument << '\n';
      return 2;
    } else {
      paths.push_back(argument);
    }
  }

  if (paths.empty()) paths.push_back("-");

  int aggregate_exit = 0;
  for (const std::string& path : paths) {
    const bool from_stdin = path == "-";
    const std::string display = from_stdin ? "<stdin>" : path;
    warc::Options options;
    options.verify_digests = verify_digests;

    std::uint64_t payload_bytes = 0;
    std::vector<warc::ParseError> errors;
    warc::Events events;

    events.error = [&](const warc::ParseError& error) {
      if (json_output) {
        errors.push_back(error);
      } else {
        std::cerr << display << ':' << error.offset << ": "
                  << warc::error_code_name(error.code) << ": "
                  << error.message << '\n';
      }
    };
    events.payload = [&](std::uint64_t, warc::ByteSpan chunk) {
      payload_bytes += chunk.size();
    };

    warc::FinishResult result;
    try {
      if (from_stdin) {
        result = parse_standard_input(std::move(events), options, chunk_size);
      } else {
        result = warc::parse_file(path, std::move(events), options,
                                  chunk_size);
      }
    } catch (const std::exception& exception) {
      std::cerr << "warc-validate: " << exception.what() << '\n';
      return 2;
    }

    if (json_output) {
      std::cout << '{'
                << "\"file\":\"" << json_escape(display) << "\","
                << "\"status\":\"" << warc::finish_status_name(result.status)
                << "\","
                << "\"bytes_fed\":" << result.bytes_fed << ','
                << "\"records_completed\":" << result.records_completed
                << ','
                << "\"payload_bytes\":" << payload_bytes << ','
                << "\"error_count\":" << result.error_count << ','
                << "\"errors\":[";
      for (std::size_t i = 0; i < errors.size(); ++i) {
        const warc::ParseError& error = errors[i];
        if (i != 0) std::cout << ',';
        std::cout << '{'
                  << "\"code\":\"" << warc::error_code_name(error.code)
                  << "\","
                  << "\"offset\":" << error.offset << ','
                  << "\"detail_offset\":" << error.detail_offset << ','
                  << "\"message\":\"" << json_escape(error.message) << "\"}";
      }
      std::cout << "]}\n";
    } else {
      std::cout << display << ": "
                << warc::finish_status_name(result.status) << ": "
                << result.records_completed << " record(s), "
                << payload_bytes << " payload byte(s), "
                << result.error_count << " error(s)\n";
    }

    int file_exit = 0;
    if (result.status == warc::FinishStatus::Truncated ||
        result.error_count > 0) {
      file_exit = 1;
    } else if (result.status == warc::FinishStatus::Empty) {
      file_exit = 3;
    }
    if (file_exit != 0 && aggregate_exit == 0) aggregate_exit = file_exit;
    if (file_exit == 1) aggregate_exit = 1;
  }

  return aggregate_exit;
}
