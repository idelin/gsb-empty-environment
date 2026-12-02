#include "beam_detail.hpp"
#include "beam_audit/opcodes.hpp"

#include <algorithm>
#include <cstdint>

namespace beam_audit {
namespace {

struct OpSpec {
  std::uint32_t opcode;
  const char* name;
  std::uint8_t operand_count;
  int fail_operand = -1;
  int branch_operand = -1;
  int import_operand = -1;
  int deallocate_operand = -1;
  bool terminator = false;
  bool conditional = false;
};

const OpSpec* find_op_spec(std::uint32_t opcode) {
  static const OpSpec specs[] = {
      {op::LABEL, "label", 1},
      {op::FUNC_INFO, "func_info", 3},
      {op::INT_CODE_END, "int_code_end", 0},
      {op::CALL, "call", 2, -1, 1},
      {op::CALL_LAST, "call_last", 3, -1, 1, -1, 2, true},
      {op::CALL_ONLY, "call_only", 2, -1, 1, -1, -1, true},
      {op::CALL_EXT, "call_ext", 2, -1, -1, 1},
      {op::CALL_EXT_LAST, "call_ext_last", 3, -1, -1, 1, 2, true},
      {op::BIF0, "bif0", 1},
      {op::BIF1, "bif1", 4, 1, -1},
      {op::BIF2, "bif2", 5, 1, -1},
      {op::ALLOCATE, "allocate", 2},
      {op::ALLOCATE_ZERO, "allocate_zero", 2},
      {op::ALLOCATE_HEAP, "allocate_heap", 3},
      {op::ALLOCATE_HEAP_ZERO, "allocate_heap_zero", 3},
      {op::ALLOCATE_INIT, "allocate_init", 3},
      {op::DEALLOCATE, "deallocate", 1},
      {op::TRIM, "trim", 2},
      {op::RETURN, "return", 0, -1, -1, -1, -1, true},
      {op::THROW, "throw", 1, -1, -1, -1, -1, true},
      {op::ERROR, "error", 1, -1, -1, -1, -1, true},
      {op::BREAK, "break", 0, -1, -1, -1, -1, true},
      {op::LOOP_REC, "loop_rec", 2, 0, -1, -1, -1, true, true},
      {op::LOOP_REC_END, "loop_rec_end", 1},
      {op::WAIT, "wait", 1},
      {op::WAIT_TIMEOUT, "wait_timeout", 2},
      {op::TIMEOUT, "timeout", 1},
      {op::JUMP, "jump", 1, -1, 0, -1, -1, true},
      {op::SELECT_VAL, "select_val", 3},
      {op::SELECT_TUPLE_ARITY, "select_tuple_arity", 3},
      {op::MOVE, "move", 2},
      {op::TEST_IS_INTEGER, "is_integer", 2, 0, -1, -1, -1, true, true},
  };
  for (const OpSpec& spec : specs) {
    if (spec.opcode == opcode) {
      return &spec;
    }
  }
  return nullptr;
}

std::uint64_t operand_value(const Instruction& instruction, int index) {
  if (index < 0 ||
      static_cast<std::size_t>(index) >= instruction.operands.size()) {
    return 0;
  }
  return instruction.operands[static_cast<std::size_t>(index)].value;
}

void annotate_instruction(Instruction& instruction, const OpSpec& spec) {
  for (const CompactTerm& operand : instruction.operands) {
    if (operand.tag == TermTag::YRegister &&
        operand.value <= static_cast<std::uint64_t>(UINT32_MAX)) {
      instruction.y_registers.push_back(static_cast<std::uint32_t>(operand.value));
    }
  }

  instruction.terminator = spec.terminator;
  if (spec.fail_operand >= 0 &&
      static_cast<std::size_t>(spec.fail_operand) < instruction.operands.size()) {
    instruction.fail_label =
        static_cast<std::int64_t>(operand_value(instruction, spec.fail_operand));
    instruction.terminator = true;
  }
  if (spec.branch_operand >= 0 &&
      static_cast<std::size_t>(spec.branch_operand) < instruction.operands.size()) {
    instruction.branch_label =
        static_cast<std::int64_t>(operand_value(instruction, spec.branch_operand));
  }
  if (spec.import_operand >= 0 &&
      static_cast<std::size_t>(spec.import_operand) < instruction.operands.size()) {
    instruction.import_slot =
        static_cast<std::int64_t>(operand_value(instruction, spec.import_operand));
  }

  switch (instruction.opcode) {
    case op::ALLOCATE:
    case op::ALLOCATE_ZERO:
      instruction.stack_delta =
          static_cast<std::int64_t>(operand_value(instruction, 0));
      break;
    case op::DEALLOCATE:
      instruction.stack_delta =
          -static_cast<std::int64_t>(operand_value(instruction, 0));
      break;
    case op::TRIM:
      instruction.stack_delta =
          -static_cast<std::int64_t>(operand_value(instruction, 0));
      break;
    case op::CALL_LAST:
    case op::CALL_EXT_LAST:
      instruction.stack_delta =
          -static_cast<std::int64_t>(operand_value(instruction, 2));
      break;
    default:
      break;
  }
}

}  // namespace

void disassemble_code(AuditReport& report, const std::uint8_t* file_data,
                      std::size_t file_size, const AuditOptions& options) {
  const ChunkInfo* code_chunk = nullptr;
  for (const ChunkInfo& chunk : report.chunks) {
    if (chunk_id_equals(chunk, "Code")) {
      code_chunk = &chunk;
      break;
    }
  }
  if (code_chunk == nullptr) {
    return;
  }
  if (code_chunk->data_offset > static_cast<std::uint64_t>(file_size) ||
      static_cast<std::uint64_t>(code_chunk->declared_size) >
          static_cast<std::uint64_t>(file_size) - code_chunk->data_offset) {
    add_diagnostic(report, Severity::Error, "CODE_CHUNK_PAYLOAD_TRUNCATED",
                   "Code chunk payload is not fully present in the file",
                   code_chunk->data_offset);
    return;
  }

  const std::uint8_t* payload = file_data + code_chunk->data_offset;

  if (code_chunk->declared_size < 20) {
    add_diagnostic(report, Severity::Error, "CODE_HEADER_TRUNCATED",
                   "Code chunk header requires five u32 fields",
                   code_chunk->data_offset);
    return;
  }

  CodeHeader header;
  ByteReader header_reader(payload, code_chunk->declared_size);
  header.sub_size = header_reader.read_be_u32();
  header.instruction_set = header_reader.read_be_u32();
  header.max_opcode = header_reader.read_be_u32();
  header.label_count = header_reader.read_be_u32();
  header.function_count = header_reader.read_be_u32();

  if (header.instruction_set != 0) {
    add_diagnostic(report, Severity::Error, "CODE_UNSUPPORTED_INSTRUCTION_SET",
                   "only BEAM instruction set version 0 is supported",
                   code_chunk->data_offset + 4);
  }
  if (header.sub_size < 16) {
    add_diagnostic(report, Severity::Error, "CODE_SUB_SIZE_INVALID",
                   "Code header sub-size is smaller than the fixed fields",
                   code_chunk->data_offset);
    return;
  }

  const std::size_t header_bytes = 4U + static_cast<std::size_t>(header.sub_size);
  if (header_bytes > code_chunk->declared_size) {
    add_diagnostic(report, Severity::Error, "CODE_HEADER_SIZE_EXCEEDS_CHUNK",
                   "Code sub-size extends beyond the Code chunk",
                   code_chunk->data_offset);
    return;
  }
  header.bytecode_file_offset = code_chunk->data_offset + header_bytes;
  header.bytecode_size = code_chunk->declared_size - header_bytes;
  report.code = header;

  ByteReader reader(file_data + header.bytecode_file_offset,
                    header.bytecode_size);
  std::uint32_t function_info_count = 0;
  std::uint32_t highest_opcode = 0;

  while (!reader.at_end()) {
    const std::size_t code_offset = reader.position();
    const std::uint64_t file_offset = header.bytecode_file_offset + code_offset;
    const std::uint32_t opcode = reader.read_u8();
    highest_opcode = std::max(highest_opcode, opcode);

    const OpSpec* spec = find_op_spec(opcode);
    if (spec == nullptr) {
      add_diagnostic(report, Severity::Error, "CODE_UNKNOWN_OPCODE",
                     "unsupported or corrupted BEAM opcode " +
                         std::to_string(opcode),
                     file_offset);
      Instruction broken;
      broken.opcode = opcode;
      broken.mnemonic = "unknown_" + std::to_string(opcode);
      broken.code_offset = code_offset;
      broken.file_offset = file_offset;
      broken.length = reader.position() - code_offset;
      report.instructions.push_back(std::move(broken));
      break;
    }

    Instruction instruction;
    instruction.opcode = opcode;
    instruction.mnemonic = spec->name;
    instruction.code_offset = code_offset;
    instruction.file_offset = file_offset;

    try {
      for (std::uint8_t i = 0; i < spec->operand_count; ++i) {
        instruction.operands.push_back(
            read_compact_term(reader, options.max_compact_chain));
      }
    } catch (const BeamFormatError& error) {
      add_diagnostic(report, Severity::Error, "CODE_COMPACT_ENCODING_TRUNCATED",
                     std::string("invalid compact operand: ") + error.what(),
                     file_offset + error.offset());
      instruction.length = reader.position() - code_offset;
      report.instructions.push_back(std::move(instruction));
      break;
    }

    instruction.length = reader.position() - code_offset;
    annotate_instruction(instruction, *spec);
    if (opcode == op::FUNC_INFO) {
      ++function_info_count;
    }
    report.instructions.push_back(std::move(instruction));
  }

  if (header.function_count != function_info_count) {
    add_diagnostic(report, Severity::Error, "CODE_FUNCTION_COUNT_MISMATCH",
                   "Code header function count does not match func_info "
                   "instructions",
                   code_chunk->data_offset + 16);
  }
  if (header.max_opcode < highest_opcode) {
    add_diagnostic(report, Severity::Error, "CODE_MAX_OPCODE_MISMATCH",
                   "Code header max opcode is lower than an opcode in the stream",
                   code_chunk->data_offset + 12);
  }
  report.code_parsed = true;
}

}  // namespace beam_audit
