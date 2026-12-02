#include "beam_audit/beam_audit.hpp"
#include "beam_detail.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>

namespace beam_audit {

const char* severity_name(Severity severity) {
  return severity == Severity::Error ? "ERROR" : "WARNING";
}

std::string diagnostic_text(const Diagnostic& diagnostic) {
  std::ostringstream out;
  out << '[' << severity_name(diagnostic.severity) << "] "
      << diagnostic.code << ": " << diagnostic.message;
  if (diagnostic.file_offset != static_cast<std::uint64_t>(-1)) {
    out << " (offset=0x" << std::hex << diagnostic.file_offset << std::dec
        << ')';
  }
  if (diagnostic.label != 0) {
    out << " (label=" << diagnostic.label << ')';
  }
  return out.str();
}

std::string render_report_text(const AuditReport& report) {
  std::ostringstream out;
  out << "BEAM audit: " << report.chunks.size() << " chunks, "
      << report.atoms.count << " atoms, " << report.imports.size()
      << " imports, " << report.exports.size() << " exports, "
      << report.instructions.size() << " instructions, "
      << report.functions.size() << " functions\n";
  for (const ChunkInfo& chunk : report.chunks) {
    out << "  " << chunk.id_text << " offset=0x" << std::hex
        << chunk.header_offset << " size=" << std::dec
        << chunk.declared_size << " padding=" << chunk.padding << '\n';
  }
  for (const Diagnostic& diagnostic : report.diagnostics) {
    out << diagnostic_text(diagnostic) << '\n';
  }
  out << (report.clean() ? "RESULT: ACCEPTED\n" : "RESULT: REJECTED\n");
  return out.str();
}

std::string render_disassembly(const AuditReport& report) {
  std::ostringstream out;
  if (report.code.has_value()) {
    const CodeHeader& header = *report.code;
    out << "Code header: sub_size=" << header.sub_size
        << " instruction_set=" << header.instruction_set
        << " max_opcode=" << header.max_opcode
        << " labels=" << header.label_count
        << " functions=" << header.function_count << '\n';
  }

  for (const FunctionInfo& function : report.functions) {
    out << "\nfunction #" << function.index << " atom="
        << function.module_atom << '/' << function.function_atom << ':'
        << function.arity << " header_label=" << function.header_label
        << " entry_label=" << function.entry_label << '\n';
  }

  out << "\ncode_offset  file_offset  length  opcode  mnemonic  operands\n";
  for (const Instruction& instruction : report.instructions) {
    out << "0x" << std::hex << std::setw(6) << std::setfill('0')
        << instruction.code_offset << " 0x" << std::setw(8)
        << instruction.file_offset << std::dec << "  "
        << instruction.length << "      " << instruction.opcode << "      "
        << instruction.mnemonic;
    for (const CompactTerm& operand : instruction.operands) {
      out << ' ' << operand.to_string();
    }
    out << '\n';
  }
  return out.str();
}

AuditReport audit_bytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options) {
  AuditReport report;
  try {
    parse_iff_container(report, data, size, options);
    parse_chunk_tables(report, data, size, options);
    disassemble_code(report, data, size, options);
    analyze_control_flow(report);
  } catch (const std::exception& error) {
    add_diagnostic(report, Severity::Error, "AUDIT_INTERNAL_EXCEPTION",
                   std::string("audit pipeline failed: ") + error.what());
  }
  return report;
}

AuditReport audit_vector(const std::vector<std::uint8_t>& data,
                         const AuditOptions& options) {
  return audit_bytes(data.empty() ? nullptr : data.data(), data.size(),
                     options);
}

AuditReport audit_file(const std::string& path, const AuditOptions& options) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    AuditReport report;
    add_diagnostic(report, Severity::Error, "AUDIT_FILE_OPEN_FAILED",
                   "cannot open BEAM file: " + path);
    return report;
  }
  const std::streamoff length = file.tellg();
  if (length < 0) {
    AuditReport report;
    add_diagnostic(report, Severity::Error, "AUDIT_FILE_SIZE_FAILED",
                   "cannot determine BEAM file size: " + path);
    return report;
  }
  file.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
  if (!data.empty() &&
      !file.read(reinterpret_cast<char*>(data.data()), length)) {
    AuditReport report;
    add_diagnostic(report, Severity::Error, "AUDIT_FILE_READ_FAILED",
                   "cannot read complete BEAM file: " + path);
    return report;
  }
  return audit_vector(data, options);
}

}  // namespace beam_audit
