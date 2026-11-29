#include "pe_import_audit/pe_import_audit.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using pe_import_audit::AuditPolicy;
using pe_import_audit::ByteView;
using pe_import_audit::ErrorCode;

int failures = 0;

void check(bool condition, const char* expression, const char* test,
           int line) {
  if (!condition) {
    std::cerr << test << ':' << line << ": check failed: " << expression
              << '\n';
    ++failures;
  }
}

void checkError(const pe_import_audit::AuditError& error,
                ErrorCode expected, const char* test, int line) {
  if (error.code != expected) {
    std::cerr << test << ':' << line << ": expected error code "
              << static_cast<unsigned int>(expected) << ", got "
              << static_cast<unsigned int>(error.code) << " (" << error.message
              << ")\n";
    ++failures;
  }
}

#define CHECK_CONDITION(condition) \
  check((condition), #condition, __func__, __LINE__)
#define CHECK_ERROR(error, expected) \
  checkError((error), (expected), __func__, __LINE__)

constexpr std::uint32_t kHeaderSize = 0x200U;
constexpr std::uint32_t kSectionRva = 0x1000U;
constexpr std::uint32_t kSectionRawSize = 0x1000U;
constexpr std::uint64_t kPeOffset = 0x80U;
constexpr std::uint64_t kOptionalOffset = kPeOffset + 4U + 20U;

class PeImage {
 public:
  explicit PeImage(bool pe32plus)
      : pe32plus_(pe32plus), bytes_(kHeaderSize + kSectionRawSize, 0U) {
    buildHeaders();
  }

  [[nodiscard]] std::vector<std::uint8_t>& bytes() noexcept { return bytes_; }
  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept {
    return bytes_;
  }
  [[nodiscard]] bool pe32plus() const noexcept { return pe32plus_; }

  [[nodiscard]] std::uint64_t rvaOffset(std::uint32_t rva) const noexcept {
    return static_cast<std::uint64_t>(kHeaderSize) +
           (static_cast<std::uint64_t>(rva) - kSectionRva);
  }

  [[nodiscard]] std::uint64_t sectionHeaderOffset() const noexcept {
    return kOptionalOffset + (pe32plus_ ? 0xF0U : 0xE0U);
  }

  void writeU16(std::uint64_t offset, std::uint16_t value) {
    const std::size_t index = static_cast<std::size_t>(offset);
    bytes_[index] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes_[index + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  }

  void writeU32(std::uint64_t offset, std::uint32_t value) {
    const std::size_t index = static_cast<std::size_t>(offset);
    bytes_[index] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes_[index + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes_[index + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes_[index + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
  }

  void writeU64(std::uint64_t offset, std::uint64_t value) {
    writeU32(offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    writeU32(offset + 4U, static_cast<std::uint32_t>(value >> 32U));
  }

  void writeBytes(std::uint64_t offset, const std::string& text) {
    const std::size_t index = static_cast<std::size_t>(offset);
    for (std::size_t position = 0; position < text.size(); ++position) {
      bytes_[index + position] =
          static_cast<std::uint8_t>(text[position]);
    }
  }

  void writeCStringAtRva(std::uint32_t rva, const std::string& text) {
    writeBytes(rvaOffset(rva), text);
    bytes_[static_cast<std::size_t>(rvaOffset(rva) + text.size())] = 0U;
  }

  void writeThunk(std::uint32_t rva, std::uint32_t index,
                  std::uint64_t value) {
    if (pe32plus_) {
      writeU64(rvaOffset(rva) + static_cast<std::uint64_t>(index) * 8U,
               value);
    } else {
      writeU32(rvaOffset(rva) + static_cast<std::uint64_t>(index) * 4U,
               static_cast<std::uint32_t>(value));
    }
  }

  void setSectionRawSize(std::uint32_t size) {
    writeU32(sectionHeaderOffset() + 16U, size);
  }

  void setSizeOfImage(std::uint32_t size) {
    writeU32(kOptionalOffset + 56U, size);
  }

  void setDataDirectory(std::uint32_t index, std::uint32_t rva,
                        std::uint32_t size) {
    const std::uint64_t directory_start =
        kOptionalOffset + (pe32plus_ ? 112U : 96U);
    writeU32(directory_start + static_cast<std::uint64_t>(index) * 8U, rva);
    writeU32(directory_start + static_cast<std::uint64_t>(index) * 8U + 4U,
             size);
  }

  void addOverlappingSecondSection(std::uint32_t virtual_address,
                                   std::uint32_t raw_offset) {
    writeU16(kPeOffset + 4U + 2U, 2U);
    const std::uint64_t second = sectionHeaderOffset() + 40U;
    writeBytes(second, ".evil");
    writeU32(second + 8U, 0x100U);
    writeU32(second + 12U, virtual_address);
    writeU32(second + 16U, 0x100U);
    writeU32(second + 20U, raw_offset);
    writeU32(second + 36U, 0x40000040U);
  }

 private:
  void buildHeaders() {
    writeU16(0U, 0x5A4DU);
    writeU32(0x3CU, static_cast<std::uint32_t>(kPeOffset));
    writeU32(kPeOffset, 0x00004550U);

    const std::uint64_t file_header = kPeOffset + 4U;
    writeU16(file_header, pe32plus_ ? 0x8664U : 0x014CU);
    writeU16(file_header + 2U, 1U);
    writeU16(file_header + 16U, pe32plus_ ? 0x00F0U : 0x00E0U);
    writeU16(file_header + 18U, 0x0102U);

    writeU16(kOptionalOffset, pe32plus_ ? 0x020BU : 0x010BU);
    writeU32(kOptionalOffset + 16U, kSectionRva);
    writeU32(kOptionalOffset + 20U, kSectionRva);
    if (pe32plus_) {
      writeU64(kOptionalOffset + 24U, 0x0000000140000000ULL);
      writeU32(kOptionalOffset + 108U, 16U);
    } else {
      writeU32(kOptionalOffset + 24U, kSectionRva);
      writeU32(kOptionalOffset + 28U, 0x00400000U);
      writeU32(kOptionalOffset + 92U, 16U);
    }
    writeU32(kOptionalOffset + 32U, 0x1000U);
    writeU32(kOptionalOffset + 36U, 0x200U);
    writeU32(kOptionalOffset + 56U, 0x2000U);
    writeU32(kOptionalOffset + 60U, kHeaderSize);
    writeU16(kOptionalOffset + 68U, 3U);

    const std::uint64_t section = sectionHeaderOffset();
    writeBytes(section, ".idata");
    writeU32(section + 8U, kSectionRawSize);
    writeU32(section + 12U, kSectionRva);
    writeU32(section + 16U, kSectionRawSize);
    writeU32(section + 20U, kHeaderSize);
    writeU32(section + 36U, 0x40000040U);
  }

  bool pe32plus_ = false;
  std::vector<std::uint8_t> bytes_;
};

[[nodiscard]] ByteView viewOf(const std::vector<std::uint8_t>& bytes) {
  return ByteView(bytes.data(), bytes.size());
}

[[nodiscard]] std::uint64_t ordinalFlag(bool pe32plus) noexcept {
  return pe32plus ? 0x8000000000000000ULL : 0x80000000ULL;
}

[[nodiscard]] PeImage makeImportImage(bool pe32plus) {
  PeImage image(pe32plus);
  constexpr std::uint32_t descriptor_rva = 0x1000U;
  constexpr std::uint32_t dll_one_rva = 0x1040U;
  constexpr std::uint32_t dll_two_rva = 0x1060U;
  constexpr std::uint32_t ilt_one_rva = 0x1080U;
  constexpr std::uint32_t iat_one_rva = 0x10A0U;
  constexpr std::uint32_t ilt_two_rva = 0x10C0U;
  constexpr std::uint32_t iat_two_rva = 0x10E0U;
  constexpr std::uint32_t name_one_rva = 0x1100U;
  constexpr std::uint32_t name_two_rva = 0x1140U;

  image.setDataDirectory(1U, descriptor_rva, 60U);
  image.writeCStringAtRva(dll_one_rva, "KERNEL32.dll");
  image.writeCStringAtRva(dll_two_rva, "USER32.dll");

  image.writeU32(image.rvaOffset(descriptor_rva), ilt_one_rva);
  image.writeU32(image.rvaOffset(descriptor_rva) + 12U, dll_one_rva);
  image.writeU32(image.rvaOffset(descriptor_rva) + 16U, iat_one_rva);

  image.writeU32(image.rvaOffset(descriptor_rva + 20U), ilt_two_rva);
  image.writeU32(image.rvaOffset(descriptor_rva + 20U) + 12U, dll_two_rva);
  image.writeU32(image.rvaOffset(descriptor_rva + 20U) + 16U, iat_two_rva);

  image.writeU16(image.rvaOffset(name_one_rva), 0x0007U);
  image.writeCStringAtRva(name_one_rva + 2U, "Sleep");
  image.writeU16(image.rvaOffset(name_two_rva), 0x0003U);
  image.writeCStringAtRva(name_two_rva + 2U, "MessageBoxA");

  image.writeThunk(ilt_one_rva, 0U, name_one_rva);
  image.writeThunk(iat_one_rva, 0U, name_one_rva);
  image.writeThunk(ilt_one_rva, 1U, ordinalFlag(pe32plus) | 1U);
  image.writeThunk(iat_one_rva, 1U, ordinalFlag(pe32plus) | 1U);
  image.writeThunk(ilt_one_rva, 2U, 0U);
  image.writeThunk(iat_one_rva, 2U, 0U);

  image.writeThunk(ilt_two_rva, 0U, name_two_rva);
  image.writeThunk(iat_two_rva, 0U, name_two_rva);
  image.writeThunk(ilt_two_rva, 1U, 0U);
  image.writeThunk(iat_two_rva, 1U, 0U);
  return image;
}

[[nodiscard]] PeImage makeSingleImportImage(const std::string& dll_name,
                                            const std::string& symbol_name) {
  PeImage image(false);
  constexpr std::uint32_t descriptor_rva = 0x1000U;
  constexpr std::uint32_t dll_rva = 0x1040U;
  constexpr std::uint32_t ilt_rva = 0x1080U;
  constexpr std::uint32_t iat_rva = 0x10A0U;
  constexpr std::uint32_t by_name_rva = 0x1100U;

  image.setDataDirectory(1U, descriptor_rva, 40U);
  image.writeCStringAtRva(dll_rva, dll_name);
  image.writeU32(image.rvaOffset(descriptor_rva), ilt_rva);
  image.writeU32(image.rvaOffset(descriptor_rva) + 12U, dll_rva);
  image.writeU32(image.rvaOffset(descriptor_rva) + 16U, iat_rva);

  image.writeU16(image.rvaOffset(by_name_rva), 0U);
  image.writeCStringAtRva(by_name_rva + 2U, symbol_name);
  image.writeThunk(ilt_rva, 0U, by_name_rva);
  image.writeThunk(iat_rva, 0U, by_name_rva);
  image.writeThunk(ilt_rva, 1U, 0U);
  image.writeThunk(iat_rva, 1U, 0U);
  return image;
}

struct ExportSpec {
  std::string name;
  bool forwarder = false;
  std::string target;
  std::uint32_t direct_rva = 0x1300U;
};

[[nodiscard]] PeImage makeExportImage(const std::string& dll_name,
                                      const std::vector<ExportSpec>& specs) {
  PeImage image(false);
  constexpr std::uint32_t export_rva = 0x1000U;
  constexpr std::uint32_t export_size = 0x200U;
  constexpr std::uint32_t dll_name_rva = 0x1030U;
  constexpr std::uint32_t functions_rva = 0x1050U;
  constexpr std::uint32_t names_rva = 0x1070U;
  constexpr std::uint32_t ordinals_rva = 0x1090U;
  constexpr std::uint32_t symbol_names_rva = 0x10B0U;
  constexpr std::uint32_t forwarders_rva = 0x1140U;
  constexpr std::uint32_t direct_code_rva = 0x1300U;

  const std::uint32_t function_count =
      static_cast<std::uint32_t>(specs.size());
  std::uint32_t name_count = 0U;
  for (const ExportSpec& spec : specs) {
    if (!spec.name.empty()) {
      ++name_count;
    }
  }

  image.setDataDirectory(0U, export_rva, export_size);
  image.writeU32(image.rvaOffset(export_rva) + 12U, dll_name_rva);
  image.writeU32(image.rvaOffset(export_rva) + 16U, 1U);
  image.writeU32(image.rvaOffset(export_rva) + 20U, function_count);
  image.writeU32(image.rvaOffset(export_rva) + 24U, name_count);
  image.writeU32(image.rvaOffset(export_rva) + 28U, functions_rva);
  image.writeU32(image.rvaOffset(export_rva) + 32U, names_rva);
  image.writeU32(image.rvaOffset(export_rva) + 36U, ordinals_rva);
  image.writeCStringAtRva(dll_name_rva, dll_name);
  image.bytes()[static_cast<std::size_t>(image.rvaOffset(direct_code_rva))] =
      0xC3U;

  std::uint32_t symbol_cursor = symbol_names_rva;
  std::uint32_t forwarder_cursor = forwarders_rva;
  std::uint32_t name_index = 0U;
  for (std::uint32_t index = 0; index < function_count; ++index) {
    const ExportSpec& spec = specs[index];
    std::uint32_t function_rva = spec.direct_rva;
    if (spec.forwarder) {
      function_rva = forwarder_cursor;
      image.writeCStringAtRva(forwarder_cursor, spec.target);
      forwarder_cursor +=
          static_cast<std::uint32_t>(spec.target.size()) + 1U;
    }
    image.writeU32(image.rvaOffset(functions_rva) +
                       static_cast<std::uint64_t>(index) * 4U,
                   function_rva);
    if (!spec.name.empty()) {
      image.writeU32(image.rvaOffset(names_rva) +
                         static_cast<std::uint64_t>(name_index) * 4U,
                     symbol_cursor);
      image.writeU16(image.rvaOffset(ordinals_rva) +
                         static_cast<std::uint64_t>(name_index) * 2U,
                     static_cast<std::uint16_t>(index));
      image.writeCStringAtRva(symbol_cursor, spec.name);
      symbol_cursor +=
          static_cast<std::uint32_t>(spec.name.size()) + 1U;
      ++name_index;
    }
  }
  return image;
}

void testValidPe32AndPe32PlusImports() {
  for (const bool pe32plus : {false, true}) {
    PeImage image = makeImportImage(pe32plus);
    const auto audit = pe_import_audit::audit_imports(viewOf(image.bytes()));
    CHECK_CONDITION(audit.ok());
    CHECK_CONDITION(audit.pe32plus == pe32plus);
    CHECK_CONDITION(audit.dlls.size() == 2U);
    if (audit.dlls.size() != 2U) {
      continue;
    }
    CHECK_CONDITION(audit.dlls[0].name == "KERNEL32.dll");
    CHECK_CONDITION(audit.dlls[0].symbols.size() == 2U);
    CHECK_CONDITION(audit.dlls[1].name == "USER32.dll");
    CHECK_CONDITION(audit.dlls[1].symbols.size() == 1U);
    if (audit.dlls[0].symbols.size() == 2U) {
      CHECK_CONDITION(audit.dlls[0].symbols[0].kind ==
                      pe_import_audit::ImportKind::ByName);
      CHECK_CONDITION(audit.dlls[0].symbols[0].name == "Sleep");
      CHECK_CONDITION(audit.dlls[0].symbols[1].kind ==
                      pe_import_audit::ImportKind::ByOrdinal);
      CHECK_CONDITION(audit.dlls[0].symbols[1].ordinal == 1U);
    }
  }
}

void testIltIatValueAndCountMismatch() {
  PeImage value_image = makeImportImage(false);
  value_image.writeU32(value_image.rvaOffset(0x10A0U), 0x1140U);
  const auto value_audit =
      pe_import_audit::audit_imports(viewOf(value_image.bytes()));
  CHECK_ERROR(value_audit.error, ErrorCode::ThunkValueMismatch);

  PeImage count_image = makeImportImage(false);
  count_image.writeU32(count_image.rvaOffset(0x10A4U), 0U);
  const auto count_audit =
      pe_import_audit::audit_imports(viewOf(count_image.bytes()));
  CHECK_ERROR(count_audit.error, ErrorCode::ThunkCountMismatch);

  PeImage overlap_image = makeImportImage(false);
  overlap_image.writeU32(overlap_image.rvaOffset(0x1014U), 0x1080U);
  overlap_image.writeU32(overlap_image.rvaOffset(0x1014U) + 16U, 0x10A0U);
  const auto overlap_audit =
      pe_import_audit::audit_imports(viewOf(overlap_image.bytes()));
  CHECK_ERROR(overlap_audit.error, ErrorCode::IatOverlap);
}

void testDirectoryAndDescriptorBoundaries() {
  PeImage no_directory = makeImportImage(false);
  no_directory.writeU32(kOptionalOffset + 92U, 1U);
  const auto no_directory_audit =
      pe_import_audit::audit_imports(viewOf(no_directory.bytes()));
  CHECK_ERROR(no_directory_audit.error, ErrorCode::ImportDirectoryInvalid);

  PeImage unterminated = makeImportImage(false);
  unterminated.setDataDirectory(1U, 0x1000U, 40U);
  const auto unterminated_audit =
      pe_import_audit::audit_imports(viewOf(unterminated.bytes()));
  CHECK_ERROR(unterminated_audit.error, ErrorCode::ImportDirectoryUnterminated);
}

void testOrdinalBoundsAndReservedBits() {
  for (const bool pe32plus : {false, true}) {
    PeImage zero_image = makeImportImage(pe32plus);
    zero_image.writeThunk(0x1080U, 1U, ordinalFlag(pe32plus));
    zero_image.writeThunk(0x10A0U, 1U, ordinalFlag(pe32plus));
    const auto zero_audit =
        pe_import_audit::audit_imports(viewOf(zero_image.bytes()));
    CHECK_ERROR(zero_audit.error, ErrorCode::InvalidOrdinal);

    PeImage high_image = makeImportImage(pe32plus);
    const std::uint64_t hidden =
        pe32plus ? (1ULL << 40U) : (1ULL << 16U);
    high_image.writeThunk(0x1080U, 1U,
                          ordinalFlag(pe32plus) | hidden | 1U);
    high_image.writeThunk(0x10A0U, 1U,
                          ordinalFlag(pe32plus) | hidden | 1U);
    const auto high_audit =
        pe_import_audit::audit_imports(viewOf(high_image.bytes()));
    CHECK_ERROR(high_audit.error, ErrorCode::OrdinalReservedBits);
  }
}

void testImportByNameCrossesSectionEnd() {
  PeImage image = makeImportImage(false);
  constexpr std::uint32_t truncated_rva = 0x1FF0U;
  image.writeU16(image.rvaOffset(truncated_rva), 0U);
  for (std::uint32_t index = 2U; index < 16U; ++index) {
    image.bytes()[static_cast<std::size_t>(
        image.rvaOffset(truncated_rva) + index)] = static_cast<std::uint8_t>('A');
  }
  image.writeThunk(0x1080U, 0U, truncated_rva);
  image.writeThunk(0x10A0U, 0U, truncated_rva);
  const auto audit = pe_import_audit::audit_imports(viewOf(image.bytes()));
  CHECK_ERROR(audit.error, ErrorCode::ImportNameUnterminated);
}

void testDllPathTraversalAndDuplicateNames() {
  PeImage traversal_image = makeImportImage(false);
  traversal_image.writeCStringAtRva(0x1180U, "..\\evil.dll");
  traversal_image.writeU32(
      traversal_image.rvaOffset(0x1000U) + 12U, 0x1180U);
  const auto traversal_audit =
      pe_import_audit::audit_imports(viewOf(traversal_image.bytes()));
  CHECK_ERROR(traversal_audit.error, ErrorCode::DllNamePathTraversal);

  PeImage duplicate_image = makeImportImage(false);
  duplicate_image.writeCStringAtRva(0x1060U, "kernel32.DLL");
  const auto duplicate_audit =
      pe_import_audit::audit_imports(viewOf(duplicate_image.bytes()));
  CHECK_ERROR(duplicate_audit.error, ErrorCode::DuplicateDllName);
}

void testRvaSectionHoleAndSectionOverlap() {
  PeImage hole_image = makeImportImage(false);
  hole_image.setSectionRawSize(0x800U);
  hole_image.writeU32(hole_image.rvaOffset(0x1000U), 0x1900U);
  const auto hole_audit =
      pe_import_audit::audit_imports(viewOf(hole_image.bytes()));
  CHECK_ERROR(hole_audit.error, ErrorCode::InvalidIltPointer);

  PeImage virtual_overlap = makeImportImage(false);
  virtual_overlap.addOverlappingSecondSection(0x1000U, 0x400U);
  const auto virtual_audit =
      pe_import_audit::audit_imports(viewOf(virtual_overlap.bytes()));
  CHECK_ERROR(virtual_audit.error, ErrorCode::SectionVirtualOverlap);

  PeImage physical_overlap = makeImportImage(false);
  physical_overlap.setSizeOfImage(0x3000U);
  physical_overlap.addOverlappingSecondSection(0x2000U, 0x400U);
  const auto physical_audit =
      pe_import_audit::audit_imports(viewOf(physical_overlap.bytes()));
  CHECK_ERROR(physical_audit.error, ErrorCode::SectionPhysicalOverlap);
}

void testForwarderSingleHopAndMultiHopLimit() {
  PeImage target_image =
      makeExportImage("C.dll", {ExportSpec{"Target", false, "", 0x1300U}});
  PeImage forward_image = makeExportImage(
      "B.dll", {ExportSpec{"Forwarded", true, "C.dll.Target", 0U}});
  const auto target_audit =
      pe_import_audit::parse_export_table(viewOf(target_image.bytes()));
  const auto forward_audit =
      pe_import_audit::parse_export_table(viewOf(forward_image.bytes()));
  CHECK_CONDITION(target_audit.ok());
  CHECK_CONDITION(forward_audit.ok());
  if (!target_audit.ok() || !forward_audit.ok()) {
    return;
  }
  CHECK_CONDITION(forward_audit.module.symbols.size() == 1U);
  CHECK_CONDITION(forward_audit.module.symbols[0].is_forwarder);

  PeImage import_image = makeSingleImportImage("B.dll", "Forwarded");
  const auto imports = pe_import_audit::audit_imports(viewOf(import_image.bytes()));
  CHECK_CONDITION(imports.ok());
  if (!imports.ok()) {
    return;
  }
  const std::vector<pe_import_audit::ExportModule> modules{
      forward_audit.module, target_audit.module};
  const auto chain = pe_import_audit::audit_forwarders(imports, modules);
  CHECK_CONDITION(chain.ok());
  CHECK_CONDITION(chain.chains.size() == 1U);
  if (chain.chains.size() == 1U) {
    CHECK_CONDITION(chain.chains[0].resolved);
    CHECK_CONDITION(chain.chains[0].steps.size() == 2U);
    CHECK_CONDITION(chain.chains[0].steps[0].is_forwarder);
    CHECK_CONDITION(!chain.chains[0].steps[1].is_forwarder);
  }

  PeImage middle_image = makeExportImage(
      "B.dll", {ExportSpec{"Forwarded", true, "C.dll.Target", 0U}});
  PeImage top_image = makeExportImage(
      "A.dll", {ExportSpec{"Entry", true, "B.dll.Forwarded", 0U}});
  const auto middle_audit =
      pe_import_audit::parse_export_table(viewOf(middle_image.bytes()));
  const auto top_audit =
      pe_import_audit::parse_export_table(viewOf(top_image.bytes()));
  PeImage top_import = makeSingleImportImage("A.dll", "Entry");
  const auto top_imports =
      pe_import_audit::audit_imports(viewOf(top_import.bytes()));
  CHECK_CONDITION(middle_audit.ok() && top_audit.ok() && top_imports.ok());
  if (middle_audit.ok() && top_audit.ok() && top_imports.ok()) {
    AuditPolicy policy;
    policy.max_forward_hops = 1U;
    const std::vector<pe_import_audit::ExportModule> limited_modules{
        top_audit.module, middle_audit.module, target_audit.module};
    const auto limited = pe_import_audit::audit_forwarders(
        top_imports, limited_modules, policy);
    CHECK_ERROR(limited.error, ErrorCode::ForwarderHopLimit);
  }
}

void testForwarderCycleDanglingAndInvalidPointers() {
  PeImage a_image = makeExportImage(
      "A.dll", {ExportSpec{"Foo", true, "B.dll.Bar", 0U}});
  PeImage b_image = makeExportImage(
      "B.dll", {ExportSpec{"Bar", true, "A.dll.Foo", 0U}});
  const auto a_audit =
      pe_import_audit::parse_export_table(viewOf(a_image.bytes()));
  const auto b_audit =
      pe_import_audit::parse_export_table(viewOf(b_image.bytes()));
  CHECK_CONDITION(a_audit.ok() && b_audit.ok());
  PeImage cycle_import = makeSingleImportImage("A.dll", "Foo");
  const auto cycle_imports =
      pe_import_audit::audit_imports(viewOf(cycle_import.bytes()));
  CHECK_CONDITION(cycle_imports.ok());
  if (a_audit.ok() && b_audit.ok() && cycle_imports.ok()) {
    const std::vector<pe_import_audit::ExportModule> cycle_modules{
        a_audit.module, b_audit.module};
    const auto cycle = pe_import_audit::audit_forwarders(
        cycle_imports, cycle_modules);
    CHECK_ERROR(cycle.error, ErrorCode::ForwarderCycle);
  }

  PeImage self_image = makeExportImage(
      "Self.dll", {ExportSpec{"Loop", true, "Self.dll.Loop", 0U}});
  const auto self_audit =
      pe_import_audit::parse_export_table(viewOf(self_image.bytes()));
  PeImage self_import = makeSingleImportImage("Self.dll", "Loop");
  const auto self_imports =
      pe_import_audit::audit_imports(viewOf(self_import.bytes()));
  CHECK_CONDITION(self_audit.ok() && self_imports.ok());
  if (self_audit.ok() && self_imports.ok()) {
    const std::vector<pe_import_audit::ExportModule> self_modules{
        self_audit.module};
    const auto self_cycle = pe_import_audit::audit_forwarders(
        self_imports, self_modules);
    CHECK_ERROR(self_cycle.error, ErrorCode::ForwarderCycle);
  }

  PeImage dangling_target = makeExportImage(
      "B.dll", {ExportSpec{"Bar", true, "Missing.dll.Target", 0U}});
  const auto dangling_audit =
      pe_import_audit::parse_export_table(viewOf(dangling_target.bytes()));
  PeImage dangling_import = makeSingleImportImage("B.dll", "Bar");
  const auto dangling_imports =
      pe_import_audit::audit_imports(viewOf(dangling_import.bytes()));
  CHECK_CONDITION(dangling_audit.ok() && dangling_imports.ok());
  if (dangling_audit.ok() && dangling_imports.ok()) {
    const std::vector<pe_import_audit::ExportModule> dangling_modules{
        dangling_audit.module};
    const auto dangling = pe_import_audit::audit_forwarders(
        dangling_imports, dangling_modules);
    CHECK_ERROR(dangling.error, ErrorCode::ForwarderTargetNotFound);
  }

  PeImage illegal_pointer = makeExportImage(
      "Bad.dll", {ExportSpec{"Outside", false, "", 0x3000U}});
  const auto illegal_audit =
      pe_import_audit::parse_export_table(viewOf(illegal_pointer.bytes()));
  CHECK_ERROR(illegal_audit.error, ErrorCode::InvalidExportPointer);

  PeImage bad_syntax = makeExportImage(
      "Bad.dll", {ExportSpec{"Broken", true, "NoSeparator", 0U}});
  const auto bad_syntax_audit =
      pe_import_audit::parse_export_table(viewOf(bad_syntax.bytes()));
  CHECK_ERROR(bad_syntax_audit.error, ErrorCode::InvalidForwarderSyntax);

  PeImage bad_ordinal = makeExportImage(
      "Bad.dll", {ExportSpec{"Broken", true, "C.dll.#65536", 0U}});
  const auto bad_ordinal_audit =
      pe_import_audit::parse_export_table(viewOf(bad_ordinal.bytes()));
  CHECK_ERROR(bad_ordinal_audit.error, ErrorCode::InvalidForwarderOrdinal);

  PeImage unterminated = makeExportImage(
      "Bad.dll", {ExportSpec{"Broken", false, "", 0x1300U}});
  unterminated.writeU32(unterminated.rvaOffset(0x1050U), 0x11F0U);
  for (std::uint32_t index = 0U; index < 16U; ++index) {
    unterminated.bytes()[static_cast<std::size_t>(
        unterminated.rvaOffset(0x11F0U) + index)] =
        static_cast<std::uint8_t>('X');
  }
  const auto unterminated_audit =
      pe_import_audit::parse_export_table(viewOf(unterminated.bytes()));
  CHECK_ERROR(unterminated_audit.error, ErrorCode::ForwarderStringInvalid);
}

}  // namespace

int main() {
  testValidPe32AndPe32PlusImports();
  testIltIatValueAndCountMismatch();
  testDirectoryAndDescriptorBoundaries();
  testOrdinalBoundsAndReservedBits();
  testImportByNameCrossesSectionEnd();
  testDllPathTraversalAndDuplicateNames();
  testRvaSectionHoleAndSectionOverlap();
  testForwarderSingleHopAndMultiHopLimit();
  testForwarderCycleDanglingAndInvalidPointers();

  if (failures != 0) {
    std::cerr << failures << " test check(s) failed\n";
    return 1;
  }
  std::cout << "all pe_import_audit tests passed\n";
  return 0;
}
