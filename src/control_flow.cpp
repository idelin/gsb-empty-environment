#include "beam_detail.hpp"
#include "beam_audit/opcodes.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <queue>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

namespace beam_audit {
namespace {

constexpr std::uint32_t NO_FUNCTION = std::numeric_limits<std::uint32_t>::max();

struct Block {
  std::uint32_t id = 0;
  std::uint32_t label = 0;
  std::size_t start = 0;
  std::size_t end = 0;
  std::vector<std::uint32_t> successors;
};

struct Emitter {
  AuditReport& report;
  std::set<std::string> seen;

  explicit Emitter(AuditReport& audit_report) : report(audit_report) {}

  void error(const std::string& code, const std::string& message,
             std::uint64_t offset = static_cast<std::uint64_t>(-1),
             std::uint32_t label = 0) {
    std::ostringstream key;
    key << code << '|' << offset << '|' << label << '|' << message;
    if (seen.insert(key.str()).second) {
      add_diagnostic(report, Severity::Error, code, message, offset, label);
    }
  }
};

bool is_call_opcode(std::uint32_t opcode) {
  return opcode == op::CALL || opcode == op::CALL_LAST ||
         opcode == op::CALL_ONLY;
}

std::uint32_t label_operand(const Instruction& instruction, std::size_t index) {
  if (index >= instruction.operands.size() ||
      instruction.operands[index].tag != TermTag::Label ||
      instruction.operands[index].value > UINT32_MAX) {
    return 0;
  }
  return static_cast<std::uint32_t>(instruction.operands[index].value);
}

}  // namespace

void analyze_control_flow(AuditReport& report) {
  Emitter emitter(report);
  const std::size_t instruction_count = report.instructions.size();

  for (std::size_t i = 0; i < instruction_count; ++i) {
    const Instruction& instruction = report.instructions[i];
    if (instruction.opcode != op::LABEL) {
      continue;
    }
    if (instruction.operands.empty() ||
        instruction.operands[0].tag != TermTag::Label ||
        instruction.operands[0].value == 0 ||
        instruction.operands[0].value > UINT32_MAX) {
      emitter.error("LABEL_OPERAND_INVALID",
                    "label instruction must encode a nonzero u32 label",
                    instruction.file_offset);
      continue;
    }
    const std::uint32_t label =
        static_cast<std::uint32_t>(instruction.operands[0].value);
    if (report.labels.count(label) != 0) {
      emitter.error("DUPLICATE_LABEL_DEFINITION",
                    "label " + std::to_string(label) + " is defined twice",
                    instruction.file_offset, label);
      continue;
    }
    report.labels.emplace(label, LabelInfo{label, i, instruction.code_offset,
                                          NO_FUNCTION});
  }

  std::vector<std::size_t> function_infos;
  for (std::size_t i = 0; i < instruction_count; ++i) {
    if (report.instructions[i].opcode == op::FUNC_INFO) {
      function_infos.push_back(i);
    }
  }

  std::vector<std::size_t> header_labels(function_infos.size(),
                                         std::numeric_limits<std::size_t>::max());
  std::vector<std::size_t> entry_labels(function_infos.size(),
                                         std::numeric_limits<std::size_t>::max());
  for (std::size_t k = 0; k < function_infos.size(); ++k) {
    const std::size_t fi = function_infos[k];
    const std::size_t previous_fi = k == 0 ? 0 : function_infos[k - 1] + 1;
    for (std::size_t i = fi; i-- > previous_fi;) {
      if (report.instructions[i].opcode == op::LABEL) {
        header_labels[k] = i;
        break;
      }
    }
    const std::size_t next_fi =
        k + 1 < function_infos.size() ? function_infos[k + 1] : instruction_count;
    for (std::size_t i = fi + 1; i < next_fi; ++i) {
      if (report.instructions[i].opcode == op::LABEL) {
        entry_labels[k] = i;
        break;
      }
    }
  }

  std::vector<std::uint32_t> instruction_function(instruction_count,
                                                 NO_FUNCTION);
  for (std::size_t k = 0; k < function_infos.size(); ++k) {
    const Instruction& info = report.instructions[function_infos[k]];
    FunctionInfo function;
    function.index = static_cast<std::uint32_t>(k);
    function.module_atom = static_cast<std::uint32_t>(
        info.operands.size() > 0 ? info.operands[0].value : 0);
    function.function_atom = static_cast<std::uint32_t>(
        info.operands.size() > 1 ? info.operands[1].value : 0);
    function.arity = static_cast<std::uint32_t>(
        info.operands.size() > 2 ? info.operands[2].value : 0);

    const std::size_t first = header_labels[k] == std::numeric_limits<
                                                  std::size_t>::max()
                                  ? function_infos[k]
                                  : header_labels[k];
    std::size_t last = instruction_count == 0 ? 0 : instruction_count - 1;
    if (k + 1 < function_infos.size()) {
      const std::size_t next_header =
          header_labels[k + 1] == std::numeric_limits<std::size_t>::max()
              ? function_infos[k + 1]
              : header_labels[k + 1];
      last = next_header == 0 ? 0 : next_header - 1;
    }
    function.first_instruction = first;
    function.last_instruction = last;

    auto label_at = [&](std::size_t index) -> std::uint32_t {
      if (index >= instruction_count) {
        return 0;
      }
      return label_operand(report.instructions[index], 0);
    };
    function.header_label = label_at(header_labels[k]);
    function.entry_label = label_at(entry_labels[k]);

    for (std::size_t i = first; i <= last && i < instruction_count; ++i) {
      instruction_function[i] = function.index;
      if (report.instructions[i].opcode == op::LABEL) {
        const std::uint32_t label = label_operand(report.instructions[i], 0);
        function.labels.push_back(label);
      }
    }
    std::sort(function.labels.begin(), function.labels.end());
    function.labels.erase(
        std::unique(function.labels.begin(), function.labels.end()),
        function.labels.end());
    report.functions.push_back(std::move(function));

    if (report.atoms.count != 0) {
      const FunctionInfo& stored = report.functions.back();
      if (stored.module_atom == 0 || stored.module_atom > report.atoms.count) {
        emitter.error("FUNC_INFO_MODULE_ATOM_OUT_OF_RANGE",
                      "func_info module atom index is outside the atom table",
                      info.file_offset);
      } else if (stored.module_atom != 1) {
        emitter.error("FUNC_INFO_MODULE_ATOM_NOT_FIRST",
                      "the first AtU8/Atom entry must be the module name",
                      info.file_offset);
      }
      if (stored.function_atom == 0 ||
          stored.function_atom > report.atoms.count) {
        emitter.error("FUNC_INFO_FUNCTION_ATOM_OUT_OF_RANGE",
                      "func_info function atom index is outside the atom table",
                      info.file_offset);
      }
    }
  }

  for (auto& [label, info] : report.labels) {
    if (info.instruction_index < instruction_count) {
      info.function_index = instruction_function[info.instruction_index];
    }
  }

  for (const ExportEntry& export_entry : report.exports) {
    const auto label_it = report.labels.find(export_entry.label);
    if (export_entry.label == 0 || label_it == report.labels.end()) {
      emitter.error("EXPORT_LABEL_UNDEFINED",
                    "ExpT export references label " +
                        std::to_string(export_entry.label) +
                        " but no label instruction defines it",
                    report.code ? report.code->bytecode_file_offset : 0,
                    export_entry.label);
      continue;
    }
    const LabelInfo& label_info = label_it->second;
    if (label_info.function_index == NO_FUNCTION ||
        label_info.function_index >= report.functions.size()) {
      emitter.error("EXPORT_LABEL_NOT_IN_FUNCTION",
                    "ExpT label " + std::to_string(export_entry.label) +
                        " is not associated with a func_info",
                    report.code ? report.code->bytecode_file_offset : 0,
                    export_entry.label);
      continue;
    }
    const FunctionInfo& function = report.functions[label_info.function_index];
    if (export_entry.function_atom != function.function_atom ||
        export_entry.arity != function.arity) {
      emitter.error("EXPORT_SIGNATURE_MISMATCH",
                    "ExpT {function,arity,label} does not match func_info at "
                    "the target label",
                    report.code ? report.code->bytecode_file_offset : 0,
                    export_entry.label);
    }
    if (export_entry.label != function.header_label &&
        export_entry.label != function.entry_label) {
      emitter.error("EXPORT_LABEL_NOT_FUNCTION_ENTRY",
                    "ExpT label " + std::to_string(export_entry.label) +
                        " is not a function entry label",
                    report.code ? report.code->bytecode_file_offset : 0,
                    export_entry.label);
    }
  }

  for (std::size_t i = 0; i < instruction_count; ++i) {
    const Instruction& instruction = report.instructions[i];
    if (instruction.opcode == op::LABEL) {
      continue;
    }

    for (const CompactTerm& operand : instruction.operands) {
      if (operand.tag != TermTag::Label || operand.value == 0 ||
          operand.value > UINT32_MAX) {
        continue;
      }
      const std::uint32_t target = static_cast<std::uint32_t>(operand.value);
      const auto label_it = report.labels.find(target);
      if (label_it == report.labels.end()) {
        emitter.error("CONTROL_LABEL_UNDEFINED",
                      "control instruction references undefined label " +
                          std::to_string(target),
                      instruction.file_offset, target);
        continue;
      }

      const std::uint32_t source_function = instruction_function[i];
      const std::uint32_t target_function = label_it->second.function_index;
      if (is_call_opcode(instruction.opcode)) {
        if (target_function == NO_FUNCTION ||
            target_function >= report.functions.size()) {
          emitter.error("CALL_TARGET_NOT_FUNCTION_ENTRY",
                        "local call target is not inside a known function",
                        instruction.file_offset, target);
        } else {
          const FunctionInfo& target_info = report.functions[target_function];
          if (target != target_info.header_label &&
              target != target_info.entry_label) {
            emitter.error("CALL_TARGET_NOT_FUNCTION_ENTRY",
                          "local call targets an internal label rather than a "
                          "function entry",
                          instruction.file_offset, target);
          }
        }
      } else if (source_function != target_function) {
        emitter.error("CROSS_FUNCTION_LABEL_JUMP",
                      "branch/fail label " + std::to_string(target) +
                          " belongs to another function",
                      instruction.file_offset, target);
      }
    }

    if (instruction.import_slot >= 0) {
      const auto slot = static_cast<std::size_t>(instruction.import_slot);
      if (slot >= report.imports.size()) {
        emitter.error("CALL_EXT_IMPORT_OUT_OF_RANGE",
                      "call_ext references ImpT slot " +
                          std::to_string(instruction.import_slot) +
                          " but the import table has " +
                          std::to_string(report.imports.size()) + " entries",
                      instruction.file_offset);
      }
    }
  }

  std::vector<Block> blocks;
  std::vector<std::uint32_t> block_of(instruction_count, NO_FUNCTION);
  for (const FunctionInfo& function : report.functions) {
    std::vector<std::size_t> leaders;
    for (std::size_t i = function.first_instruction;
         i <= function.last_instruction && i < instruction_count; ++i) {
      const bool is_leader =
          i == function.first_instruction ||
          report.instructions[i].opcode == op::LABEL ||
          (i > function.first_instruction &&
           report.instructions[i - 1].terminator);
      if (is_leader) {
        leaders.push_back(i);
      }
    }

    for (std::size_t li = 0; li < leaders.size(); ++li) {
      Block block;
      block.id = static_cast<std::uint32_t>(blocks.size());
      block.start = leaders[li];
      block.end = li + 1 < leaders.size()
                      ? leaders[li + 1] - 1
                      : std::min(function.last_instruction,
                                 instruction_count - 1);
      const Instruction& first = report.instructions[block.start];
      if (first.opcode == op::LABEL && !first.operands.empty()) {
        block.label = static_cast<std::uint32_t>(first.operands[0].value);
      }
      for (std::size_t i = block.start; i <= block.end; ++i) {
        block_of[i] = block.id;
      }
      blocks.push_back(std::move(block));
    }
  }

  for (Block& block : blocks) {
    const Instruction& last = report.instructions[block.end];
    auto add_successor = [&](std::size_t instruction_index) {
      if (instruction_index >= instruction_count) {
        return;
      }
      if (instruction_function[instruction_index] !=
          instruction_function[block.start]) {
        return;
      }
      const std::uint32_t successor = block_of[instruction_index];
      if (successor != NO_FUNCTION &&
          std::find(block.successors.begin(), block.successors.end(),
                    successor) == block.successors.end()) {
        block.successors.push_back(successor);
      }
    };

    if (last.opcode == op::JUMP && last.branch_label >= 0) {
      const auto it = report.labels.find(
          static_cast<std::uint32_t>(last.branch_label));
      if (it != report.labels.end()) {
        add_successor(it->second.instruction_index);
      }
    } else if (last.fail_label >= 0) {
      const auto it = report.labels.find(
          static_cast<std::uint32_t>(last.fail_label));
      if (it != report.labels.end()) {
        add_successor(it->second.instruction_index);
      }
      if (block.end + 1 < instruction_count &&
          instruction_function[block.end + 1] ==
              instruction_function[block.start]) {
        add_successor(block.end + 1);
      }
    } else if (!last.terminator && block.end + 1 < instruction_count &&
               instruction_function[block.end + 1] ==
                   instruction_function[block.start]) {
      add_successor(block.end + 1);
    }
  }

  std::map<std::uint32_t, std::set<std::int64_t>> entry_depths;
  std::set<std::pair<std::uint32_t, std::int64_t>> processed_states;
  std::queue<std::pair<std::uint32_t, std::int64_t>> worklist;
  std::size_t processed_state_count = 0;

  for (const FunctionInfo& function : report.functions) {
    const std::uint32_t entry_block =
        block_of[function.first_instruction];
    if (entry_block != NO_FUNCTION) {
      entry_depths[entry_block].insert(0);
      worklist.emplace(entry_block, 0);
    }
  }

  while (!worklist.empty()) {
    if (++processed_state_count > 20000) {
      emitter.error("CFG_STATE_LIMIT",
                    "control-flow depth analysis exceeded its state budget");
      break;
    }
    const auto [block_id, entry_depth] = worklist.front();
    worklist.pop();
    if (!processed_states.insert({block_id, entry_depth}).second) {
      continue;
    }
    if (block_id >= blocks.size()) {
      continue;
    }
    Block& block = blocks[block_id];
    std::int64_t depth = entry_depth;

    for (std::size_t i = block.start; i <= block.end; ++i) {
      const Instruction& instruction = report.instructions[i];
      for (std::uint32_t y_register : instruction.y_registers) {
        if (depth < 0 ||
            static_cast<std::uint64_t>(y_register) >=
                static_cast<std::uint64_t>(depth)) {
          emitter.error(
              "Y_REGISTER_OUT_OF_ALLOCATED_FRAME",
              "Y register y" + std::to_string(y_register) +
                  " is accessed while the tracked frame depth is " +
                  std::to_string(depth),
              instruction.file_offset);
        }
      }
      depth += instruction.stack_delta;
      if (depth < 0) {
        emitter.error("STACK_FRAME_UNDERFLOW",
                      "stack frame depth became negative after " +
                          instruction.mnemonic,
                      instruction.file_offset);
      }
    }

    for (std::uint32_t successor_id : block.successors) {
      if (successor_id >= blocks.size()) {
        continue;
      }
      std::set<std::int64_t>& depths = entry_depths[successor_id];
      if (!depths.empty() && !depths.count(depth)) {
        const Block& successor = blocks[successor_id];
        std::string previous;
        for (std::int64_t existing : depths) {
          if (!previous.empty()) {
            previous += ',';
          }
          previous += std::to_string(existing);
        }
        emitter.error(
            "STACK_DEPTH_MERGE_CONFLICT",
            "control-flow merge at label " +
                std::to_string(successor.label) + " receives frame depth " +
                std::to_string(depth) + " but previous paths reached depth " +
                previous,
            report.instructions[successor.start].file_offset,
            successor.label);
      }
      depths.insert(depth);
      if (processed_states.find({successor_id, depth}) ==
              processed_states.end() &&
          worklist.size() < 4096) {
        worklist.emplace(successor_id, depth);
      }
    }
  }

  report.blocks.reserve(blocks.size());
  for (const Block& block : blocks) {
    BasicBlockInfo info;
    info.block_id = block.id;
    info.label = block.label;
    info.first_instruction = block.start;
    info.last_instruction = block.end;
    info.successors = block.successors;
    const auto depths = entry_depths.find(block.id);
    if (depths != entry_depths.end()) {
      info.entry_depths.assign(depths->second.begin(), depths->second.end());
    }
    report.blocks.push_back(std::move(info));
  }

  report.control_flow_analyzed = true;
}

}  // namespace beam_audit
