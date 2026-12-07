// ljbcscan - static vulnerability scanner for LuaJIT 2.x binary bytecode dumps.
//
// Pure C++17 standard library. The scanner parses the raw stream that starts
// with the LuaJIT dump magic bytes 0x1B 'L' 'J' and statically validates every
// prototype body, ULEB128/ULEB128_33 encoding, constant table, instruction
// operand reference and biased jump target. It never executes the bytecode.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ljbcscan {

// Structured alert codes. The numeric values are part of the ABI of this
// library; the stable textual names are returned by code_name().
enum class Code : uint32_t {
  None = 0,

  // Header / stream level.
  BadMagic = 1,            // stream does not start with 0x1B 'L' 'J'
  TruncatedHeader = 2,    // header (magic/version/flags) is incomplete
  BadVersion = 3,         // unsupported bytecode version
  BadFlags = 4,            // unknown / reserved flag bits set
  TruncatedStream = 5,    // unexpected EOF while decoding a structure
  TrailingData = 6,       // bytes remain after the root prototype

  // ULEB128 / ULEB128_33 decoding.
  UlebTooLong = 10,        // encoding runs past the supported byte count
  UlebOverflow = 11,       // value / shift exceeds the target width
  UlebNonCanonical = 12,  // overlong or redundant (non-minimal) encoding

  // Prototype table lengths.
  CountInvalid = 20,      // a declared count is semantically invalid (e.g. sizebc == 0)
  LengthProductOverflow = 21, // count * stride overflows the 32-bit table byte size

  // Prototype nesting stack.
  ProtoDepthLimit = 30,    // nested KGC_CHILD depth exceeds configured limit (bomb)
  TooManyProtos = 31,      // total prototype count exceeds configured limit
  ProtoStackUnderflow = 32, // pop without a matching push (stack guard)
  ProtoStackResidual = 33, // prototypes still on the stack when the stream ends

  // Instruction validation.
  BadOpcode = 40,          // opcode byte is outside the known LuaJIT 2.x set
  RegisterOutOfRange = 41, // A/B/C/D register slot >= prototype framesize
  UpvalueOutOfRange = 42,  // upvalue index >= prototype sizeuv
  ConstIndexOutOfRange = 43, // constant index >= sizekn or sizekgc
  JumpOutOfRange = 44,     // biased JMP/FORL/ITERL target leaves the code array
  JumpTargetInvalid = 45,  // jump target points at an unknown instruction opcode
  DebugInfoTruncated = 46 // non-stripped debug tail is incomplete
};

enum class Severity : uint8_t {
  Info = 0,
  Warning = 1,
  Error = 2
};

// One structured alert. All offsets are byte offsets into the scanned stream.
struct Finding {
  Code code = Code::None;
  Severity severity = Severity::Error;

  std::string code_name;   // e.g. "REGISTER_OUT_OF_RANGE"
  std::string message;     // human readable description

  uint64_t offset = 0;     // stream offset associated with the alert
  uint32_t proto_depth = 0; // nesting depth of the owning prototype (root = 0)
  std::string proto_path;  // e.g. "root/kgc[2].child/kgc[0].child"

  uint32_t pc = UINT32_MAX; // instruction index (0-based) when applicable
  uint32_t instruction = 0;  // raw 32-bit instruction word (host decoded order)
  std::string operand;      // e.g. "A", "D", "C"

  uint64_t actual = 0;      // offending observed value
  uint64_t limit = 0;       // bound that was violated
  std::string table;        // "register" | "uv" | "knum" | "kgc" | "code"

  std::string toJson() const;
  std::string toString() const;
};

struct HeaderInfo {
  uint8_t version = 0;
  uint8_t flags = 0;
  bool big_endian = false;   // BCDUMP_F_BE (0x01)
  bool stripped = false;     // BCDUMP_F_STRIP (0x02)
  bool ffi = false;          // BCDUMP_F_FFI (0x04)
  bool fr2 = false;          // BCDUMP_F_FR2 (0x08) dual-slot frame layout
  std::string chunkname;     // present for non-stripped dumps
  size_t header_bytes = 0;   // bytes consumed by magic/version/flags/chunkname
};

struct ProtoRecord {
  uint32_t depth = 0;
  std::string path;
  uint64_t body_offset = 0;  // offset of the first count ULEB
  uint64_t body_end = 0;     // offset just past the last body byte

  uint32_t numparams = 0;
  uint32_t framesize = 0;
  uint32_t sizeuv = 0;
  uint32_t sizekgc = 0;
  uint32_t sizekn = 0;
  uint32_t sizebc = 0;
  uint32_t child_protos = 0; // KGC_CHILD entries directly owned
};

struct ScanOptions {
  // Maximum KGC_CHILD nesting depth (root prototype is depth 0). A payload
  // trying to nest deeper is reported as ProtoDepthLimit instead of blowing
  // the host stack.
  uint32_t max_proto_depth = 256;

  // Maximum total number of prototype bodies accepted in one scan (bomb guard
  // for wide KGC child forests).
  uint64_t max_proto_count = 100000;

  // Reject non-minimal / redundant ULEB128 encodings (e.g. 0x80 0x00).
  bool strict_canonical_uleb = true;

  // Declared table byte products (count * stride) above this many bytes are
  // treated as length-product overflow attacks even if the input buffer is
  // large enough to contain them. Defaults to 256 MiB.
  uint64_t max_declared_table_bytes = 256ull * 1024ull * 1024ull;
};

struct ScanReport {
  bool parsed = false;       // header was accepted and a root body was walked
  bool aborted = false;      // a fatal structural alert stopped the walk

  HeaderInfo header;
  std::vector<Finding> findings;
  std::vector<ProtoRecord> protos;

  uint64_t input_size = 0;
  uint64_t bytes_consumed = 0;

  uint64_t proto_push_count = 0;
  uint64_t proto_pop_count = 0;
  uint32_t max_depth_reached = 0;

  const Finding* first(Code code) const;
  bool has(Code code) const;
  bool has_errors() const;
  size_t count(Code code) const;
  size_t error_count() const;
  size_t warning_count() const;

  // Structured JSON document (stable schema).
  std::string toJson() const;

  // Human readable one-line-per-finding report.
  std::string toText() const;
};

// Scan an in-memory raw byte stream. Never throws for malformed input;
// allocation failures are the only exceptional case (std::bad_alloc).
ScanReport scan(const uint8_t* data, size_t size, const ScanOptions& options = {});
ScanReport scan(const std::vector<uint8_t>& bytes, const ScanOptions& options = {});

// Read and scan a file. Returns a report with a BadMagic/Truncated... style
// finding? No: file I/O failure is reported through ok=false + error string.
struct FileScanResult {
  bool ok = false;
  std::string io_error;
  ScanReport report;
};
FileScanResult scan_file(const std::string& path, const ScanOptions& options = {});

const char* code_name(Code code);
const char* severity_name(Severity severity);

} // namespace ljbcscan
