// SPDX-License-Identifier: MIT
//
// ehframe_safety: a dependency-free static analyzer for untrusted ELF64
// .eh_frame sections. It strictly parses CIE/FDE records, decodes DW_EH_PE
// pointer encodings, validates FDE code ranges against an executable segment
// and each other, and statically verifies DW_CFA unwind byte code.
#ifndef EHFRAME_SAFETY_EHFRAME_SAFETY_H_
#define EHFRAME_SAFETY_EHFRAME_SAFETY_H_
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace ehframe_safety {
// Architecture descriptor controlling the legal register-number range.
enum class Architecture {
  kX86_64,  // DWARF register numbers 0..16 (17 registers)
  kAArch64  // DWARF register numbers 0..95 (96 registers)
};
// Half-open virtual-address range [begin, end) of an executable segment.
struct ExecutableRange {
  uint64_t begin = 0;
  uint64_t end = 0;
};
// Every rejection performed by the analyzer has a stable, testable code.
enum class ErrorCode {
  kOk,
  kTruncatedRecord,        // a record extends past the end of the section
  kUnsupportedLength,      // reserved/illegal length prefix
  kUnknownVersion,         // CIE version is neither 1 nor 3
  kMalformedAugmentation,  // unterminated augmentation string / bad ordering
  kUnknownAugmentation,    // augmentation flag outside {z,R,L,P,S}
  kInvalidPointerEncoding, // DW_EH_PE value with reserved/illegal components
  kInvalidCiePointer,      // FDE CIE_pointer does not name a parsed CIE
  kInvalidCieOffset,       // back-computed CIE offset underflows the section
  kInvalidAddressSize,     // address_size / segment_selector_size unsupported
  kPcRangeOverflow,        // PC_begin + PC_range wraps the 64-bit address space
  kPcOutsideText,          // FDE code range is not fully inside .text
  kOverlappingFdeRanges,   // two FDEs cover the same code address
  kInvalidInstruction,     // unknown / malformed DW_CFA instruction
  kRegisterOutOfRange,     // register number exceeds the architecture limit
  kRestoreStateUnderflow,  // DW_CFA_restore_state without remember_state
  kStateStackOverflow,     // remember/restore stack exceeds configured depth
  kExpressionBlocked,      // expression policy forbids DW_CFA_*expression
  kExpressionJump,         // DW_OP_skip/bra with a backward target
  kExpressionStackOverflow,// expression evaluation stack exceeds depth limit
  kExpressionNotWhitelisted,// DW_OP opcode is not on the safe whitelist
  kExpressionTruncated,    // expression operand runs past its block/record
  kRecordNotConsumed,      // bytes remain after the record's declared body
  kTrailingData,           // non-zero bytes follow the length==0 terminator
  kLeb128TooLong           // ULEB128/SLEB128 exceeds 64 bits
};
struct Error {
  ErrorCode code = ErrorCode::kOk;
  // Byte offset inside the .eh_frame section where the problem was detected.
  uint64_t offset = 0;
  std::string message;
  explicit operator bool() const noexcept { return code != ErrorCode::kOk; }
};
// Decoded pointer-encoding fields (DW_EH_PE_*).
struct PointerEncoding {
  uint8_t raw = 0;
  uint8_t application = 0;  // high 4 bits (abs/pcrel/indirect/...)
  uint8_t format = 0;       // low 4 bits (uleb/udata/sdata/...)
  bool is_omit = false;
};
struct CieInfo {
  uint64_t offset = 0;             // section offset of the length prefix
  bool dwarf64 = false;
  uint8_t version = 0;
  std::string augmentation;
  uint64_t code_alignment_factor = 0;
  int64_t data_alignment_factor = 0;
  uint64_t return_address_register = 0;
  PointerEncoding fde_encoding;    // 'R' (defaults to DW_EH_PE_absptr)
  PointerEncoding lsda_encoding;   // 'L' (DW_EH_PE_omit when absent)
  PointerEncoding personality_encoding; // 'P'
  uint64_t personality = 0;        // decoded personality routine pointer
  bool has_augmentation_z = false;
  bool has_signal_frame_s = false;
  uint64_t instructions_offset = 0;
  uint64_t instructions_size = 0;
};
struct FdeInfo {
  uint64_t offset = 0;             // section offset of the length prefix
  bool dwarf64 = false;
  uint64_t cie_pointer = 0;        // raw CIE_id field
  uint64_t cie_offset = 0;         // section offset of the referenced CIE
  uint64_t pc_begin = 0;
  uint64_t pc_range = 0;
  uint64_t instructions_offset = 0;
  uint64_t instructions_size = 0;
};
struct Options {
  Architecture architecture = Architecture::kX86_64;
  // Executable virtual-address ranges that FDE code intervals must lie in.
  std::vector<ExecutableRange> executable_ranges;
  // Base address for DW_EH_PE_textrel/datarel encoded values.
  uint64_t text_base = 0;
  uint64_t data_base = 0;
  // When false (default) every DW_CFA_*expression is rejected outright.
  // When true only whitelisted, branch-free DW_OP sequences are accepted.
  bool allow_whitelisted_expressions = false;
  // Maximum remember_state nesting inside one CIE/FDE instruction stream.
  uint32_t max_remember_depth = 256;
  // Maximum DW_OP evaluation-stack depth inside one expression.
  uint32_t max_expression_stack = 64;
  // When true any byte after the length==0 terminator is an error.
  bool reject_trailing_data = true;
};
struct Report {
  std::vector<CieInfo> cies;
  std::vector<FdeInfo> fdes;
  Error error;
  explicit operator bool() const noexcept { return !error; }
};
// Analyze a raw .eh_frame section. Never throws: failures are reported through
// Report::error. The section bytes are not retained after the call returns.
Report AnalyzeEhFrame(const uint8_t* data, std::size_t size,
                      const Options& options);
// Human-readable name of an error code, e.g. for diagnostics and tests.
const char* ErrorCodeName(ErrorCode code) noexcept;
}  // namespace ehframe_safety
#endif  // EHFRAME_SAFETY_EHFRAME_SAFETY_H_
