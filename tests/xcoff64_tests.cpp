#include "xcoff64/analyzer.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kOptionalOffset = 24;
constexpr std::size_t kOptionalSize = 120;
constexpr std::size_t kSectionTableOffset = kOptionalOffset + kOptionalSize;
constexpr std::size_t kSectionCount = 3;

constexpr std::size_t kTextHeader = kSectionTableOffset;
constexpr std::size_t kDataHeader = kTextHeader + xcoff64::kSectionHeaderSize;
constexpr std::size_t kLoaderHeader = kDataHeader + xcoff64::kSectionHeaderSize;

constexpr std::size_t kTextOffset = kLoaderHeader + xcoff64::kSectionHeaderSize;
constexpr std::size_t kTextSize = 16;
constexpr std::size_t kDataOffset = kTextOffset + kTextSize;
constexpr std::size_t kDataSize = 16;
constexpr std::size_t kRelocationOffset = kDataOffset + kDataSize;
constexpr std::size_t kLoaderOffset =
    kRelocationOffset + xcoff64::kRelocationSize;
constexpr std::size_t kLoaderSize = 106;
constexpr std::size_t kSymbolOffset = kLoaderOffset + kLoaderSize;
constexpr std::size_t kSymbolCount = 2;
constexpr std::size_t kStringOffset =
    kSymbolOffset + kSymbolCount * xcoff64::kSymbolEntrySize;
constexpr std::size_t kStringLength = 8;
constexpr std::size_t kFileSize = kStringOffset + kStringLength;

constexpr std::size_t kLoaderSymbolOffset = 56;
constexpr std::size_t kLoaderRelocationOffset = 80;
constexpr std::size_t kLoaderImportOffset = 96;
constexpr std::size_t kLoaderStringOffset = 102;

constexpr std::uint64_t kTextVirtualAddress = 0x10000000ULL;
constexpr std::uint64_t kDataVirtualAddress = 0x10000010ULL;
constexpr std::uint32_t kTextFlags = 0x0020;
constexpr std::uint32_t kDataFlags = 0x0040;
constexpr std::uint32_t kLoaderFlags = 0x1000;

int failures = 0;

void put8(Bytes& image, std::size_t offset, std::uint8_t value) {
  image.at(offset) = value;
}

void put16(Bytes& image, std::size_t offset, std::uint16_t value) {
  put8(image, offset, static_cast<std::uint8_t>(value >> 8U));
  put8(image, offset + 1, static_cast<std::uint8_t>(value));
}

void put32(Bytes& image, std::size_t offset, std::uint32_t value) {
  put16(image, offset, static_cast<std::uint16_t>(value >> 16U));
  put16(image, offset + 2, static_cast<std::uint16_t>(value));
}

void put64(Bytes& image, std::size_t offset, std::uint64_t value) {
  put32(image, offset, static_cast<std::uint32_t>(value >> 32U));
  put32(image, offset + 4, static_cast<std::uint32_t>(value));
}

void put_name(Bytes& image, std::size_t offset, const char* name) {
  std::size_t index = 0;
  while (name[index] != '\0' && index < 8U) {
    put8(image, offset + index, static_cast<std::uint8_t>(name[index]));
    ++index;
  }
}

void put_section(Bytes& image, std::size_t header_offset, const char* name,
                 std::uint64_t virtual_address, std::uint64_t size,
                 std::uint64_t file_offset, std::uint64_t relocation_offset,
                 std::uint32_t relocation_count, std::uint32_t flags) {
  put_name(image, header_offset, name);
  put64(image, header_offset + 8, virtual_address);
  put64(image, header_offset + 16, virtual_address);
  put64(image, header_offset + 24, size);
  put64(image, header_offset + 32, file_offset);
  put64(image, header_offset + 40, relocation_offset);
  put64(image, header_offset + 48, 0);
  put32(image, header_offset + 56, relocation_count);
  put32(image, header_offset + 60, 0);
  put32(image, header_offset + 64, flags);
  put32(image, header_offset + 68, 0);
}

Bytes make_valid_image() {
  Bytes image(kFileSize, 0);

  // XCOFF64 filehdr: magic, section count, timestamp, symbol table offset,
  // optional header size, flags, and symbol count.
  put16(image, 0, 0x01F7);
  put16(image, 2, static_cast<std::uint16_t>(kSectionCount));
  put32(image, 4, 0x5A5A5A5AU);
  put64(image, 8, kSymbolOffset);
  put16(image, 16, static_cast<std::uint16_t>(kOptionalSize));
  put16(image, 18, 0x0002);
  put32(image, 20, static_cast<std::uint32_t>(kSymbolCount));

  // A representative XCOFF64 aouthdr. The analyzer bounds-checks this region
  // and parses its leading fields; the contents are otherwise not security
  // relevant.
  put16(image, kOptionalOffset, 0x010B);
  put16(image, kOptionalOffset + 2, 2);
  put64(image, kOptionalOffset + 8, kTextVirtualAddress);
  put64(image, kOptionalOffset + 16, kDataVirtualAddress);
  put64(image, kOptionalOffset + 56, kTextSize);
  put64(image, kOptionalOffset + 64, kDataSize);
  put64(image, kOptionalOffset + 80, kTextVirtualAddress);

  put_section(image, kTextHeader, ".text", kTextVirtualAddress, kTextSize,
              kTextOffset, kRelocationOffset, 1, kTextFlags);
  put_section(image, kDataHeader, ".data", kDataVirtualAddress, kDataSize,
              kDataOffset, 0, 0, kDataFlags);
  put_section(image, kLoaderHeader, ".loader", 0, kLoaderSize, kLoaderOffset,
              0, 0, kLoaderFlags);

  // .text has exactly one relocation against main symbol slot 0.
  put64(image, kRelocationOffset, kTextVirtualAddress);
  put32(image, kRelocationOffset + 8, 0);
  put8(image, kRelocationOffset + 12, 0x40);
  put8(image, kRelocationOffset + 13, 0x00);

  // ldhdr.
  put32(image, kLoaderOffset + 0, 2);
  put32(image, kLoaderOffset + 4, 1);
  put32(image, kLoaderOffset + 8, 1);
  put32(image, kLoaderOffset + 12, 6);
  put32(image, kLoaderOffset + 16, 1);
  put32(image, kLoaderOffset + 20, 4);
  put64(image, kLoaderOffset + 24, kLoaderImportOffset);
  put64(image, kLoaderOffset + 32, kLoaderStringOffset);
  put64(image, kLoaderOffset + 40, kLoaderSymbolOffset);
  put64(image, kLoaderOffset + 48, kLoaderRelocationOffset);

  // One ldsym. XCOFF64 loader symbols are 24 bytes and have no n_numaux field.
  put64(image, kLoaderOffset + kLoaderSymbolOffset, kTextVirtualAddress);
  put32(image, kLoaderOffset + kLoaderSymbolOffset + 8, 0);
  put16(image, kLoaderOffset + kLoaderSymbolOffset + 12, 1);
  put8(image, kLoaderOffset + kLoaderSymbolOffset + 14, 0x20);
  put8(image, kLoaderOffset + kLoaderSymbolOffset + 15, 2);
  put32(image, kLoaderOffset + kLoaderSymbolOffset + 16, 1);
  put32(image, kLoaderOffset + kLoaderSymbolOffset + 20, 0);

  // One ldrel: virtual address, type, section number, loader symbol index.
  put64(image, kLoaderOffset + kLoaderRelocationOffset, kTextVirtualAddress);
  put16(image, kLoaderOffset + kLoaderRelocationOffset + 8, 0);
  put16(image, kLoaderOffset + kLoaderRelocationOffset + 10, 1);
  put32(image, kLoaderOffset + kLoaderRelocationOffset + 12, 0);

  put8(image, kLoaderOffset + kLoaderImportOffset + 0, 'l');
  put8(image, kLoaderOffset + kLoaderImportOffset + 1, 'i');
  put8(image, kLoaderOffset + kLoaderImportOffset + 2, 'b');
  put8(image, kLoaderOffset + kLoaderImportOffset + 3, '.');
  put8(image, kLoaderOffset + kLoaderImportOffset + 4, 'a');
  put8(image, kLoaderOffset + kLoaderImportOffset + 5, 0);

  put8(image, kLoaderOffset + kLoaderStringOffset + 0, 's');
  put8(image, kLoaderOffset + kLoaderStringOffset + 1, 'y');
  put8(image, kLoaderOffset + kLoaderStringOffset + 2, 'm');
  put8(image, kLoaderOffset + kLoaderStringOffset + 3, 0);

  // Main symbol 0 is followed by one auxiliary slot.
  put64(image, kSymbolOffset, kTextVirtualAddress);
  put32(image, kSymbolOffset + 8, 4);
  put16(image, kSymbolOffset + 12, 1);
  put16(image, kSymbolOffset + 14, 0);
  put8(image, kSymbolOffset + 16, 2);
  put8(image, kSymbolOffset + 17, 1);
  put8(image, kSymbolOffset + xcoff64::kSymbolEntrySize + 16, 3);
  put8(image, kSymbolOffset + xcoff64::kSymbolEntrySize + 17, 0);

  // Main XCOFF string table starts with its own total byte length.
  put32(image, kStringOffset, static_cast<std::uint32_t>(kStringLength));
  put8(image, kStringOffset + 4, 'f');
  put8(image, kStringOffset + 5, 'o');
  put8(image, kStringOffset + 6, 'o');
  put8(image, kStringOffset + 7, 0);

  return image;
}

void report_failure(const std::string& test_name, const std::string& detail) {
  ++failures;
  std::cerr << "FAIL [" << test_name << "]: " << detail << '\n';
}

void expect_accepted(const std::string& test_name, const Bytes& image) {
  const xcoff64::Report report = xcoff64::analyze(image);
  if (!report.accepted()) {
    report_failure(test_name,
                   "expected acceptance, got " +
                       std::to_string(report.findings.size()) + " finding(s)");
    for (const auto& finding : report.findings) {
      std::cerr << "  " << xcoff64::to_string(finding.rule) << " at "
                << finding.file_offset << ": " << finding.message << '\n';
    }
  }
}

void expect_rule(const std::string& test_name, const Bytes& image,
                 xcoff64::Rule expected) {
  const xcoff64::Report report = xcoff64::analyze(image);
  if (!report.blocked()) {
    report_failure(test_name, "expected blocking findings, got acceptance");
    return;
  }
  if (!report.has_rule(expected)) {
    report_failure(test_name,
                   std::string("missing expected rule ") +
                       xcoff64::to_string(expected));
    for (const auto& finding : report.findings) {
      std::cerr << "  " << xcoff64::to_string(finding.rule) << " at "
                << finding.file_offset << ": " << finding.message << '\n';
    }
  }
}

void test_valid_image_accepted() {
  expect_accepted("valid XCOFF64", make_valid_image());
}

void test_auxiliary_overrun() {
  Bytes image = make_valid_image();
  put8(image, kSymbolOffset + 17, 4);
  expect_rule("n_numaux overrun", image, xcoff64::Rule::SymbolAuxOverrun);
}

void test_relocation_hits_auxiliary_slot() {
  Bytes image = make_valid_image();
  put32(image, kRelocationOffset + 8, 1);
  expect_rule("relocation hits auxiliary slot", image,
              xcoff64::Rule::RelocationHitsAuxSymbol);
}

void test_loader_table_overlap() {
  Bytes image = make_valid_image();
  put64(image, kLoaderOffset + 32, kLoaderImportOffset);
  expect_rule(".loader table overlap", image,
              xcoff64::Rule::LoaderTableOverlap);
}

void test_loader_symbol_missing_terminator() {
  Bytes image = make_valid_image();
  put8(image, kLoaderOffset + kLoaderStringOffset + 3, 'X');
  expect_rule("loader symbol string missing NUL", image,
              xcoff64::Rule::LoaderStringNotTerminated);
}

void test_loader_import_missing_terminator() {
  Bytes image = make_valid_image();
  put8(image, kLoaderOffset + kLoaderImportOffset + 5, 'X');
  expect_rule("loader import string missing NUL", image,
              xcoff64::Rule::LoaderStringNotTerminated);
}

void test_virtual_overlap() {
  Bytes image = make_valid_image();
  put64(image, kDataHeader + 16, kTextVirtualAddress + 8);
  expect_rule("virtual section overlap", image,
              xcoff64::Rule::VirtualSectionOverlap);
}

void test_writable_executable_section() {
  Bytes image = make_valid_image();
  put32(image, kDataHeader + 64, kTextFlags | kDataFlags);
  expect_rule("W+X section", image,
              xcoff64::Rule::WritableExecutableSection);
}

void test_invalid_symbol_section_index() {
  Bytes image = make_valid_image();
  put16(image, kSymbolOffset + 12, 4);
  expect_rule("invalid symbol section index", image,
              xcoff64::Rule::InvalidSectionIndex);
}

void test_physical_section_overlap() {
  Bytes image = make_valid_image();
  put64(image, kDataHeader + 32, kTextOffset);
  expect_rule("physical section overlap", image,
              xcoff64::Rule::PhysicalOverlap);
}

void test_symbol_table_offset_overflow() {
  Bytes image = make_valid_image();
  put64(image, 8, UINT64_MAX);
  expect_rule("symbol table 64-bit overflow", image,
              xcoff64::Rule::ArithmeticOverflow);
}

void test_truncated_prefixes_blocked() {
  const Bytes full = make_valid_image();
  for (std::size_t length = 0; length < full.size(); ++length) {
    Bytes truncated(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(length));
    const xcoff64::Report report = xcoff64::analyze(truncated);
    if (report.accepted()) {
      report_failure("truncated prefix",
                     "prefix of length " + std::to_string(length) +
                         " was incorrectly accepted");
      return;
    }
  }
  const xcoff64::Report null_report = xcoff64::analyze(nullptr, 0);
  if (null_report.accepted()) {
    report_failure("null empty input", "null empty input was accepted");
  }
}

}  // namespace

int main() {
  test_valid_image_accepted();
  test_auxiliary_overrun();
  test_relocation_hits_auxiliary_slot();
  test_loader_table_overlap();
  test_loader_symbol_missing_terminator();
  test_loader_import_missing_terminator();
  test_virtual_overlap();
  test_writable_executable_section();
  test_invalid_symbol_section_index();
  test_physical_section_overlap();
  test_symbol_table_offset_overflow();
  test_truncated_prefixes_blocked();

  if (failures != 0) {
    std::cerr << failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all XCOFF64 analyzer tests passed\n";
  return 0;
}
