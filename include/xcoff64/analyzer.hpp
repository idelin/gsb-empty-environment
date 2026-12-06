#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xcoff64 {

inline constexpr std::uint16_t kMagicXcoff64 = 0x01F7;

inline constexpr std::size_t kFileHeaderSize = 24;
inline constexpr std::size_t kSectionHeaderSize = 72;
inline constexpr std::size_t kSymbolEntrySize = 18;
inline constexpr std::size_t kRelocationSize = 14;
inline constexpr std::size_t kLoaderHeaderSize = 56;
inline constexpr std::size_t kLoaderSymbolSize = 24;
inline constexpr std::size_t kLoaderRelocationSize = 16;

enum class Severity {
  Low = 0,
  Medium = 1,
  High = 2,
  Critical = 3,
};

enum class Rule {
  InvalidInput,
  TruncatedFile,
  InvalidMagic,
  ArithmeticOverflow,
  TableOutOfBounds,
  PhysicalOverlap,
  SymbolAuxOverrun,
  RelocationSymbolOutOfRange,
  RelocationHitsAuxSymbol,
  LoaderHeaderOutOfBounds,
  LoaderTableOutOfBounds,
  LoaderTableOverlap,
  LoaderStringOutOfBounds,
  LoaderStringNotTerminated,
  VirtualAddressOverflow,
  VirtualSectionOverlap,
  WritableExecutableSection,
  InvalidSectionIndex,
};

struct Finding {
  Rule rule = Rule::InvalidInput;
  Severity severity = Severity::High;
  std::uint64_t file_offset = 0;
  int section_index = -1;
  std::string message;
};

struct Report {
  std::vector<Finding> findings;

  [[nodiscard]] bool accepted() const noexcept { return findings.empty(); }
  [[nodiscard]] bool blocked() const noexcept { return !accepted(); }
  [[nodiscard]] bool has_rule(Rule rule) const noexcept;
};

[[nodiscard]] const char* to_string(Rule rule) noexcept;
[[nodiscard]] const char* to_string(Severity severity) noexcept;

// The input is not retained and no file-system access is performed. A non-empty
// report is a fail-closed admission decision for the supplied byte image.
[[nodiscard]] Report analyze(const std::uint8_t* data, std::size_t size);
[[nodiscard]] Report analyze(const std::vector<std::uint8_t>& image);

}  // namespace xcoff64
