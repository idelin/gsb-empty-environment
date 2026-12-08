#include "gsb/sexpr.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <sstream>

namespace {

const char* kindName(gsb::sexpr::EventKind kind) noexcept {
  switch (kind) {
  case gsb::sexpr::EventKind::ListStart:
    return "list-start";
  case gsb::sexpr::EventKind::ListEnd:
    return "list-end";
  case gsb::sexpr::EventKind::Atom:
    return "atom";
  case gsb::sexpr::EventKind::Dot:
    return "dot";
  case gsb::sexpr::EventKind::String:
    return "string";
  }
  return "unknown";
}

}  // namespace

int main() {
  std::ios::sync_with_stdio(false);
  std::ostringstream input_stream;
  input_stream << std::cin.rdbuf();
  const std::string input = input_stream.str();

  gsb::sexpr::EventCollector sink;
  gsb::sexpr::IncrementalParser parser;
  gsb::sexpr::ParseError error = parser.feed(input, sink);
  if (!error) {
    error = parser.finish(sink);
  }

  for (const gsb::sexpr::Event& event : sink.events) {
    const auto& begin = event.span.begin;
    const auto& end = event.span.end;
    std::cout << kindName(event.kind) << ' ' << begin.offset << ','
              << end.offset << ' ' << begin.line << ':' << begin.column << "->"
              << end.line << ':' << end.column << " text=";
    for (unsigned char byte : event.text) {
      if (byte == '\\' || byte == '"') {
        std::cout.put('\\');
      }
      if (byte < 0x20 || byte == 0x7F) {
        char buffer[5];
        std::snprintf(buffer, sizeof(buffer), "\\x%02X", byte);
        std::cout << buffer;
      } else {
        std::cout.put(static_cast<char>(byte));
      }
    }
    if (event.kind == gsb::sexpr::EventKind::String) {
      std::cout << " value=";
      for (unsigned char byte : event.value) {
        if (byte == '\\' || byte == '"') {
          std::cout.put('\\');
        }
        if (byte < 0x20 || byte == 0x7F) {
          char buffer[5];
          std::snprintf(buffer, sizeof(buffer), "\\x%02X", byte);
          std::cout << buffer;
        } else {
          std::cout.put(static_cast<char>(byte));
        }
      }
    }
    std::cout << '\n';
  }

  if (error) {
    std::cerr << "parse error at [" << error.span.begin.offset << ','
              << error.span.end.offset << ") line "
              << error.span.begin.line << ':' << error.span.begin.column
              << ": " << error.message << '\n';
    return 2;
  }
  return 0;
}
