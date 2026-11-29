#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pe_import_audit {

struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  constexpr ByteView() noexcept = default;
  constexpr ByteView(const std::uint8_t* bytes, std::size_t length) noexcept
      : data(bytes), size(length) {}
};

enum class ErrorCode : std::uint16_t {
  None = 0,
  InvalidImage,
  ImageTooSmall,
  InvalidDosMagic,
  InvalidPeOffset,
  InvalidPeSignature,
  InvalidFileHeader,
  InvalidOptionalHeader,
  UnsupportedOptionalHeader,
  InvalidDataDirectories,
  InvalidSectionTable,
  TooManySections,
  SectionWrap,
  SectionOutOfFile,
  SectionVirtualOverlap,
  SectionPhysicalOverlap,
  SectionOverlapsHeaders,
  InvalidSizeOfImage,
  RvaUnmapped,
  RvaInSectionHole,
  ImportDirectoryInvalid,
  ImportDescriptorTruncated,
  ImportDirectoryUnterminated,
  TooManyImportDescriptors,
  InvalidDllName,
  EmptyDllName,
  DllNamePathTraversal,
  DllNameDriveLetter,
  DllNameInvalidChar,
  DuplicateDllName,
  InvalidIltPointer,
  InvalidIatPointer,
  UnterminatedThunkTable,
  TooManyThunks,
  ThunkCountMismatch,
  ThunkValueMismatch,
  InvalidOrdinal,
  OrdinalReservedBits,
  InvalidImportByNamePointer,
  ImportByNameTruncated,
  ImportNameUnterminated,
  EmptyImportName,
  ImportNameInvalidChar,
  ImportNameTooLong,
  IatOverlap,
  IatMetadataOverlap,
  ExportDirectoryMissing,
  ExportDirectoryInvalid,
  InvalidExportTable,
  ExportNameInvalid,
  DuplicateExportName,
  InvalidExportPointer,
  ForwarderStringInvalid,
  InvalidForwarderSyntax,
  InvalidForwarderOrdinal,
  DuplicateExportModule,
  DuplicateExportOrdinal,
  ForwarderTargetNotFound,
  ForwarderCycle,
  ForwarderHopLimit
};

struct AuditError {
  ErrorCode code = ErrorCode::None;
  std::string message;
  std::string dll;
  std::string symbol;
  std::uint64_t rva = 0;
  std::uint64_t file_offset = 0;

  [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::None; }
  explicit operator bool() const noexcept { return ok(); }
};

struct AuditPolicy {
  std::uint32_t max_forward_hops = 32;
  std::uint32_t max_name_bytes = 4096;
  std::uint32_t max_sections = 96;
  std::uint32_t max_import_descriptors = 4096;
  std::uint32_t max_thunks_per_dll = 65536;
  std::uint32_t max_export_functions = 1048576;
  bool allow_space_in_symbols = false;
};

enum class ImportKind : std::uint8_t { ByName = 0, ByOrdinal = 1 };

struct ImportedSymbol {
  ImportKind kind = ImportKind::ByName;
  std::uint16_t hint = 0;
  std::uint16_t ordinal = 0;
  std::uint32_t name_rva = 0;
  std::string name;
  std::uint64_t ilt_value = 0;
  std::uint64_t iat_value = 0;
  std::uint64_t ilt_file_offset = 0;
  std::uint64_t iat_file_offset = 0;
};

struct ImportedDll {
  std::string name;
  std::uint32_t descriptor_rva = 0;
  std::uint32_t name_rva = 0;
  std::uint32_t ilt_rva = 0;
  std::uint32_t iat_rva = 0;
  std::uint32_t ilt_size = 0;
  std::uint32_t iat_size = 0;
  std::vector<ImportedSymbol> symbols;
};

struct ImportAudit {
  AuditError error;
  bool pe32plus = false;
  std::vector<ImportedDll> dlls;

  [[nodiscard]] bool ok() const noexcept { return error.ok(); }
};

struct ExportSymbol {
  std::string name;
  std::uint16_t ordinal = 0;
  std::uint32_t function_rva = 0;
  bool is_forwarder = false;
  std::string forwarder;
};

struct ExportModule {
  std::string dll_name;
  std::vector<ExportSymbol> symbols;
};

struct ExportAudit {
  AuditError error;
  ExportModule module;

  [[nodiscard]] bool ok() const noexcept { return error.ok(); }
};

struct ForwardStep {
  std::string dll;
  std::string requested_symbol;
  bool requested_by_ordinal = false;
  std::uint16_t requested_ordinal = 0;
  std::uint16_t export_ordinal = 0;
  std::string export_name;
  bool is_forwarder = false;
  std::string forwarder_expression;
};

struct ForwardChain {
  std::string imported_dll;
  std::string imported_symbol;
  bool imported_by_ordinal = false;
  std::uint16_t imported_ordinal = 0;
  std::vector<ForwardStep> steps;
  bool resolved = false;
};

struct ForwardAudit {
  AuditError error;
  std::vector<ForwardChain> chains;

  [[nodiscard]] bool ok() const noexcept { return error.ok(); }
};

[[nodiscard]] ImportAudit audit_imports(
    ByteView image, const AuditPolicy& policy = AuditPolicy{});

[[nodiscard]] ExportAudit parse_export_table(
    ByteView image, const AuditPolicy& policy = AuditPolicy{});

[[nodiscard]] ForwardAudit audit_forwarders(
    const ImportAudit& imports, const std::vector<ExportModule>& modules,
    const AuditPolicy& policy = AuditPolicy{});

}  // namespace pe_import_audit
