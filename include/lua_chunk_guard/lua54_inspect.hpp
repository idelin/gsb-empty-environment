// lua54_inspect.hpp - Zero-dependency C++17 static validator for precompiled
// Lua 5.4 binary chunks (luac output).
//
// The library performs a fully bounded, read-only deserialization and
// semantic audit of a Lua 5.4 chunk *before* a script host feeds the bytes
// to the Lua VM. It never allocates according to untrusted counts without
// policy caps, never executes the chunk, and reports every detected
// integrity / topology / instruction-boundary violation as a
// LuaChunkFinding.
//
// Wire dialect validated here follows the Lua 5.4 binary conventions used
// by the 5.4.x line: the 31-byte header (signature, version 0x54, format 0,
// LUAC_DATA, width bytes, LUAC_INT 0x5678, LUAC_NUM 370.5), the 7-bit
// big-endian group variable-length unsigned encoding introduced by the
// current 5.4 dump/load routines, the Proto/Constant/Upvalue tree and the
// 83-opcode (0..82) 32-bit instruction encoding (iABC / iABx / iAsBx /
// iAx / isJ). See README.md for the exact serialization grammar.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lua_chunk_guard {

// Stable, machine-readable finding codes. Names are part of the public API
// and are also used by the corpus manifest / CLI output.
enum class LuaFindingCode : int {
    None = 0,

    //--- Rule 1: header & variable-length integers -----------------------
    TruncatedChunk,          // Input ended before a required field.
    BadSignature,            // \\x1bLua magic mismatch.
    BadVersion,              // Version byte != 0x54.
    BadFormat,               // Format byte != 0x00.
    BadLuacData,             // LUAC_DATA trailer mismatch.
    BadInstructionWidth,    // sizeof(Instruction) != 4.
    BadIntegerWidth,         // sizeof(lua_Integer) != 8.
    BadNumberWidth,          // sizeof(lua_Number) != 8.
    BadLuacInt,              // LUAC_INT canary != 0x5678 (also endian swap).
    BadLuacNum,              // LUAC_NUM canary != 370.5 (also endian swap).
    VarintTruncated,         // Varint runs past end of buffer.
    VarintOverflow,          // Varint value does not fit uint64_t.
    VarintTooLong,           // Varint has more than the allowed 7-bit groups.
    TrailingBytes,           // Dirty bytes remain after the top-level Proto.
    TopUpvalueMismatch,       // Top-level sizeupvalues != main Proto count.

    //--- Rule 2: Proto tree / constants / upvalue topology ---------------
    ProtoDepthLimit,         // Nesting depth exceeds policy.max_proto_depth.
    ProtoCountLimit,         // Number of Protos exceeds policy.max_protos.
    InstructionCountLimit,   // sizecode exceeds policy.max_instructions.
    ConstantCountLimit,      // sizek exceeds policy.max_constants.
    UpvalueCountLimit,        // sizeupvalues exceeds policy.max_upvalues.
    BadMaxStackSize,         // maxstacksize outside [2, 250].
    BadNumParams,            // numparams > maxstacksize.
    EmptyCode,               // Proto has zero instructions.
    BadConstantTag,          // Unknown / illegal constant variant tag.
    ConstantTruncated,       // Constant payload truncated.
    BadUpvalueDescriptor,    // instack is neither 0 nor 1.
    UpvalueParentIndex,      // Upvalue idx violates parent frame topology.
    EnvUpvalueCount,         // Main Proto has more than one "_ENV" upvalue.

    //--- Rule 3: instruction boundary audit -------------------------------
    UndefinedOpcode,         // OpCode outside 0..82.
    LoneExtraArg,            // OP_EXTRAARG not attached to LOADKX/SETLIST.
    MissingExtraArg,         // LOADKX / SETLIST(C=0) lacks EXTRAARG word.
    ExtraArgConstantOutOfRange, // LOADKX Ax >= constants.size().
    RegisterOutOfRange,      // Register operand >= Proto.maxstacksize.
    ConstantIndexOutOfRange, // Constant index >= Proto.constants.size().
    FieldKeyNotString,       // Field/key constant is not a string.
    UpvalueIndexOutOfRange,  // Upvalue operand >= Proto.upvalues.size().
    ClosureProtoOutOfRange,  // OP_CLOSURE Bx >= Proto.children.size().
    JumpTargetOutOfRange,    // Jump destination PC outside [0, code_size).
    MissingReturnTerminator, // Last instruction is not OP_RETURN* class.

    FileReadError,           // Could not open/read the chunk file.

    InternalError            // Defensive: should never happen on valid input.
};

// Human-readable stable name for a finding code (e.g. "BadSignature").
const char* finding_code_name(LuaFindingCode code);

// One violation discovered while inspecting a chunk. All offsets are byte
// offsets into the original input buffer (best effort); proto_id is the
// depth-first id assigned during parsing (-1 when not applicable) and pc is
// the zero-based instruction index inside that Proto (-1 when not applicable).
struct LuaChunkFinding {
    LuaFindingCode code = LuaFindingCode::None;
    std::string code_name;
    std::string message;
    std::size_t offset = 0;
    int proto_id = -1;
    int depth = -1;
    int pc = -1;
};

// Tunable validation policy. Defaults match the Lua 5.4 VM limits and the
// conservative caps required by the sandbox use case.
struct LuaChunkPolicy {
    // Maximum Proto nesting depth (main Proto is depth 0).
    int max_proto_depth = 128;

    // Maximum total number of Protos in one chunk.
    std::size_t max_protos = 200000;

    // Maximum instructions per Proto (Lua instruction counts are int).
    std::size_t max_instructions = 1'000'000;

    // Maximum constants per Proto.
    std::size_t max_constants = 1'000'000;

    // Maximum upvalues per Proto (Lua caps this at 255).
    std::size_t max_upvalues = 255;

    // Maximum number of 7-bit groups in one varint (10 == uint64_t).
    int max_varint_groups = 10;

    // Require every Proto code array to end with OP_RETURN/RETURN0/RETURN1.
    bool require_return_terminator = true;
};

// Result of inspect_lua54_chunk. `accepted` is true iff no error-severity
// finding was recorded (every LuaChunkFinding produced by this library is an
// error that must block loading).
struct LuaChunkReport {
    bool accepted = false;
    std::vector<LuaChunkFinding> findings;

    std::size_t chunk_bytes = 0;
    int proto_count = 0;
    int max_proto_depth = 0;
    std::size_t instruction_count = 0;
    std::size_t constant_count = 0;
    std::size_t upvalue_count = 0;

    bool has_error() const { return !findings.empty(); }

    // True if the report contains a finding with the given code.
    bool has_code(LuaFindingCode code) const;
};

// Inspect a chunk given as a raw pointer/length. Never throws on malformed
// input; allocation sizes are bounded by the policy caps.
LuaChunkReport inspect_lua54_chunk(const std::uint8_t* data, std::size_t size,
                                   const LuaChunkPolicy& policy = LuaChunkPolicy{});

// Convenience overload for a contiguous byte vector.
LuaChunkReport inspect_lua54_chunk(const std::vector<std::uint8_t>& chunk,
                                   const LuaChunkPolicy& policy = LuaChunkPolicy{});

// Read a chunk file and inspect it. Returns a report with TruncatedChunk /
// InternalError findings if the file cannot be read.
LuaChunkReport inspect_lua54_file(const std::string& path,
                                 const LuaChunkPolicy& policy = LuaChunkPolicy{});

// Decode one 7-bit big-endian group varint (Lua 5.4 dumpSize encoding:
// groups are emitted most-significant first, the final group has bit 0x80
// set). Returns the number of bytes consumed (>=1) and writes the value.
// Returns 0 on truncation, overflow or an over-long encoding.
std::size_t decode_lua54_varint(const std::uint8_t* data, std::size_t size,
                               std::uint64_t& value);

} // namespace lua_chunk_guard

// The task's public interface names are exported at global scope as well,
// so callers may use either `lua_chunk_guard::inspect_lua54_chunk` or the
// unqualified `inspect_lua54_chunk` after including this header.
using lua_chunk_guard::LuaChunkFinding;
using lua_chunk_guard::LuaChunkPolicy;
using lua_chunk_guard::LuaChunkReport;
using lua_chunk_guard::LuaFindingCode;
using lua_chunk_guard::decode_lua54_varint;
using lua_chunk_guard::finding_code_name;
using lua_chunk_guard::inspect_lua54_chunk;
using lua_chunk_guard::inspect_lua54_file;
