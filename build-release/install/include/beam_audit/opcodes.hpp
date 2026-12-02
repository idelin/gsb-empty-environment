#pragma once

#include <cstdint>

namespace beam_audit::op {

// Transport opcode numbers from lib/compiler/src/genop.tab.  The core
// ordering is stable across OTP releases; newer opcodes are appended and the
// decoder treats unsupported numbers as a hard disassembly boundary.
inline constexpr std::uint32_t LABEL = 1;
inline constexpr std::uint32_t FUNC_INFO = 2;
inline constexpr std::uint32_t INT_CODE_END = 3;
inline constexpr std::uint32_t CALL = 4;
inline constexpr std::uint32_t CALL_LAST = 5;
inline constexpr std::uint32_t CALL_ONLY = 6;
inline constexpr std::uint32_t CALL_EXT = 7;
inline constexpr std::uint32_t CALL_EXT_LAST = 8;
inline constexpr std::uint32_t BIF0 = 9;
inline constexpr std::uint32_t BIF1 = 10;
inline constexpr std::uint32_t BIF2 = 11;
inline constexpr std::uint32_t ALLOCATE = 12;
inline constexpr std::uint32_t ALLOCATE_ZERO = 13;
inline constexpr std::uint32_t ALLOCATE_HEAP = 14;
inline constexpr std::uint32_t ALLOCATE_HEAP_ZERO = 15;
inline constexpr std::uint32_t ALLOCATE_INIT = 16;
inline constexpr std::uint32_t DEALLOCATE = 17;
inline constexpr std::uint32_t TRIM = 18;
inline constexpr std::uint32_t RETURN = 19;
inline constexpr std::uint32_t THROW = 20;
inline constexpr std::uint32_t ERROR = 21;
inline constexpr std::uint32_t BREAK = 22;
inline constexpr std::uint32_t LOOP_REC = 23;
inline constexpr std::uint32_t LOOP_REC_END = 24;
inline constexpr std::uint32_t WAIT = 25;
inline constexpr std::uint32_t WAIT_TIMEOUT = 26;
inline constexpr std::uint32_t TIMEOUT = 27;
inline constexpr std::uint32_t JUMP = 28;
inline constexpr std::uint32_t SELECT_VAL = 29;
inline constexpr std::uint32_t SELECT_TUPLE_ARITY = 30;
inline constexpr std::uint32_t MOVE = 64;
inline constexpr std::uint32_t TEST_IS_INTEGER = 42;

}  // namespace beam_audit::op
