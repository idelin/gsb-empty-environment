#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace beam_audit {

enum class Severity : std::uint8_t {
  Error,
  Warning,
};

struct AuditOptions {
  bool enforce_form_size = true;
  bool require_all_core_chunks = true;
  bool validate_utf8_atoms = true;
  std::uint64_t max_atom_count = 1'000'000;
  std::uint64_t max_table_rows = 10'000'000;
  std::size_t max_compact_chain = 64;
};

struct Diagnostic {
  Severity severity = Severity::Error;
  std::string code;
  std::string message;
  std::uint64_t file_offset = static_cast<std::uint64_t>(-1);
  std::uint32_t label = 0;
};

struct ChunkInfo {
  char id[4] = {'\0', '\0', '\0', '\0'};
  std::string id_text;
  std::uint64_t header_offset = 0;
  std::uint64_t data_offset = 0;
  std::uint32_t declared_size = 0;
  std::uint32_t padding = 0;
  std::uint64_t end_offset = 0;
};

struct AtomTable {
  std::string chunk_id;
  bool extended_length_encoding = false;
  std::uint32_t count = 0;
  // Index zero is unused; atom references are one-based in BEAM tables.
  std::vector<std::string> names{std::string{}};
};

struct ImportEntry {
  std::uint32_t module_atom = 0;
  std::uint32_t function_atom = 0;
  std::uint32_t arity = 0;
};

struct ExportEntry {
  std::uint32_t function_atom = 0;
  std::uint32_t arity = 0;
  std::uint32_t label = 0;
};

struct StringTable {
  std::vector<std::uint8_t> raw;
  std::vector<std::string> strings;
};

struct LiteralEntry {
  std::uint32_t size = 0;
  std::vector<std::uint8_t> term_bytes;
};

struct LiteralTable {
  std::vector<std::uint8_t> raw;
  std::uint32_t prefix = 0;
  bool compressed = true;
  std::uint32_t count = 0;
  std::vector<LiteralEntry> literals;
};

struct CodeHeader {
  std::uint32_t sub_size = 0;
  std::uint32_t instruction_set = 0;
  std::uint32_t max_opcode = 0;
  std::uint32_t label_count = 0;
  std::uint32_t function_count = 0;
  std::uint64_t bytecode_file_offset = 0;
  std::size_t bytecode_size = 0;
};

enum class TermTag : std::uint8_t {
  Literal = 0,
  Integer = 1,
  Atom = 2,
  XRegister = 3,
  YRegister = 4,
  Label = 5,
  Character = 6,
  Extended = 7,
};

struct CompactTerm {
  TermTag tag = TermTag::Literal;
  std::uint64_t value = 0;
  std::int64_t signed_value = 0;
  bool has_signed_value = false;
  std::size_t encoded_size = 0;
  std::uint8_t extended_kind = 0;
  std::vector<CompactTerm> children;

  std::string tag_name() const;
  std::string to_string() const;
};

struct Instruction {
  std::uint32_t opcode = 0;
  std::string mnemonic;
  std::size_t code_offset = 0;
  std::uint64_t file_offset = 0;
  std::size_t length = 0;
  std::vector<CompactTerm> operands;

  std::int64_t branch_label = -1;
  std::int64_t fail_label = -1;
  std::int64_t import_slot = -1;
  std::vector<std::int64_t> label_targets;
  std::vector<std::uint32_t> y_registers;
  std::int64_t stack_delta = 0;
  bool terminator = false;
};

struct FunctionInfo {
  std::uint32_t index = 0;
  std::uint32_t module_atom = 0;
  std::uint32_t function_atom = 0;
  std::uint32_t arity = 0;
  std::uint32_t header_label = 0;
  std::uint32_t entry_label = 0;
  std::size_t first_instruction = 0;
  std::size_t last_instruction = 0;
  std::vector<std::uint32_t> labels;
};

struct LabelInfo {
  std::uint32_t label = 0;
  std::size_t instruction_index = 0;
  std::size_t code_offset = 0;
  std::uint32_t function_index = 0;
};

struct BasicBlockInfo {
  std::uint32_t block_id = 0;
  std::uint32_t label = 0;
  std::size_t first_instruction = 0;
  std::size_t last_instruction = 0;
  std::vector<std::uint32_t> successors;
  std::vector<std::int64_t> entry_depths;
};

struct AuditReport {
  std::vector<Diagnostic> diagnostics;
  std::vector<ChunkInfo> chunks;
  AtomTable atoms;
  std::vector<ImportEntry> imports;
  std::vector<ExportEntry> exports;
  StringTable strings;
  LiteralTable literals;
  std::optional<CodeHeader> code;
  std::vector<Instruction> instructions;
  std::vector<FunctionInfo> functions;
  std::map<std::uint32_t, LabelInfo> labels;
  std::vector<BasicBlockInfo> blocks;

  bool container_parsed = false;
  bool tables_parsed = false;
  bool code_parsed = false;
  bool control_flow_analyzed = false;

  bool clean() const;
  bool has_error_code(const std::string& code) const;
  std::size_t error_count() const;
  std::string atom_name(std::uint32_t index) const;
};

AuditReport audit_bytes(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options = {});
AuditReport audit_vector(const std::vector<std::uint8_t>& data,
                        const AuditOptions& options = {});
AuditReport audit_file(const std::string& path,
                      const AuditOptions& options = {});

std::string diagnostic_text(const Diagnostic& diagnostic);
std::string render_report_text(const AuditReport& report);
std::string render_disassembly(const AuditReport& report);
const char* severity_name(Severity severity);

}  // namespace beam_audit
