#include "dxbc/dxbc_safety.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>

namespace dxbc {
namespace {

constexpr std::uint32_t kHeaderSize = 32;
constexpr std::uint32_t kChunkHeaderSize = 8;

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24u);
}

constexpr std::uint32_t kRdef = fourcc('R', 'D', 'E', 'F');
constexpr std::uint32_t kShdr = fourcc('S', 'H', 'D', 'R');
constexpr std::uint32_t kShex = fourcc('S', 'H', 'E', 'X');
constexpr std::uint32_t kIsgn = fourcc('I', 'S', 'G', 'N');
constexpr std::uint32_t kOsgn = fourcc('O', 'S', 'G', 'N');
// D3D10/D3D11 shader opcodes used by the structural checks below.
constexpr std::uint32_t kOpAdd = 0;
constexpr std::uint32_t kOpAnd = 1;
constexpr std::uint32_t kOpBreakc = 3;
constexpr std::uint32_t kOpCase = 6;
constexpr std::uint32_t kOpContinuec = 8;
constexpr std::uint32_t kOpDefault = 10;
constexpr std::uint32_t kOpDerivRtx = 11;
constexpr std::uint32_t kOpDerivRty = 12;
constexpr std::uint32_t kOpDiscard = 13;
constexpr std::uint32_t kOpDiv = 14;
constexpr std::uint32_t kOpDp2 = 15;
constexpr std::uint32_t kOpDp3 = 16;
constexpr std::uint32_t kOpDp4 = 17;
constexpr std::uint32_t kOpElse = 18;
constexpr std::uint32_t kOpEndIf = 21;
constexpr std::uint32_t kOpEndLoop = 22;
constexpr std::uint32_t kOpEndSwitch = 23;
constexpr std::uint32_t kOpEq = 24;
constexpr std::uint32_t kOpExp = 25;
constexpr std::uint32_t kOpFrc = 26;
constexpr std::uint32_t kOpFtoI = 27;
constexpr std::uint32_t kOpFtoU = 28;
constexpr std::uint32_t kOpGe = 29;
constexpr std::uint32_t kOpIAdd = 30;
constexpr std::uint32_t kOpIf = 31;
constexpr std::uint32_t kOpIEq = 32;
constexpr std::uint32_t kOpIGe = 33;
constexpr std::uint32_t kOpILt = 34;
constexpr std::uint32_t kOpIMad = 35;
constexpr std::uint32_t kOpIMax = 36;
constexpr std::uint32_t kOpIMin = 37;
constexpr std::uint32_t kOpIMul = 38;
constexpr std::uint32_t kOpINe = 39;
constexpr std::uint32_t kOpINeg = 40;
constexpr std::uint32_t kOpIShl = 41;
constexpr std::uint32_t kOpIShr = 42;
constexpr std::uint32_t kOpIToF = 43;
constexpr std::uint32_t kOpLoop = 48;
constexpr std::uint32_t kOpLt = 49;
constexpr std::uint32_t kOpMad = 50;
constexpr std::uint32_t kOpMax = 51;
constexpr std::uint32_t kOpMin = 52;
constexpr std::uint32_t kOpCustomData = 53;
constexpr std::uint32_t kOpMov = 54;
constexpr std::uint32_t kOpMovc = 55;
constexpr std::uint32_t kOpMul = 56;
constexpr std::uint32_t kOpNe = 57;
constexpr std::uint32_t kOpNot = 59;
constexpr std::uint32_t kOpOr = 60;
constexpr std::uint32_t kOpRoundNe = 64;
constexpr std::uint32_t kOpRoundNi = 65;
constexpr std::uint32_t kOpRoundPi = 66;
constexpr std::uint32_t kOpRoundZ = 67;
constexpr std::uint32_t kOpRsq = 68;
constexpr std::uint32_t kOpRetc = 63;
constexpr std::uint32_t kOpSwitch = 76;
constexpr std::uint32_t kOpSinCos = 77;
constexpr std::uint32_t kOpSqrt = 75;
constexpr std::uint32_t kOpUDiv = 78;
constexpr std::uint32_t kOpULt = 79;
constexpr std::uint32_t kOpUGe = 80;
constexpr std::uint32_t kOpUMul = 81;
constexpr std::uint32_t kOpUMax = 82;
constexpr std::uint32_t kOpUMin = 83;
constexpr std::uint32_t kOpUShr = 84;
constexpr std::uint32_t kOpXor = 85;
constexpr std::uint32_t kOpDclConstantBuffer = 89;
constexpr std::uint32_t kOpDclTemps = 104;

constexpr std::uint8_t kRegTemp = 0;
constexpr std::uint8_t kRegIndexableTemp = 3;
constexpr std::uint8_t kRegConstantBuffer = 8;
constexpr std::uint8_t kRegImmediateConstantBuffer = 9;

struct Chunk {
    std::uint32_t index = 0;
    std::uint32_t fourcc = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint64_t end = 0;
};

class Cursor {
public:
    Cursor(const std::uint8_t* data, std::uint64_t offset, std::uint64_t size)
        : data_(data), offset_(offset), size_(size) {}

    bool has(std::uint64_t rel, std::uint64_t count) const {
        return rel <= size_ && count <= size_ - rel;
    }

    std::uint64_t size() const noexcept { return size_; }

    bool read_u32(std::uint64_t rel, std::uint32_t& value) const {
        if (!has(rel, 4)) {
            return false;
        }
        const std::uint8_t* p = data_ + offset_ + rel;
        value = static_cast<std::uint32_t>(p[0]) |
                (static_cast<std::uint32_t>(p[1]) << 8u) |
                (static_cast<std::uint32_t>(p[2]) << 16u) |
                (static_cast<std::uint32_t>(p[3]) << 24u);
        return true;
    }

    bool read_u16(std::uint64_t rel, std::uint16_t& value) const {
        if (!has(rel, 2)) {
            return false;
        }
        const std::uint8_t* p = data_ + offset_ + rel;
        value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(p[0]) |
            (static_cast<std::uint16_t>(p[1]) << 8u));
        return true;
    }

    bool has_c_string(std::uint64_t rel) const {
        if (!has(rel, 1)) {
            return false;
        }
        const std::uint8_t* begin = data_ + offset_ + rel;
        const std::uint8_t* end = data_ + offset_ + size_;
        return std::memchr(begin, 0, static_cast<std::size_t>(end - begin)) != nullptr;
    }

private:
    const std::uint8_t* data_;
    std::uint64_t offset_;
    std::uint64_t size_;
};

struct Failure {
    ErrorCode code;
    std::uint64_t offset;
    std::uint32_t chunk_index;
    std::string message;
};

[[noreturn]] void fail(ErrorCode code, std::uint64_t offset, std::string message) {
    throw Failure{code, offset, 0, std::move(message)};
}

[[noreturn]] void fail_chunk(ErrorCode code, const Chunk& chunk, std::string message,
                            std::uint64_t relative_offset = 0) {
    throw Failure{code, static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize + relative_offset,
                  chunk.index, std::move(message)};
}

std::uint64_t add_checked(std::uint64_t a, std::uint64_t b, ErrorCode code,
                          std::uint64_t offset, const char* what) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) {
        fail(code, offset, std::string(what) + " overflows 64-bit arithmetic");
    }
    return a + b;
}

std::uint64_t mul_checked(std::uint64_t a, std::uint64_t b, ErrorCode code,
                          std::uint64_t offset, const char* what) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        fail(code, offset, std::string(what) + " overflows 64-bit arithmetic");
    }
    return a * b;
}

bool is_signature_fourcc(std::uint32_t cc) {
    switch (cc) {
    case kIsgn:
    case kOsgn:
        return true;
    default:
        return false;
    }
}

void validate_c_string(const Cursor& payload, std::uint64_t rel, ErrorCode code,
                       std::uint64_t absolute_base, const char* field_name) {
    if (!payload.has(rel, 1)) {
        fail(code, absolute_base + rel,
             std::string(field_name) + " offset points outside the chunk payload");
    }
    if (!payload.has_c_string(rel)) {
        fail(code, absolute_base + rel,
             std::string(field_name) + " does not terminate inside the chunk payload");
    }
}

void validate_rdef(const Chunk& chunk, const Cursor& payload, std::uint64_t absolute_payload) {
    if (payload.size() < 28 || !payload.has(0, 28)) {
        fail_chunk(ErrorCode::RdefMalformed, chunk, "RDEF payload is smaller than its 28-byte header");
    }

    std::uint32_t cb_count = 0;
    std::uint32_t cb_offset = 0;
    std::uint32_t resource_count = 0;
    std::uint32_t resource_offset = 0;
    std::uint32_t creator_offset = 0;
    std::uint16_t target_version = 0;
    if (!payload.read_u32(0, cb_count) || !payload.read_u32(4, cb_offset) ||
        !payload.read_u32(8, resource_count) || !payload.read_u32(12, resource_offset) ||
        !payload.read_u16(16, target_version) || !payload.read_u32(24, creator_offset)) {
        fail_chunk(ErrorCode::RdefMalformed, chunk, "RDEF header cannot be read");
    }

    constexpr std::uint64_t kCbDescriptorSize = 24;
    if (cb_count != 0) {
        if (cb_offset < 28 || cb_offset >= payload.size()) {
            fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                       "RDEF constant-buffer table offset is outside the payload", cb_offset);
        }
        const std::uint64_t table_size = mul_checked(
            cb_count, kCbDescriptorSize, ErrorCode::RdefOffsetOutOfBounds,
            absolute_payload + 4, "RDEF constant-buffer table size");
        const std::uint64_t table_end = add_checked(
            cb_offset, table_size, ErrorCode::RdefOffsetOutOfBounds,
            absolute_payload + 4, "RDEF constant-buffer table end");
        if (table_end > payload.size()) {
            fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                       "RDEF constant-buffer table extends beyond the payload", cb_offset);
        }
        for (std::uint32_t i = 0; i < cb_count; ++i) {
            const std::uint64_t desc = cb_offset + i * kCbDescriptorSize;
            std::uint32_t name_offset = 0;
            if (!payload.read_u32(desc, name_offset)) {
                fail_chunk(ErrorCode::RdefMalformed, chunk,
                           "RDEF constant-buffer descriptor is truncated", desc);
            }
            if (name_offset == 0) {
                continue;
            }
            if (name_offset < table_end) {
                fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                           "RDEF constant-buffer name offset points into the descriptor table",
                           desc);
            }
            validate_c_string(payload, name_offset, ErrorCode::RdefOffsetOutOfBounds,
                              absolute_payload, "RDEF constant-buffer name");
        }
    }

    const std::uint64_t resource_stride = target_version >= 0x0501u ? 36u : 32u;
    if (resource_count != 0) {
        if (resource_offset < 28 || resource_offset >= payload.size()) {
            fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                       "RDEF bound-resource table offset is outside the payload", resource_offset);
        }
        const std::uint64_t table_size = mul_checked(
            resource_count, resource_stride, ErrorCode::RdefOffsetOutOfBounds,
            absolute_payload + 12, "RDEF bound-resource table size");
        const std::uint64_t table_end = add_checked(
            resource_offset, table_size, ErrorCode::RdefOffsetOutOfBounds,
            absolute_payload + 12, "RDEF bound-resource table end");
        if (table_end > payload.size()) {
            fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                       "RDEF bound-resource table extends beyond the payload", resource_offset);
        }
        for (std::uint32_t i = 0; i < resource_count; ++i) {
            const std::uint64_t desc = resource_offset + i * resource_stride;
            std::uint32_t name_offset = 0;
            if (!payload.read_u32(desc, name_offset)) {
                fail_chunk(ErrorCode::RdefMalformed, chunk,
                           "RDEF bound-resource descriptor is truncated", desc);
            }
            if (name_offset == 0) {
                continue;
            }
            if (name_offset < table_end) {
                fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                           "RDEF bound-resource name offset points into the descriptor table",
                           desc);
            }
            validate_c_string(payload, name_offset, ErrorCode::RdefOffsetOutOfBounds,
                              absolute_payload, "RDEF bound-resource name");
        }
    }

    if (creator_offset != 0) {
        if (creator_offset < 28 || creator_offset >= payload.size()) {
            fail_chunk(ErrorCode::RdefOffsetOutOfBounds, chunk,
                       "RDEF creator string offset is outside the payload", creator_offset);
        }
        validate_c_string(payload, creator_offset, ErrorCode::RdefOffsetOutOfBounds,
                          absolute_payload, "RDEF creator string");
    }
}

void validate_signature(const Chunk& chunk, const Cursor& payload, std::uint64_t absolute_payload) {
    std::uint32_t element_count = 0;
    if (!payload.read_u32(0, element_count)) {
        fail_chunk(ErrorCode::SignatureMalformed, chunk, "signature chunk has no element count");
    }

    constexpr std::uint64_t kElementSize = 24;
    const std::uint64_t table_size = mul_checked(
        element_count, kElementSize, ErrorCode::SignatureElementOutOfBounds,
        absolute_payload, "signature element table size");
    const std::uint64_t table_end = add_checked(
        4, table_size, ErrorCode::SignatureElementOutOfBounds,
        absolute_payload, "signature element table end");
    if (table_end > payload.size()) {
        fail_chunk(ErrorCode::SignatureElementOutOfBounds, chunk,
                   "signature element descriptors extend beyond the chunk payload");
    }

    for (std::uint32_t i = 0; i < element_count; ++i) {
        const std::uint64_t desc = 4 + i * kElementSize;
        std::uint32_t name_offset = 0;
        if (!payload.read_u32(desc, name_offset)) {
            fail_chunk(ErrorCode::SignatureMalformed, chunk,
                       "signature element descriptor is truncated", desc);
        }
        if (name_offset < table_end || name_offset >= payload.size()) {
            fail_chunk(ErrorCode::SignatureNameOutOfBounds, chunk,
                       "signature element name offset is outside the string area", desc);
        }
        validate_c_string(payload, name_offset, ErrorCode::SignatureNameOutOfBounds,
                          absolute_payload, "signature element name");
    }
}

struct Operand {
    std::uint8_t type = 0;
    std::uint8_t index_dimension = 0;
    std::uint32_t first_index = 0;
    bool first_index_known = false;
};

struct ParsedOperand {
    Operand value;
    std::uint32_t word_position = 0;
};

class OperandParser {
public:
    OperandParser(const std::uint32_t* words, std::uint32_t begin, std::uint32_t end,
                  const Options& options,
                  const Chunk& chunk, std::vector<ParsedOperand>& parsed)
        : words_(words), pos_(begin), end_(end), options_(options),
          chunk_(chunk), parsed_(parsed) {}

    std::uint32_t position() const { return pos_; }

    Operand parse_one(std::uint8_t depth = 0) {
        if (depth > options_.max_relative_index_depth) {
            fail_chunk(ErrorCode::OperandIndexInvalid, chunk_,
                       "relative-index operand nesting exceeds the configured limit",
                       word_offset(pos_));
        }
        if (pos_ >= end_) {
            fail_chunk(ErrorCode::OperandTruncated, chunk_,
                       "operand token is missing from the instruction", word_offset(pos_));
        }

        const std::uint32_t token_position = pos_;
        const std::uint32_t token = words_[pos_++];
        Operand operand;
        operand.type = static_cast<std::uint8_t>((token >> 12u) & 0xffu);
        operand.index_dimension = static_cast<std::uint8_t>((token >> 20u) & 0x3u);

        if ((token & 0x80000000u) != 0) {
            if (pos_ >= end_) {
                fail_chunk(ErrorCode::OperandTruncated, chunk_,
                           "extended operand token is truncated", word_offset(pos_));
            }
            ++pos_;
        }

        if (operand.index_dimension > 3) {
            fail_chunk(ErrorCode::OperandIndexInvalid, chunk_,
                       "operand declares an invalid index dimension", word_offset(pos_ - 1));
        }

        for (std::uint8_t dim = 0; dim < operand.index_dimension; ++dim) {
            const std::uint32_t representation = (token >> (22u + 3u * dim)) & 0x7u;
            switch (representation) {
            case 0: { // immediate 32-bit index
                const std::uint32_t index = read_index_word();
                if (dim == 0) {
                    operand.first_index = index;
                    operand.first_index_known = true;
                }
                break;
            }
            case 1: { // immediate 64-bit index
                const std::uint32_t lo = read_index_word();
                const std::uint32_t hi = read_index_word();
                if (dim == 0) {
                    if (hi != 0) {
                        operand.first_index = std::numeric_limits<std::uint32_t>::max();
                    } else {
                        operand.first_index = lo;
                    }
                    operand.first_index_known = true;
                }
                break;
            }
            case 2: // relative index operand
                (void)parse_one(static_cast<std::uint8_t>(depth + 1u));
                break;
            case 3: { // immediate 32-bit plus relative index operand
                const std::uint32_t index = read_index_word();
                if (dim == 0) {
                    operand.first_index = index;
                    operand.first_index_known = true;
                }
                (void)parse_one(static_cast<std::uint8_t>(depth + 1u));
                break;
            }
            case 4: { // immediate 64-bit plus relative index operand
                const std::uint32_t lo = read_index_word();
                const std::uint32_t hi = read_index_word();
                if (dim == 0) {
                    if (hi != 0) {
                        operand.first_index = std::numeric_limits<std::uint32_t>::max();
                    } else {
                        operand.first_index = lo;
                    }
                    operand.first_index_known = true;
                }
                (void)parse_one(static_cast<std::uint8_t>(depth + 1u));
                break;
            }
            default:
                fail_chunk(ErrorCode::OperandIndexInvalid, chunk_,
                           "operand uses a reserved index representation",
                           word_offset(pos_ - 1));
            }
        }

        parsed_.push_back(ParsedOperand{operand, token_position});
        return operand;
    }

private:
    std::uint32_t read_index_word() {
        if (pos_ >= end_) {
            fail_chunk(ErrorCode::OperandTruncated, chunk_,
                       "operand index word is truncated", word_offset(pos_));
        }
        return words_[pos_++];
    }

    std::uint64_t word_offset(std::uint32_t word) const {
        return static_cast<std::uint64_t>(word) * 4u;
    }

    const std::uint32_t* words_;
    std::uint32_t pos_;
    std::uint32_t end_;
    const Options& options_;
    const Chunk& chunk_;
    std::vector<ParsedOperand>& parsed_;
};

std::optional<std::uint8_t> operand_count(std::uint32_t opcode) {
    switch (opcode) {
    case kOpAdd:
    case kOpAnd:
    case kOpEq:
    case kOpDiv:
    case kOpDp2:
    case kOpDp3:
    case kOpDp4:
    case kOpGe:
    case kOpIAdd:
    case kOpIEq:
    case kOpIGe:
    case kOpILt:
    case kOpIMax:
    case kOpIMin:
    case kOpIMul:
    case kOpINe:
    case kOpIShl:
    case kOpIShr:
    case kOpLt:
    case kOpMax:
    case kOpMin:
    case kOpMul:
    case kOpNe:
    case kOpOr:
    case kOpUDiv:
    case kOpULt:
    case kOpUGe:
    case kOpUMul:
    case kOpUMax:
    case kOpUMin:
    case kOpUShr:
    case kOpXor:
        return 3;
    case kOpBreakc:
    case kOpContinuec:
    case kOpDiscard:
    case kOpIf:
    case kOpRetc:
    case kOpSwitch:
        return 1;
    case kOpIMad:
    case kOpMad:
        return 4;
    case kOpMov:
    case kOpDerivRtx:
    case kOpDerivRty:
    case kOpExp:
    case kOpFrc:
    case kOpFtoI:
    case kOpFtoU:
    case kOpIToF:
    case kOpNot:
    case kOpRsq:
    case kOpRoundNe:
    case kOpRoundNi:
    case kOpRoundPi:
    case kOpRoundZ:
    case kOpSqrt:
        return 2;
    case kOpMovc:
        return 4;
    case kOpSinCos:
        return 3;
    case kOpINeg:
        return 2;
    case kOpDclConstantBuffer:
        return 1;
    case kOpCase:
    case kOpDefault:
    case kOpElse:
    case kOpEndIf:
    case kOpEndLoop:
    case kOpEndSwitch:
    case kOpLoop:
        return 0;
    default:
        return std::nullopt;
    }
}

enum class FlowFrame : std::uint8_t { If, Loop, Switch };

struct FlowState {
    struct Frame {
        FlowFrame kind;
        bool saw_else = false;
    };
    std::vector<Frame> stack;
};

void push_frame(FlowState& flow, FlowFrame kind, const Options& options,
                const Chunk& chunk, std::uint64_t relative_offset) {
    if (flow.stack.size() >= options.max_control_flow_depth) {
        fail_chunk(ErrorCode::ControlFlowTooDeep, chunk,
                   "control-flow nesting exceeds the configured limit", relative_offset);
    }
    flow.stack.push_back(FlowState::Frame{kind, false});
}

void pop_frame(FlowState& flow, FlowFrame expected, const Chunk& chunk,
               std::uint64_t relative_offset) {
    if (flow.stack.empty() || flow.stack.back().kind != expected) {
        fail_chunk(ErrorCode::ControlFlowMismatch, chunk,
                   "closing control-flow instruction does not match the active block",
                   relative_offset);
    }
    flow.stack.pop_back();
}

void apply_control_flow(std::uint32_t opcode, FlowState& flow, const Options& options,
                        const Chunk& chunk, std::uint64_t relative_offset) {
    switch (opcode) {
    case kOpIf:
        push_frame(flow, FlowFrame::If, options, chunk, relative_offset);
        break;
    case kOpElse:
        if (flow.stack.empty() || flow.stack.back().kind != FlowFrame::If) {
            fail_chunk(ErrorCode::ElseOutsideIf, chunk,
                       "else instruction appears outside an if block", relative_offset);
        }
        if (flow.stack.back().saw_else) {
            fail_chunk(ErrorCode::DuplicateElse, chunk,
                       "if block contains more than one else instruction", relative_offset);
        }
        flow.stack.back().saw_else = true;
        break;
    case kOpEndIf:
        pop_frame(flow, FlowFrame::If, chunk, relative_offset);
        break;
    case kOpLoop:
        push_frame(flow, FlowFrame::Loop, options, chunk, relative_offset);
        break;
    case kOpEndLoop:
        pop_frame(flow, FlowFrame::Loop, chunk, relative_offset);
        break;
    case kOpSwitch:
        push_frame(flow, FlowFrame::Switch, options, chunk, relative_offset);
        break;
    case kOpEndSwitch:
        pop_frame(flow, FlowFrame::Switch, chunk, relative_offset);
        break;
    case kOpCase:
    case kOpDefault:
        if (flow.stack.empty() || flow.stack.back().kind != FlowFrame::Switch) {
            fail_chunk(ErrorCode::CaseOutsideSwitch, chunk,
                       "case/default instruction appears outside a switch block", relative_offset);
        }
        break;
    default:
        break;
    }
}

void validate_operand_register(const Operand& operand, std::uint32_t declared_temps,
                               const Options& options, const Chunk& chunk,
                               std::uint64_t relative_offset) {
    if (!operand.first_index_known) {
        return;
    }
    if (operand.type == kRegTemp) {
        if (operand.first_index >= declared_temps) {
            fail_chunk(ErrorCode::RegisterOutOfBounds, chunk,
                       "temporary register index exceeds dcl_temps", relative_offset);
        }
    } else if (operand.type == kRegIndexableTemp) {
        if (operand.first_index >= options.max_temp_registers) {
            fail_chunk(ErrorCode::RegisterOutOfBounds, chunk,
                       "indexable temporary register index exceeds the configured limit",
                       relative_offset);
        }
    } else if (operand.type == kRegConstantBuffer) {
        if (operand.first_index >= options.max_constant_buffer_slots) {
            fail_chunk(ErrorCode::ConstantBufferOutOfBounds, chunk,
                       "constant-buffer slot exceeds the configured limit", relative_offset);
        }
    } else if (operand.type == kRegImmediateConstantBuffer) {
        if (operand.first_index > 0) {
            fail_chunk(ErrorCode::ConstantBufferOutOfBounds, chunk,
                       "immediate constant-buffer slot must be zero", relative_offset);
        }
    }
}

void validate_shader(const Chunk& chunk, const Cursor& payload,
                     const Options& options) {
    if ((payload.size() & 3u) != 0) {
        fail_chunk(ErrorCode::ShaderMalformed, chunk,
                   "shader chunk size is not a multiple of four bytes");
    }
    if (payload.size() < 8) {
        fail_chunk(ErrorCode::ShaderMalformed, chunk,
                   "shader chunk does not contain version and length tokens");
    }

    const std::uint32_t available_dwords =
        static_cast<std::uint32_t>(payload.size() / 4u);
    if (available_dwords > options.max_shader_dwords) {
        fail_chunk(ErrorCode::ShaderMalformed, chunk,
                   "shader instruction stream exceeds the configured DWORD limit");
    }

    // Read through a byte cursor to avoid unaligned or aliasing-sensitive host access.
    std::vector<std::uint32_t> tokens;
    tokens.reserve(available_dwords);
    for (std::uint32_t i = 0; i < available_dwords; ++i) {
        std::uint32_t value = 0;
        if (!payload.read_u32(static_cast<std::uint64_t>(i) * 4u, value)) {
            fail_chunk(ErrorCode::ShaderMalformed, chunk,
                       "shader token stream is truncated", static_cast<std::uint64_t>(i) * 4u);
        }
        tokens.push_back(value);
    }

    const std::uint32_t version_token = tokens[0];
    const std::uint8_t major = static_cast<std::uint8_t>((version_token >> 8u) & 0xffu);
    const std::uint8_t minor = static_cast<std::uint8_t>(version_token & 0xffu);
    const std::uint16_t stage = static_cast<std::uint16_t>(version_token >> 16u);
    (void)minor;
    if (major < 4 || major > 5 || stage > 5) {
        fail_chunk(ErrorCode::ShaderVersionInvalid, chunk,
                   "shader version token is not a supported SM4/SM5 stage token", 0);
    }

    const std::uint32_t declared_dwords = tokens[1];
    if (declared_dwords < 2) {
        fail_chunk(ErrorCode::ShaderLengthInvalid, chunk,
                   "shader length token is smaller than the mandatory two DWORDs", 4);
    }
    if (declared_dwords > available_dwords) {
        fail_chunk(ErrorCode::ShaderLengthInvalid, chunk,
                   "shader length token exceeds the chunk payload", 4);
    }
    if (declared_dwords != available_dwords) {
        fail_chunk(ErrorCode::ShaderLengthMismatch, chunk,
                   "shader length token does not match the chunk payload size", 4);
    }

    FlowState flow;
    std::uint32_t declared_temps = 0;
    std::uint32_t cursor = 2;
    while (cursor < declared_dwords) {
        const std::uint32_t instruction_token = tokens[cursor];
        const std::uint32_t opcode = instruction_token & 0x7ffu;

        if (opcode == kOpCustomData) {
            if (cursor + 1u >= declared_dwords) {
                fail_chunk(ErrorCode::InstructionTruncated, chunk,
                           "custom-data block is missing its DWORD count",
                           static_cast<std::uint64_t>(cursor) * 4u);
            }
            const std::uint32_t custom_words = tokens[cursor + 1u];
            if (custom_words < 2u || custom_words > declared_dwords - cursor) {
                fail_chunk(ErrorCode::InstructionTruncated, chunk,
                           "custom-data block length is invalid",
                           static_cast<std::uint64_t>(cursor) * 4u);
            }
            cursor += custom_words;
            continue;
        }

        const std::uint32_t length = (instruction_token >> 24u) & 0x7fu;
        const bool extended = (instruction_token & 0x80000000u) != 0;
        const std::uint64_t instruction_rel =
            static_cast<std::uint64_t>(cursor) * 4u;

        if (length == 0) {
            fail_chunk(ErrorCode::InstructionLengthZero, chunk,
                       "instruction length is zero (parser progress would stall)",
                       instruction_rel);
        }
        if (length > declared_dwords - cursor) {
            fail_chunk(ErrorCode::InstructionTruncated, chunk,
                       "instruction length extends beyond the shader stream",
                       instruction_rel);
        }

        const std::uint32_t instruction_end = cursor + length;
        std::uint32_t operand_pos = cursor + 1;

        if (extended) {
            std::uint8_t extension_count = 0;
            bool more = true;
            while (more) {
                if (operand_pos >= instruction_end) {
                    fail_chunk(ErrorCode::InstructionTruncated, chunk,
                               "extended opcode token is truncated",
                               static_cast<std::uint64_t>(operand_pos) * 4u);
                }
                if (extension_count >= options.max_extended_opcode_tokens) {
                    fail_chunk(ErrorCode::ExtendedOpcodeLimit, chunk,
                               "extended opcode chain exceeds the configured limit",
                               static_cast<std::uint64_t>(operand_pos) * 4u);
                }
                const std::uint32_t extension_token = tokens[operand_pos++];
                ++extension_count;
                more = (extension_token & 0x80000000u) != 0;
            }
        }

        if (opcode == kOpDclTemps) {
            if (operand_pos >= instruction_end) {
                fail_chunk(ErrorCode::InstructionTruncated, chunk,
                           "dcl_temps instruction has no temporary-register count",
                           static_cast<std::uint64_t>(operand_pos) * 4u);
            }
            declared_temps = tokens[operand_pos++];
            if (declared_temps > options.max_temp_registers) {
                fail_chunk(ErrorCode::RegisterOutOfBounds, chunk,
                           "dcl_temps exceeds the configured temporary-register limit",
                           static_cast<std::uint64_t>(operand_pos - 1u) * 4u);
            }
        } else {
            const std::optional<std::uint8_t> count = operand_count(opcode);
            if (count.has_value()) {
                std::vector<ParsedOperand> parsed_operands;
                parsed_operands.reserve(*count);
                OperandParser parser(tokens.data(), operand_pos, instruction_end,
                                     options, chunk, parsed_operands);
                for (std::uint8_t i = 0; i < *count; ++i) {
                    (void)parser.parse_one();
                }
                for (const ParsedOperand& parsed : parsed_operands) {
                    validate_operand_register(
                        parsed.value, declared_temps, options, chunk,
                        static_cast<std::uint64_t>(parsed.word_position) * 4u);
                }
                operand_pos = parser.position();
            }
        }

        apply_control_flow(opcode, flow, options, chunk,
                           static_cast<std::uint64_t>(cursor) * 4u);
        cursor = instruction_end;
    }

    if (!flow.stack.empty()) {
        fail_chunk(ErrorCode::ControlFlowUnclosed, chunk,
                   "shader ends with one or more unclosed control-flow blocks",
                   static_cast<std::uint64_t>(declared_dwords) * 4u);
    }
}

void validate_container(const std::uint8_t* data, std::size_t size,
                        const Options& options, Result& result) {
    if (size > options.max_input_bytes) {
        fail(ErrorCode::InputTooLarge, 0, "input exceeds the configured maximum size");
    }
    if (size < kHeaderSize) {
        fail(ErrorCode::InvalidContainerSize, 0, "input is smaller than the 32-byte DXBC header");
    }
    if (std::memcmp(data, "DXBC", 4) != 0) {
        fail(ErrorCode::InvalidMagic, 0, "DXBC magic is missing");
    }

    Cursor header(data, 0, size);
    std::uint32_t total_size = 0;
    std::uint32_t chunk_count = 0;
    if (!header.read_u32(24, total_size) || !header.read_u32(28, chunk_count)) {
        fail(ErrorCode::InvalidContainerSize, 24, "DXBC size/count header is truncated");
    }
    if (total_size != size) {
        fail(ErrorCode::InvalidContainerSize, 24,
             "total_size does not match the input byte length");
    }
    if (chunk_count == 0) {
        fail(ErrorCode::InvalidChunkCount, 28, "DXBC container has no chunks");
    }
    if (chunk_count > options.max_chunk_count) {
        fail(ErrorCode::InvalidChunkCount, 28,
             "DXBC chunk count exceeds the configured limit");
    }

    const std::uint64_t offset_table_size = mul_checked(
        chunk_count, 4u, ErrorCode::ChunkTableOverflow, 28,
        "chunk offset table size");
    const std::uint64_t data_start = add_checked(
        kHeaderSize, offset_table_size, ErrorCode::ChunkTableOverflow, 28,
        "chunk offset table end");
    if (data_start > size) {
        fail(ErrorCode::ChunkTableOutOfBounds, 28,
             "chunk offset table extends beyond the input");
    }

    std::vector<Chunk> chunks;
    chunks.reserve(chunk_count);
    for (std::uint32_t i = 0; i < chunk_count; ++i) {
        const std::uint64_t entry_rel = kHeaderSize + static_cast<std::uint64_t>(i) * 4u;
        std::uint32_t offset = 0;
        if (!header.read_u32(entry_rel, offset)) {
            fail(ErrorCode::ChunkTableOutOfBounds, entry_rel,
                 "chunk offset table entry is truncated");
        }
        if ((offset & 3u) != 0) {
            fail(ErrorCode::ChunkOffsetUnaligned, entry_rel,
                 "chunk offset is not four-byte aligned");
        }
        if (offset < data_start) {
            fail(ErrorCode::ChunkOffsetInHeader, entry_rel,
                 "chunk offset points back into the container header or offset table");
        }
        if (static_cast<std::uint64_t>(offset) + kChunkHeaderSize > total_size) {
            fail(ErrorCode::ChunkOutOfBounds, entry_rel,
                 "chunk header extends beyond total_size");
        }

        Cursor chunk_header(data, offset, size);
        std::uint32_t cc = 0;
        std::uint32_t chunk_size = 0;
        if (!chunk_header.read_u32(0, cc) || !chunk_header.read_u32(4, chunk_size)) {
            fail(ErrorCode::ChunkOutOfBounds, offset, "chunk header is truncated");
        }
        const std::uint64_t range_end = add_checked(
            static_cast<std::uint64_t>(offset) + kChunkHeaderSize, chunk_size,
            ErrorCode::ChunkRangeOverflow, offset, "chunk range end");
        if (range_end > total_size) {
            fail(ErrorCode::ChunkOutOfBounds, offset,
                 "chunk payload extends beyond total_size");
        }
        chunks.push_back(Chunk{i, cc, offset, chunk_size, range_end});
    }

    std::vector<Chunk> sorted = chunks;
    std::sort(sorted.begin(), sorted.end(), [](const Chunk& a, const Chunk& b) {
        if (a.offset != b.offset) {
            return a.offset < b.offset;
        }
        return a.end < b.end;
    });
    for (std::size_t i = 1; i < sorted.size(); ++i) {
        if (sorted[i].offset < sorted[i - 1].end) {
            throw Failure{ErrorCode::ChunkOverlap,
                          sorted[i].offset,
                          sorted[i].index,
                          "chunk ranges overlap or share the same header"};
        }
    }

    bool saw_shader = false;
    for (const Chunk& chunk : chunks) {
        if (chunk.fourcc == kRdef) {
            Cursor payload(data, static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize,
                           chunk.size);
            validate_rdef(chunk, payload,
                          static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize);
        } else if (is_signature_fourcc(chunk.fourcc)) {
            Cursor payload(data, static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize,
                           chunk.size);
            validate_signature(chunk, payload,
                               static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize);
        } else if (chunk.fourcc == kShdr || chunk.fourcc == kShex) {
            saw_shader = true;
            Cursor payload(data, static_cast<std::uint64_t>(chunk.offset) + kChunkHeaderSize,
                           chunk.size);
            validate_shader(chunk, payload, options);
        }
    }
    if (!saw_shader) {
        fail(ErrorCode::MissingShaderChunk, 0,
             "DXBC container has no SHDR or SHEX shader chunk");
    }

    result.valid = true;
    result.diagnostics.clear();
}

} // namespace

std::string_view to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "None";
    case ErrorCode::InputTooLarge: return "InputTooLarge";
    case ErrorCode::InvalidMagic: return "InvalidMagic";
    case ErrorCode::InvalidContainerSize: return "InvalidContainerSize";
    case ErrorCode::InvalidChunkCount: return "InvalidChunkCount";
    case ErrorCode::ChunkTableOverflow: return "ChunkTableOverflow";
    case ErrorCode::ChunkTableOutOfBounds: return "ChunkTableOutOfBounds";
    case ErrorCode::ChunkOffsetUnaligned: return "ChunkOffsetUnaligned";
    case ErrorCode::ChunkOffsetInHeader: return "ChunkOffsetInHeader";
    case ErrorCode::ChunkRangeOverflow: return "ChunkRangeOverflow";
    case ErrorCode::ChunkOutOfBounds: return "ChunkOutOfBounds";
    case ErrorCode::ChunkOverlap: return "ChunkOverlap";
    case ErrorCode::RdefMalformed: return "RdefMalformed";
    case ErrorCode::RdefOffsetOutOfBounds: return "RdefOffsetOutOfBounds";
    case ErrorCode::SignatureMalformed: return "SignatureMalformed";
    case ErrorCode::SignatureElementOutOfBounds: return "SignatureElementOutOfBounds";
    case ErrorCode::SignatureNameOutOfBounds: return "SignatureNameOutOfBounds";
    case ErrorCode::ShaderMalformed: return "ShaderMalformed";
    case ErrorCode::ShaderVersionInvalid: return "ShaderVersionInvalid";
    case ErrorCode::ShaderLengthInvalid: return "ShaderLengthInvalid";
    case ErrorCode::ShaderLengthMismatch: return "ShaderLengthMismatch";
    case ErrorCode::MissingShaderChunk: return "MissingShaderChunk";
    case ErrorCode::InstructionLengthZero: return "InstructionLengthZero";
    case ErrorCode::InstructionTruncated: return "InstructionTruncated";
    case ErrorCode::ExtendedOpcodeLimit: return "ExtendedOpcodeLimit";
    case ErrorCode::OperandTruncated: return "OperandTruncated";
    case ErrorCode::OperandIndexInvalid: return "OperandIndexInvalid";
    case ErrorCode::RegisterOutOfBounds: return "RegisterOutOfBounds";
    case ErrorCode::ConstantBufferOutOfBounds: return "ConstantBufferOutOfBounds";
    case ErrorCode::ControlFlowMismatch: return "ControlFlowMismatch";
    case ErrorCode::ControlFlowUnclosed: return "ControlFlowUnclosed";
    case ErrorCode::ControlFlowTooDeep: return "ControlFlowTooDeep";
    case ErrorCode::CaseOutsideSwitch: return "CaseOutsideSwitch";
    case ErrorCode::ElseOutsideIf: return "ElseOutsideIf";
    case ErrorCode::DuplicateElse: return "DuplicateElse";
    default: return "Unknown";
    }
}

Result check(const std::uint8_t* data, std::size_t size, const Options& options) {
    Result result;
    try {
        if (data == nullptr && size != 0) {
            throw Failure{ErrorCode::InvalidContainerSize, 0,
                          0,
                          "non-null input data pointer is required"};
        }
        validate_container(data, size, options, result);
    } catch (const Failure& failure) {
        result.valid = false;
        result.diagnostics.push_back(
            Diagnostic{failure.code, failure.offset, failure.chunk_index, failure.message});
    } catch (...) {
        result.valid = false;
        result.diagnostics.push_back(
            Diagnostic{ErrorCode::ShaderMalformed, 0, 0,
                       "unexpected internal failure while parsing untrusted input"});
    }
    return result;
}

Result check(const std::vector<std::uint8_t>& data, const Options& options) {
    return check(data.data(), data.size(), options);
}

} // namespace dxbc
