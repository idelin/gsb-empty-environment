#pragma once

#include "beam_audit/beam_audit.hpp"
#include "beam_audit/opcodes.hpp"

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>

namespace beam_audit_test {

using beam_audit::ExportEntry;
using beam_audit::ImportEntry;
using beam_audit::TermTag;

inline void append_u8(std::vector<std::uint8_t>& out, std::uint8_t value) {
  out.push_back(value);
}

inline void append_u32_be(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline void append_u64_be(std::vector<std::uint8_t>& out, std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

inline void append_bytes(std::vector<std::uint8_t>& out,
                         const std::vector<std::uint8_t>& bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

inline void append_string(std::vector<std::uint8_t>& out,
                         const std::string& value) {
  out.insert(out.end(), value.begin(), value.end());
}

inline std::vector<std::uint8_t> compact_term(TermTag tag,
                                               std::uint64_t value) {
  const auto tag_bits = static_cast<std::uint8_t>(tag);
  if (value < 16U) {
    return {static_cast<std::uint8_t>((value << 4) | tag_bits)};
  }
  if (value < 2048U) {
    return {
        static_cast<std::uint8_t>(((value >> 8) << 5) | 0x08U | tag_bits),
        static_cast<std::uint8_t>(value & 0xFFU)};
  }

  std::vector<std::uint8_t> big_endian;
  std::uint64_t remaining = value;
  while (remaining != 0) {
    big_endian.push_back(static_cast<std::uint8_t>(remaining & 0xFFU));
    remaining >>= 8;
  }
  std::reverse(big_endian.begin(), big_endian.end());
  if (big_endian.size() <= 8) {
    const auto length_field =
        static_cast<unsigned>(big_endian.size() - 2U);
    std::vector<std::uint8_t> result{
        static_cast<std::uint8_t>((length_field << 5) | 0x18U |
                                  static_cast<unsigned>(tag_bits))};
    append_bytes(result, big_endian);
    return result;
  }

  std::vector<std::uint8_t> result{
      static_cast<std::uint8_t>(0xF8U | tag_bits),
      static_cast<std::uint8_t>(big_endian.size())};
  append_bytes(result, big_endian);
  return result;
}

inline std::vector<std::uint8_t> term_x(std::uint32_t index) {
  return compact_term(TermTag::XRegister, index);
}

inline std::vector<std::uint8_t> term_y(std::uint32_t index) {
  return compact_term(TermTag::YRegister, index);
}

inline std::vector<std::uint8_t> term_label(std::uint32_t label) {
  return compact_term(TermTag::Label, label);
}

inline std::vector<std::uint8_t> term_atom(std::uint32_t atom_index) {
  return compact_term(TermTag::Atom, atom_index);
}

inline std::vector<std::uint8_t> term_integer(std::uint64_t value) {
  return compact_term(TermTag::Integer, value);
}

inline std::vector<std::uint8_t> term_unsigned(std::uint64_t value) {
  return compact_term(TermTag::Literal, value);
}

template <typename... Operands>
inline std::vector<std::uint8_t> instruction(std::uint32_t opcode,
                                             const Operands&... operands) {
  std::vector<std::uint8_t> result{static_cast<std::uint8_t>(opcode)};
  (append_bytes(result, operands), ...);
  return result;
}

inline std::vector<std::uint8_t> label_instruction(std::uint32_t label) {
  return instruction(beam_audit::op::LABEL, term_label(label));
}

inline std::vector<std::uint8_t> func_info_instruction(
    std::uint32_t module_atom, std::uint32_t function_atom,
    std::uint32_t arity) {
  return instruction(beam_audit::op::FUNC_INFO, term_atom(module_atom),
                     term_atom(function_atom), term_integer(arity));
}

inline std::vector<std::uint8_t> allocate_instruction(std::uint32_t slots,
                                                       std::uint32_t live) {
  return instruction(beam_audit::op::ALLOCATE, term_integer(slots),
                     term_integer(live));
}

inline std::vector<std::uint8_t> allocate_zero_instruction(
    std::uint32_t slots, std::uint32_t live) {
  return instruction(beam_audit::op::ALLOCATE_ZERO, term_integer(slots),
                     term_integer(live));
}

inline std::vector<std::uint8_t> deallocate_instruction(std::uint32_t slots) {
  return instruction(beam_audit::op::DEALLOCATE, term_integer(slots));
}

inline std::vector<std::uint8_t> trim_instruction(std::uint32_t removed,
                                                   std::uint32_t remaining) {
  return instruction(beam_audit::op::TRIM, term_integer(removed),
                     term_integer(remaining));
}

inline std::vector<std::uint8_t> move_instruction(
    const std::vector<std::uint8_t>& source,
    const std::vector<std::uint8_t>& destination) {
  return instruction(beam_audit::op::MOVE, source, destination);
}

inline std::vector<std::uint8_t> jump_instruction(std::uint32_t label) {
  return instruction(beam_audit::op::JUMP, term_label(label));
}

inline std::vector<std::uint8_t> bif2_instruction(
    std::uint32_t bif_index, std::uint32_t fail_label,
    std::uint32_t source_one, std::uint32_t source_two,
    std::uint32_t destination) {
  return instruction(beam_audit::op::BIF2, term_integer(bif_index),
                     term_label(fail_label), term_x(source_one),
                     term_x(source_two), term_x(destination));
}

inline std::vector<std::uint8_t> call_ext_instruction(std::uint32_t arity,
                                                      std::uint32_t import_slot) {
  return instruction(beam_audit::op::CALL_EXT, term_integer(arity),
                     term_unsigned(import_slot));
}

inline std::vector<std::uint8_t> return_instruction() {
  return {static_cast<std::uint8_t>(beam_audit::op::RETURN)};
}

inline std::vector<std::uint8_t> int_code_end_instruction() {
  return {static_cast<std::uint8_t>(beam_audit::op::INT_CODE_END)};
}

inline std::vector<std::uint8_t> atom_chunk_payload(
    const std::vector<std::string>& names, bool extended_compact_lengths) {
  std::vector<std::uint8_t> payload;
  if (extended_compact_lengths) {
    append_u32_be(payload, static_cast<std::uint32_t>(0U - names.size()));
    for (const std::string& name : names) {
      append_bytes(payload, compact_term(TermTag::Literal, name.size()));
      append_string(payload, name);
    }
  } else {
    append_u32_be(payload, static_cast<std::uint32_t>(names.size()));
    for (const std::string& name : names) {
      if (name.size() > 0xFFU) {
        throw std::invalid_argument("legacy atom length must fit in one byte");
      }
      append_u8(payload, static_cast<std::uint8_t>(name.size()));
      append_string(payload, name);
    }
  }
  return payload;
}

inline std::vector<std::uint8_t> import_chunk_payload(
    const std::vector<ImportEntry>& imports) {
  std::vector<std::uint8_t> payload;
  append_u32_be(payload, static_cast<std::uint32_t>(imports.size()));
  for (const ImportEntry& entry : imports) {
    append_u32_be(payload, entry.module_atom);
    append_u32_be(payload, entry.function_atom);
    append_u32_be(payload, entry.arity);
  }
  return payload;
}

inline std::vector<std::uint8_t> export_chunk_payload(
    const std::vector<ExportEntry>& exports) {
  std::vector<std::uint8_t> payload;
  append_u32_be(payload, static_cast<std::uint32_t>(exports.size()));
  for (const ExportEntry& entry : exports) {
    append_u32_be(payload, entry.function_atom);
    append_u32_be(payload, entry.arity);
    append_u32_be(payload, entry.label);
  }
  return payload;
}

inline std::vector<std::uint8_t> code_chunk_payload(
    const std::vector<std::uint8_t>& bytecode, std::uint32_t max_opcode,
    std::uint32_t label_count, std::uint32_t function_count,
    std::uint32_t sub_size = 16) {
  std::vector<std::uint8_t> payload;
  append_u32_be(payload, sub_size);
  append_u32_be(payload, 0);
  append_u32_be(payload, max_opcode);
  append_u32_be(payload, label_count);
  append_u32_be(payload, function_count);
  append_bytes(payload, bytecode);
  return payload;
}

class BeamFileBuilder {
 public:
  void add_chunk(const std::string& id,
                 const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> chunk;
    append_string(chunk, id);
    append_u32_be(chunk, static_cast<std::uint32_t>(payload.size()));
    append_bytes(chunk, payload);
    const std::uint32_t padding =
        (4U - (static_cast<std::uint32_t>(payload.size()) & 3U)) & 3U;
    for (std::uint32_t i = 0; i < padding; ++i) {
      append_u8(chunk, 0);
    }
    chunks_.push_back(std::move(chunk));
  }

  std::vector<std::uint8_t> build() const {
    std::size_t chunk_bytes = 0;
    for (const auto& chunk : chunks_) {
      chunk_bytes += chunk.size();
    }
    std::vector<std::uint8_t> file;
    append_string(file, "FOR1");
    append_u32_be(file, static_cast<std::uint32_t>(4 + chunk_bytes));
    append_string(file, "BEAM");
    for (const auto& chunk : chunks_) {
      append_bytes(file, chunk);
    }
    return file;
  }

 private:
  std::vector<std::vector<std::uint8_t>> chunks_;
};

}  // namespace beam_audit_test
