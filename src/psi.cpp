#include "cgv2/psi.hpp"

#include <cstddef>
#include <stdexcept>
#include <string_view>

namespace cgv2 {
namespace {

std::string_view trimLine(std::string_view text) noexcept {
  while (!text.empty() &&
         (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
    text.remove_prefix(1U);
  }
  while (!text.empty() &&
         (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
    text.remove_suffix(1U);
  }
  return text;
}

bool startsWith(std::string_view text, std::string_view prefix) noexcept {
  return text.size() >= prefix.size() &&
         text.substr(0U, prefix.size()) == prefix;
}

std::string_view fieldValue(std::string_view line, std::string_view key) {
  const std::size_t position = line.find(key);
  if (position == std::string_view::npos) {
    throw std::invalid_argument("parsePsiBlock: missing field");
  }
  std::string_view value = line.substr(position + key.size());
  const std::size_t end = value.find_first_of(" \t\r");
  if (end != std::string_view::npos) {
    value = value.substr(0U, end);
  }
  return trimLine(value);
}

}  // namespace

PsiAverages parsePsiBlock(std::string_view block) {
  PsiAverages result;
  bool haveSome = false;
  bool haveFull = false;

  std::size_t offset = 0U;
  while (offset <= block.size()) {
    const std::size_t newline = block.find('\n', offset);
    const std::size_t length =
        newline == std::string_view::npos ? block.size() - offset
                                          : newline - offset;
    const std::string_view line = trimLine(block.substr(offset, length));
    if (startsWith(line, "some")) {
      result.someAvg10 = parseAvg10(fieldValue(line, "avg10="));
      haveSome = true;
    } else if (startsWith(line, "full")) {
      result.fullAvg10 = parseAvg10(fieldValue(line, "avg10="));
      haveFull = true;
    }
    if (newline == std::string_view::npos) {
      break;
    }
    offset = newline + 1U;
  }

  if (!haveSome || !haveFull) {
    throw std::invalid_argument("parsePsiBlock: missing some/full line");
  }
  return result;
}

}  // namespace cgv2
