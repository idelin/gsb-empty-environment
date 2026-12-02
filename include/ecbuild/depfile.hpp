#pragma once

#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ecbuild {

struct Depfile {
  std::vector<std::string> targets;
  std::vector<std::string> prerequisites;
};

namespace detail {

inline bool isSpace(char character) {
  return std::isspace(static_cast<unsigned char>(character)) != 0;
}

inline std::string_view trim(std::string_view value) {
  while (!value.empty() && isSpace(value.front())) {
    value.remove_prefix(1);
  }
  while (!value.empty() && isSpace(value.back())) {
    value.remove_suffix(1);
  }
  return value;
}

inline void tokenizeDepfilePart(std::string_view part,
                                std::vector<std::string>& output) {
  std::string token;
  bool hasToken = false;
  for (std::size_t index = 0; index < part.size(); ++index) {
    const char character = part[index];
    if (character == '\\' && index + 1 < part.size()) {
      token.push_back(part[++index]);
      hasToken = true;
    } else if (isSpace(character)) {
      if (hasToken) {
        output.push_back(std::move(token));
        token.clear();
        hasToken = false;
      }
    } else {
      token.push_back(character);
      hasToken = true;
    }
  }
  if (hasToken) {
    output.push_back(std::move(token));
  }
}

inline std::size_t findDepfileSeparator(std::string_view line) {
  std::size_t firstUnescaped = std::string_view::npos;
  bool escaped = false;
  for (std::size_t index = 0; index < line.size(); ++index) {
    const char character = line[index];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (character == '\\') {
      escaped = true;
      continue;
    }
    if (character == ':' && firstUnescaped == std::string_view::npos) {
      firstUnescaped = index;
      if (index + 1 == line.size() || isSpace(line[index + 1])) {
        return index;
      }
    }
  }
  return firstUnescaped;
}

} // namespace detail

// Parses the subset of GNU make dependency files emitted by compiler drivers.
// Backslash-newline continuations and escaped whitespace are supported.  The
// parser is deliberately independent of the filesystem: the scheduler decides
// which returned prerequisites become dynamic graph edges.
inline Depfile parseMakeDepfile(std::string_view contents) {
  Depfile result;

  std::string logical;
  logical.reserve(contents.size());
  for (std::size_t index = 0; index < contents.size(); ++index) {
    const char character = contents[index];
    if (character == '\\' && index + 1 < contents.size()) {
      const char next = contents[index + 1];
      if (next == '\n' || next == '\r') {
        ++index;
        if (next == '\r' && index + 1 < contents.size() &&
            contents[index + 1] == '\n') {
          ++index;
        }
        continue;
      }
    }
    logical.push_back(character);
  }

  std::size_t lineStart = 0;
  while (lineStart <= logical.size()) {
    const std::size_t lineEnd = logical.find('\n', lineStart);
    const std::size_t end =
        lineEnd == std::string::npos ? logical.size() : lineEnd;
    std::string_view line(logical.data() + lineStart, end - lineStart);
    line = detail::trim(line);
    if (!line.empty()) {
      const std::size_t separator = detail::findDepfileSeparator(line);
      if (separator != std::string_view::npos) {
        detail::tokenizeDepfilePart(
            detail::trim(line.substr(0, separator)), result.targets);
        detail::tokenizeDepfilePart(
            detail::trim(line.substr(separator + 1)), result.prerequisites);
      }
    }
    if (lineEnd == std::string::npos) {
      break;
    }
    lineStart = lineEnd + 1;
  }

  return result;
}

} // namespace ecbuild
