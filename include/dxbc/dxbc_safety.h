#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dxbc {

enum class ErrorCode : std::uint8_t {
    None = 0,
    InputTooLarge,
    InvalidMagic,
    InvalidContainerSize,
    InvalidChunkCount,
    ChunkTableOverflow,
    ChunkTableOutOfBounds,
    ChunkOffsetUnaligned,
    ChunkOffsetInHeader,
    ChunkRangeOverflow,
    ChunkOutOfBounds,
    ChunkOverlap,
    RdefMalformed,
    RdefOffsetOutOfBounds,
    SignatureMalformed,
    SignatureElementOutOfBounds,
    SignatureNameOutOfBounds,
    ShaderMalformed,
    ShaderVersionInvalid,
    ShaderLengthInvalid,
    ShaderLengthMismatch,
    MissingShaderChunk,
    InstructionLengthZero,
    InstructionTruncated,
    ExtendedOpcodeLimit,
    OperandTruncated,
    OperandIndexInvalid,
    RegisterOutOfBounds,
    ConstantBufferOutOfBounds,
    ControlFlowMismatch,
    ControlFlowUnclosed,
    ControlFlowTooDeep,
    CaseOutsideSwitch,
    ElseOutsideIf,
    DuplicateElse,
};

struct Diagnostic {
    ErrorCode code = ErrorCode::None;
    std::uint64_t offset = 0;
    std::uint32_t chunk_index = 0;
    std::string message;
};

struct Options {
    std::size_t max_input_bytes = 64u * 1024u * 1024u;
    std::uint32_t max_chunk_count = 256;
    std::uint32_t max_shader_dwords = 4u * 1024u * 1024u;
    std::uint32_t max_temp_registers = 4096;
    std::uint32_t max_constant_buffer_slots = 16;
    std::uint8_t max_control_flow_depth = 64;
    std::uint8_t max_extended_opcode_tokens = 8;
    std::uint8_t max_relative_index_depth = 8;
};

struct Result {
    bool valid = false;
    std::vector<Diagnostic> diagnostics;

    explicit operator bool() const noexcept { return valid; }
    bool ok() const noexcept { return valid; }
};

std::string_view to_string(ErrorCode code) noexcept;

Result check(const std::uint8_t* data, std::size_t size, const Options& options = {});
Result check(const std::vector<std::uint8_t>& data, const Options& options = {});

} // namespace dxbc
