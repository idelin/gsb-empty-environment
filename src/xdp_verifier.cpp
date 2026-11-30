#include "ebpf/xdp_verifier.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ebpf::xdp {
namespace {

constexpr std::uint8_t kClassMask = 0x07U;
constexpr std::uint8_t kClassLd = 0x00U;
constexpr std::uint8_t kClassLdx = 0x01U;
constexpr std::uint8_t kClassSt = 0x02U;
constexpr std::uint8_t kClassStx = 0x03U;
constexpr std::uint8_t kClassAlu = 0x04U;
constexpr std::uint8_t kClassJmp = 0x05U;
constexpr std::uint8_t kClassJmp32 = 0x06U;
constexpr std::uint8_t kClassAlu64 = 0x07U;

constexpr std::uint8_t kModeMem = 0x60U;
constexpr std::uint8_t kSizeMask = 0x18U;
constexpr std::uint8_t kSizeW = 0x00U;
constexpr std::uint8_t kSizeH = 0x08U;
constexpr std::uint8_t kSizeB = 0x10U;
constexpr std::uint8_t kSizeDw = 0x18U;
constexpr std::uint8_t kSourceRegister = 0x08U;

constexpr std::uint8_t kOpMask = 0xf0U;
constexpr std::uint8_t kOpAdd = 0x00U;
constexpr std::uint8_t kOpSub = 0x10U;
constexpr std::uint8_t kOpMul = 0x20U;
constexpr std::uint8_t kOpDiv = 0x30U;
constexpr std::uint8_t kOpOr = 0x40U;
constexpr std::uint8_t kOpAnd = 0x50U;
constexpr std::uint8_t kOpLsh = 0x60U;
constexpr std::uint8_t kOpRsh = 0x70U;
constexpr std::uint8_t kOpNeg = 0x80U;
constexpr std::uint8_t kOpMod = 0x90U;
constexpr std::uint8_t kOpXor = 0xa0U;
constexpr std::uint8_t kOpMov = 0xb0U;
constexpr std::uint8_t kOpArsh = 0xc0U;
constexpr std::uint8_t kOpEnd = 0xd0U;

constexpr std::uint8_t kOpJa = 0x00U;
constexpr std::uint8_t kOpJeq = 0x10U;
constexpr std::uint8_t kOpJgt = 0x20U;
constexpr std::uint8_t kOpJge = 0x30U;
constexpr std::uint8_t kOpJset = 0x40U;
constexpr std::uint8_t kOpJne = 0x50U;
constexpr std::uint8_t kOpJsgt = 0x60U;
constexpr std::uint8_t kOpJsge = 0x70U;
constexpr std::uint8_t kOpCall = 0x80U;
constexpr std::uint8_t kOpExit = 0x90U;
constexpr std::uint8_t kOpJlt = 0xa0U;
constexpr std::uint8_t kOpJle = 0xb0U;
constexpr std::uint8_t kOpJslt = 0xc0U;
constexpr std::uint8_t kOpJsle = 0xd0U;

constexpr std::uint32_t kHelperXdpAdjustHead = 44U;
constexpr std::uint32_t kHelperXdpAdjustTail = 45U;
constexpr std::size_t kRegisterCount = 11U;
constexpr std::size_t kStackSlotCount = 64U;
constexpr std::size_t kStackSize = 512U;
constexpr std::int64_t kStackMin = -512;

constexpr std::uint8_t width_from_code(std::uint8_t code) {
    switch (code & kSizeMask) {
        case kSizeB:
            return 1U;
        case kSizeH:
            return 2U;
        case kSizeW:
            return 4U;
        case kSizeDw:
            return 8U;
        default:
            return 0U;
    }
}

enum class RegType : std::uint8_t {
    Uninitialized,
    Unknown,
    Scalar,
    Context,
    PacketPtr,
    PacketEnd,
    FramePtr,
};

bool is_pointer(RegType type) {
    return type == RegType::Context || type == RegType::PacketPtr ||
           type == RegType::PacketEnd || type == RegType::FramePtr;
}

}  // namespace
}  // namespace ebpf::xdp

// The internal state machine is deliberately kept out of the public header.
namespace ebpf::xdp {
namespace {

struct ScalarInfo {
    bool constant = false;
    std::uint64_t value = 0U;
    bool has_unsigned = false;
    std::uint64_t umin = 0U;
    std::uint64_t umax = 0U;
    bool has_signed = false;
    std::int64_t smin = 0;
    std::int64_t smax = 0;
};

struct Value {
    RegType type = RegType::Uninitialized;
    ScalarInfo scalar;
    std::uint64_t packet_id = 0U;
    std::int64_t off_min = 0;
    std::int64_t off_max = 0;
    std::int64_t var_min = 0;
    std::int64_t var_max = 0;
    std::uint64_t dynamic_token = 0U;
    bool exact_offset = false;
};

struct StackSlot {
    std::uint8_t initialized = 0U;
    Value value;
};

struct State {
    std::array<Value, kRegisterCount> regs{};
    std::array<StackSlot, kStackSlotCount> stack{};
    std::map<std::uint64_t, std::int64_t> packet_limits;
    std::map<std::uint64_t, std::int64_t> dynamic_limits;
    std::uint64_t packet_epoch = 1U;
};

ScalarInfo make_constant(std::uint64_t value) {
    ScalarInfo scalar;
    scalar.constant = true;
    scalar.value = value;
    scalar.has_unsigned = true;
    scalar.umin = value;
    scalar.umax = value;
    scalar.has_signed = true;
    scalar.smin = static_cast<std::int64_t>(value);
    scalar.smax = static_cast<std::int64_t>(value);
    return scalar;
}

ScalarInfo make_unsigned_range(std::uint64_t minimum, std::uint64_t maximum) {
    ScalarInfo scalar;
    scalar.has_unsigned = true;
    scalar.umin = minimum;
    scalar.umax = maximum;
    if (maximum <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        scalar.has_signed = true;
        scalar.smin = static_cast<std::int64_t>(minimum);
        scalar.smax = static_cast<std::int64_t>(maximum);
    }
    return scalar;
}

ScalarInfo make_unknown_scalar() {
    return ScalarInfo{};
}

ScalarInfo make_loaded_scalar(std::uint8_t width) {
    switch (width) {
        case 1U:
            return make_unsigned_range(0U, 0xffU);
        case 2U:
            return make_unsigned_range(0U, 0xffffU);
        case 4U:
            return make_unsigned_range(0U, 0xffffffffU);
        default:
            return make_unknown_scalar();
    }
}

Value make_scalar_value(const ScalarInfo& scalar = ScalarInfo{}) {
    Value value;
    value.type = RegType::Scalar;
    value.scalar = scalar;
    return value;
}

Value make_packet_pointer(std::uint64_t id, std::int64_t off_min,
                          std::int64_t off_max, bool exact) {
    Value value;
    value.type = RegType::PacketPtr;
    value.packet_id = id;
    value.off_min = off_min;
    value.off_max = off_max;
    value.exact_offset = exact;
    return value;
}

Value make_variable_pointer(std::uint64_t id, std::int64_t static_off,
                            std::int64_t var_min, std::int64_t var_max,
                            std::uint64_t token) {
    Value value;
    value.type = RegType::PacketPtr;
    value.packet_id = id;
    value.off_min = static_off + var_min;
    value.off_max = static_off + var_max;
    value.var_min = var_min;
    value.var_max = var_max;
    value.dynamic_token = token;
    value.exact_offset = false;
    return value;
}

Value make_packet_end(std::uint64_t id) {
    Value value;
    value.type = RegType::PacketEnd;
    value.packet_id = id;
    return value;
}

Value make_typed(RegType type) {
    Value value;
    value.type = type;
    return value;
}

bool same_value(const Value& left, const Value& right) {
    if (left.type != right.type) {
        return false;
    }
    switch (left.type) {
        case RegType::Scalar:
            return left.scalar.constant == right.scalar.constant &&
                   (!left.scalar.constant || left.scalar.value == right.scalar.value) &&
                   left.scalar.has_unsigned == right.scalar.has_unsigned &&
                   (!left.scalar.has_unsigned ||
                    (left.scalar.umin == right.scalar.umin &&
                     left.scalar.umax == right.scalar.umax)) &&
                   left.scalar.has_signed == right.scalar.has_signed &&
                   (!left.scalar.has_signed ||
                    (left.scalar.smin == right.scalar.smin &&
                     left.scalar.smax == right.scalar.smax));
        case RegType::PacketPtr:
            return left.packet_id == right.packet_id &&
                   left.off_min == right.off_min &&
                   left.off_max == right.off_max &&
                   left.var_min == right.var_min &&
                   left.var_max == right.var_max &&
                   left.dynamic_token == right.dynamic_token &&
                   left.exact_offset == right.exact_offset;
        case RegType::PacketEnd:
            return left.packet_id == right.packet_id;
        default:
            return true;
    }
}

Value merge_values(const Value& left, const Value& right) {
    if (same_value(left, right)) {
        return left;
    }
    if (left.type == RegType::Uninitialized || right.type == RegType::Uninitialized) {
        return Value{};
    }
    if (left.type != right.type) {
        return make_typed(RegType::Unknown);
    }
    switch (left.type) {
        case RegType::Scalar: {
            Value merged = make_scalar_value();
            merged.scalar.has_unsigned =
                left.scalar.has_unsigned && right.scalar.has_unsigned;
            if (merged.scalar.has_unsigned) {
                merged.scalar.umin = std::min(left.scalar.umin, right.scalar.umin);
                merged.scalar.umax = std::max(left.scalar.umax, right.scalar.umax);
            }
            merged.scalar.has_signed =
                left.scalar.has_signed && right.scalar.has_signed;
            if (merged.scalar.has_signed) {
                merged.scalar.smin = std::min(left.scalar.smin, right.scalar.smin);
                merged.scalar.smax = std::max(left.scalar.smax, right.scalar.smax);
            }
            return merged;
        }
        case RegType::PacketPtr:
            if (left.packet_id != right.packet_id) {
                return make_typed(RegType::Unknown);
            }
            if (left.exact_offset && right.exact_offset &&
                left.off_min == right.off_min) {
                return make_packet_pointer(left.packet_id, left.off_min,
                                           left.off_min, true);
            }
            if (!left.exact_offset && !right.exact_offset &&
                left.dynamic_token != 0U &&
                left.dynamic_token == right.dynamic_token &&
                left.var_min == right.var_min &&
                left.var_max == right.var_max) {
                const std::int64_t static_off = left.off_min - left.var_min;
                if (static_off == right.off_min - right.var_min) {
                    return make_variable_pointer(
                        left.packet_id, static_off, left.var_min, left.var_max,
                        left.dynamic_token);
                }
            }
            return make_packet_pointer(
                left.packet_id, std::min(left.off_min, right.off_min),
                std::max(left.off_max, right.off_max), false);
        case RegType::PacketEnd:
            if (left.packet_id != right.packet_id) {
                return make_typed(RegType::Unknown);
            }
            return left;
        case RegType::Context:
        case RegType::FramePtr:
            return left;
        case RegType::Uninitialized:
        case RegType::Unknown:
            return make_typed(RegType::Unknown);
    }
    return make_typed(RegType::Unknown);
}

bool checked_add(std::int64_t left, std::int64_t right, std::int64_t& result) {
    if ((right > 0 && left > std::numeric_limits<std::int64_t>::max() - right) ||
        (right < 0 && left < std::numeric_limits<std::int64_t>::min() - right)) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_sub(std::int64_t left, std::int64_t right, std::int64_t& result) {
    if ((right < 0 && left > std::numeric_limits<std::int64_t>::max() + right) ||
        (right > 0 && left < std::numeric_limits<std::int64_t>::min() + right)) {
        return false;
    }
    result = left - right;
    return true;
}

std::uint64_t saturating_add_u64(std::uint64_t left, std::uint64_t right) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return left + right;
}

std::uint64_t saturating_sub_u64(std::uint64_t left, std::uint64_t right) {
    return left < right ? 0U : left - right;
}

std::int64_t saturating_add_i64(std::int64_t left, std::int64_t right) {
    std::int64_t result = 0;
    if (!checked_add(left, right, result)) {
        return right >= 0 ? std::numeric_limits<std::int64_t>::max()
                          : std::numeric_limits<std::int64_t>::min();
    }
    return result;
}

std::int64_t saturating_sub_i64(std::int64_t left, std::int64_t right) {
    std::int64_t result = 0;
    if (!checked_sub(left, right, result)) {
        return right < 0 ? std::numeric_limits<std::int64_t>::max()
                         : std::numeric_limits<std::int64_t>::min();
    }
    return result;
}

enum class CmpOp : std::uint8_t {
    Jeq,
    Jgt,
    Jge,
    Jset,
    Jne,
    Jsgt,
    Jsge,
    Jlt,
    Jle,
    Jslt,
    Jsle,
};

CmpOp invert_cmp(CmpOp op) {
    switch (op) {
        case CmpOp::Jeq:
            return CmpOp::Jne;
        case CmpOp::Jne:
            return CmpOp::Jeq;
        case CmpOp::Jgt:
            return CmpOp::Jle;
        case CmpOp::Jle:
            return CmpOp::Jgt;
        case CmpOp::Jge:
            return CmpOp::Jlt;
        case CmpOp::Jlt:
            return CmpOp::Jge;
        case CmpOp::Jsgt:
            return CmpOp::Jsle;
        case CmpOp::Jsle:
            return CmpOp::Jsgt;
        case CmpOp::Jsge:
            return CmpOp::Jslt;
        case CmpOp::Jslt:
            return CmpOp::Jsge;
        case CmpOp::Jset:
            return CmpOp::Jset;
    }
    return op;
}

std::optional<CmpOp> cmp_from_op(std::uint8_t op) {
    switch (op) {
        case kOpJeq:
            return CmpOp::Jeq;
        case kOpJgt:
            return CmpOp::Jgt;
        case kOpJge:
            return CmpOp::Jge;
        case kOpJset:
            return CmpOp::Jset;
        case kOpJne:
            return CmpOp::Jne;
        case kOpJsgt:
            return CmpOp::Jsgt;
        case kOpJsge:
            return CmpOp::Jsge;
        case kOpJlt:
            return CmpOp::Jlt;
        case kOpJle:
            return CmpOp::Jle;
        case kOpJslt:
            return CmpOp::Jslt;
        case kOpJsle:
            return CmpOp::Jsle;
        default:
            return std::nullopt;
    }
}

ScalarInfo scalar_binary(const ScalarInfo& left, const ScalarInfo& right,
                         std::uint8_t op, bool is32) {
    if (left.constant && right.constant) {
        const std::uint64_t mask =
            is32 ? 0xffffffffULL : std::numeric_limits<std::uint64_t>::max();
        const std::uint64_t a = left.value & mask;
        const std::uint64_t b = right.value & mask;
        std::uint64_t result = 0U;
        switch (op) {
            case kOpAdd:
                result = (a + b) & mask;
                break;
            case kOpSub:
                result = (a - b) & mask;
                break;
            case kOpMul:
                result = (a * b) & mask;
                break;
            case kOpDiv:
                result = b == 0U ? 0U : ((a / b) & mask);
                break;
            case kOpOr:
                result = (a | b) & mask;
                break;
            case kOpAnd:
                result = (a & b) & mask;
                break;
            case kOpLsh: {
                const std::uint64_t limit = is32 ? 32U : 64U;
                result = b >= limit ? 0U : ((a << b) & mask);
                break;
            }
            case kOpRsh: {
                const std::uint64_t limit = is32 ? 32U : 64U;
                result = b >= limit ? 0U : ((a >> b) & mask);
                break;
            }
            case kOpNeg:
                result = (0U - a) & mask;
                break;
            case kOpMod:
                result = b == 0U ? 0U : ((a % b) & mask);
                break;
            case kOpXor:
                result = (a ^ b) & mask;
                break;
            case kOpMov:
                result = b & mask;
                break;
            case kOpArsh: {
                const std::uint64_t limit = is32 ? 32U : 64U;
                if (b >= limit) {
                    result = 0U;
                } else if (is32) {
                    const std::int32_t signed_a = static_cast<std::int32_t>(a);
                    result = static_cast<std::uint32_t>(signed_a >> b);
                } else {
                    const std::int64_t signed_a = static_cast<std::int64_t>(a);
                    result = static_cast<std::uint64_t>(signed_a >> b);
                }
                result &= mask;
                break;
            }
            default:
                return make_unknown_scalar();
        }
        return make_constant(result);
    }

    if (op == kOpMov) {
        if (is32) {
            if (right.constant) {
                return make_constant(static_cast<std::uint32_t>(right.value));
            }
            if (right.has_unsigned &&
                right.umax <= std::numeric_limits<std::uint32_t>::max()) {
                return right;
            }
            return make_unsigned_range(0U, std::numeric_limits<std::uint32_t>::max());
        }
        return right;
    }

    if (op == kOpAnd && right.constant) {
        const std::uint64_t mask =
            is32 ? (right.value & 0xffffffffULL) : right.value;
        std::uint64_t maximum = mask;
        if (left.has_unsigned) {
            maximum = std::min(mask, left.umax);
        }
        return make_unsigned_range(0U, maximum);
    }

    if ((op == kOpAdd || op == kOpSub) && right.constant) {
        const std::uint64_t amount = is32 ? (right.value & 0xffffffffULL) : right.value;
        ScalarInfo result = left;
        result.constant = false;
        if (result.has_unsigned) {
            result.umin = op == kOpAdd ? saturating_add_u64(result.umin, amount)
                                       : saturating_sub_u64(result.umin, amount);
            result.umax = op == kOpAdd ? saturating_add_u64(result.umax, amount)
                                       : saturating_sub_u64(result.umax, amount);
        }
        if (result.has_signed) {
            const std::int64_t signed_amount = static_cast<std::int64_t>(amount);
            result.smin = op == kOpAdd ? saturating_add_i64(result.smin, signed_amount)
                                       : saturating_sub_i64(result.smin, signed_amount);
            result.smax = op == kOpAdd ? saturating_add_i64(result.smax, signed_amount)
                                       : saturating_sub_i64(result.smax, signed_amount);
        }
        if (is32) {
            if (result.has_unsigned) {
                result.umin &= 0xffffffffULL;
                result.umax &= 0xffffffffULL;
            }
            if (result.has_signed) {
                result.smin = static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(result.smin));
                result.smax = static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(result.smax));
            }
        }
        return result;
    }

    if ((op == kOpLsh || op == kOpRsh || op == kOpArsh) && right.constant) {
        const std::uint64_t shift = is32 ? (right.value & 31U) : right.value;
        if ((!is32 && right.value >= 64U) || (is32 && right.value >= 32U)) {
            return make_unknown_scalar();
        }
        ScalarInfo result = left;
        result.constant = false;
        if (op == kOpLsh) {
            if (result.has_unsigned) {
                result.umin = result.umin > (std::numeric_limits<std::uint64_t>::max() >> shift)
                                  ? std::numeric_limits<std::uint64_t>::max()
                                  : result.umin << shift;
                result.umax = result.umax > (std::numeric_limits<std::uint64_t>::max() >> shift)
                                  ? std::numeric_limits<std::uint64_t>::max()
                                  : result.umax << shift;
            }
            if (result.has_unsigned &&
                result.umax <= static_cast<std::uint64_t>(
                                   std::numeric_limits<std::int64_t>::max())) {
                result.has_signed = true;
                result.smin = static_cast<std::int64_t>(result.umin);
                result.smax = static_cast<std::int64_t>(result.umax);
            } else {
                result.has_signed = false;
            }
        } else if (op == kOpRsh && result.has_unsigned) {
            result.umin >>= shift;
            result.umax >>= shift;
            result.has_signed = true;
            result.smin = static_cast<std::int64_t>(result.umin);
            result.smax = static_cast<std::int64_t>(result.umax);
        } else {
            result.has_unsigned = false;
            result.has_signed = false;
        }
        return result;
    }

    if (is32) {
        return make_unsigned_range(0U, std::numeric_limits<std::uint32_t>::max());
    }
    return make_unknown_scalar();
}

class VerifierImpl {
public:
    VerifierImpl(const bpf_insn* instructions, std::size_t count, Options options)
        : instructions_(instructions), count_(count), options_(options) {
        if (options_.max_issues == 0U) {
            options_.max_issues = 1U;
        }
    }

    Result run() {
        if (instructions_ == nullptr || count_ == 0U) {
            add_issue(ErrorCode::InvalidProgram, 0U,
                      "instruction stream must contain at least one instruction");
            return finish();
        }
        if (options_.max_packet_offset >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            add_issue(ErrorCode::InvalidProgram, 0U,
                      "max_packet_offset does not fit in a signed 64-bit offset");
            return finish();
        }
        max_packet_offset_ = static_cast<std::int64_t>(options_.max_packet_offset);

        continuation_.assign(count_, false);
        if (!decode_stream()) {
            return finish();
        }
        if (!build_cfg()) {
            return finish();
        }
        if (!verify_order()) {
            return finish();
        }
        verify_dataflow();
        return finish();
    }

private:
    void add_issue(ErrorCode code, std::size_t pc, std::string message) {
        if (issues_.size() >= options_.max_issues) {
            return;
        }
        issues_.push_back(Issue{code, pc, std::move(message)});
    }

    bool fail(ErrorCode code, std::size_t pc, std::string message) {
        add_issue(code, pc, std::move(message));
        return false;
    }

    Result finish() {
        Result result;
        result.ok = issues_.empty();
        result.issues = std::move(issues_);
        return result;
    }

    bool decode_stream() {
        for (std::size_t pc = 0U; pc < count_;) {
            const bpf_insn& insn = instructions_[pc];
            if ((insn.code & kClassMask) == kClassLd) {
                if (insn.code != 0x18U) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "only 64-bit immediate loads are supported in the LD class");
                    return false;
                }
                if (pc + 1U >= count_) {
                    fail(ErrorCode::InvalidInstruction, pc,
                         "64-bit immediate load is missing its second slot");
                    return false;
                }
                if (instructions_[pc + 1U].code != 0U) {
                    fail(ErrorCode::InvalidInstruction, pc + 1U,
                         "invalid continuation slot for a 64-bit immediate load");
                    return false;
                }
                if (insn.src_reg != 0U) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "map and pseudo 64-bit loads are not supported");
                    return false;
                }
                continuation_[pc + 1U] = true;
                pc += 2U;
                continue;
            }
            if (insn.code == 0U) {
                fail(ErrorCode::InvalidInstruction, pc,
                     "unexpected instruction continuation slot");
                return false;
            }
            ++pc;
        }
        return true;
    }

    bool valid_register(std::uint8_t reg, std::size_t pc) {
        if (reg >= kRegisterCount) {
            fail(ErrorCode::InvalidRegister, pc,
                 "register index " + std::to_string(reg) + " is outside R0..R10");
            return false;
        }
        return true;
    }

    bool is_conditional(std::uint8_t op) {
        return op != kOpJa && op != kOpCall && op != kOpExit;
    }

    bool jump_target(std::size_t pc, std::size_t& target) {
        const std::int64_t raw =
            static_cast<std::int64_t>(pc) + 1 +
            static_cast<std::int64_t>(instructions_[pc].off);
        if (raw < 0 || raw >= static_cast<std::int64_t>(count_)) {
            fail(ErrorCode::InvalidJump, pc, "jump target is outside the program");
            return false;
        }
        target = static_cast<std::size_t>(raw);
        if (continuation_[target]) {
            fail(ErrorCode::InvalidJump, pc,
                 "jump target points into a 64-bit immediate continuation slot");
            return false;
        }
        return true;
    }

    bool add_edge(std::size_t from, std::size_t to) {
        if (to >= count_) {
            fail(ErrorCode::InvalidJump, from,
                 "control flow falls off the end of the program");
            return false;
        }
        edges_[from].push_back(to);
        return true;
    }

    bool build_cfg() {
        edges_.assign(count_, {});
        for (std::size_t pc = 0U; pc < count_;) {
            if (continuation_[pc]) {
                ++pc;
                continue;
            }
            const bpf_insn& insn = instructions_[pc];
            if (!valid_register(insn.dst_reg, pc) ||
                !valid_register(insn.src_reg, pc)) {
                return false;
            }
            const std::uint8_t cls = static_cast<std::uint8_t>(insn.code & kClassMask);
            const std::uint8_t op = static_cast<std::uint8_t>(insn.code & kOpMask);

            if (cls == kClassLd) {
                if (pc + 2U >= count_) {
                    fail(ErrorCode::InvalidJump, pc,
                         "64-bit immediate load does not have a following instruction");
                    return false;
                }
                if (!add_edge(pc, pc + 2U)) {
                    return false;
                }
                pc += 2U;
                continue;
            }

            if (cls == kClassJmp || cls == kClassJmp32) {
                if (cls == kClassJmp32 && !is_conditional(op)) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "JMP32 only supports conditional jumps");
                    return false;
                }
                if (op == kOpExit) {
                    if (insn.code != (kClassJmp | kOpExit) || insn.dst_reg != 0U ||
                        insn.src_reg != 0U || insn.off != 0 || insn.imm != 0) {
                        fail(ErrorCode::InvalidInstruction, pc,
                             "EXIT has non-zero reserved fields");
                        return false;
                    }
                    ++pc;
                    continue;
                }
                if (op == kOpCall) {
                    if (insn.src_reg != 0U || insn.dst_reg != 0U ||
                        insn.off != 0) {
                        fail(ErrorCode::UnsupportedInstruction, pc,
                             "CALL has non-zero reserved register or offset fields");
                        return false;
                    }
                    if (!add_edge(pc, pc + 1U)) {
                        return false;
                    }
                    ++pc;
                    continue;
                }
                if (op == kOpJa) {
                    if (insn.dst_reg != 0U || insn.src_reg != 0U ||
                        insn.imm != 0) {
                        fail(ErrorCode::InvalidInstruction, pc,
                             "JA has non-zero reserved fields");
                        return false;
                    }
                    std::size_t target = 0U;
                    if (!jump_target(pc, target) || !add_edge(pc, target)) {
                        return false;
                    }
                    ++pc;
                    continue;
                }
                if (!is_conditional(op) || !cmp_from_op(op).has_value()) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "unknown jump opcode");
                    return false;
                }
                if ((insn.code & kSourceRegister) == 0U &&
                    insn.src_reg != 0U) {
                    fail(ErrorCode::InvalidInstruction, pc,
                         "immediate jump has a non-zero source register");
                    return false;
                }
                std::size_t target = 0U;
                if (!jump_target(pc, target) ||
                    !add_edge(pc, target) || !add_edge(pc, pc + 1U)) {
                    return false;
                }
                ++pc;
                continue;
            }

            if (cls == kClassLdx || cls == kClassSt || cls == kClassStx) {
                if ((insn.code & 0xe0U) != kModeMem ||
                    width_from_code(insn.code) == 0U) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "only MEM load/store operations are supported");
                    return false;
                }
                if (cls == kClassSt && insn.src_reg != 0U) {
                    fail(ErrorCode::InvalidInstruction, pc,
                         "immediate store has a non-zero source register");
                    return false;
                }
            } else if (cls == kClassAlu || cls == kClassAlu64) {
                const bool known_opcode =
                    op == kOpAdd || op == kOpSub || op == kOpMul ||
                    op == kOpDiv || op == kOpOr || op == kOpAnd ||
                    op == kOpLsh || op == kOpRsh || op == kOpNeg ||
                    op == kOpMod || op == kOpXor || op == kOpMov ||
                    op == kOpArsh || op == kOpEnd;
                if (!known_opcode) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "unknown ALU opcode");
                    return false;
                }
                if (op == kOpEnd && cls == kClassAlu64) {
                    fail(ErrorCode::UnsupportedInstruction, pc,
                         "byte-order conversion is only valid in ALU32");
                    return false;
                }
                if (op != kOpEnd && (insn.code & kSourceRegister) == 0U &&
                    insn.src_reg != 0U) {
                    fail(ErrorCode::InvalidInstruction, pc,
                         "immediate ALU instruction has a non-zero source register");
                    return false;
                }
            } else {
                fail(ErrorCode::UnsupportedInstruction, pc,
                     "unsupported eBPF instruction class");
                return false;
            }

            if (!add_edge(pc, pc + 1U)) {
                return false;
            }
            ++pc;
        }
        return true;
    }

    bool verify_order() {
        std::vector<std::uint8_t> color(count_, 0U);
        std::function<bool(std::size_t)> visit = [&](std::size_t node) {
            if (color[node] == 1U) {
                return fail(ErrorCode::ControlFlowCycle, node,
                            "control-flow graph contains a cycle");
            }
            if (color[node] == 2U) {
                return true;
            }
            color[node] = 1U;
            for (const std::size_t next : edges_[node]) {
                if (!visit(next)) {
                    return false;
                }
            }
            color[node] = 2U;
            return true;
        };
        for (std::size_t pc = 0U; pc < count_; ++pc) {
            if (!visit(pc)) {
                return false;
            }
        }

        std::vector<bool> seen(count_, false);
        std::function<void(std::size_t)> append = [&](std::size_t node) {
            if (seen[node]) {
                return;
            }
            seen[node] = true;
            for (const std::size_t next : edges_[node]) {
                append(next);
            }
            order_.push_back(node);
        };
        append(0U);
        std::reverse(order_.begin(), order_.end());
        return true;
    }

    State initial_state() const {
        State state;
        state.regs[1] = make_typed(RegType::Context);
        state.regs[10] = make_typed(RegType::FramePtr);
        return state;
    }

    bool require_initialized(const State& state, std::uint8_t reg, std::size_t pc,
                             const char* where) {
        const RegType type = state.regs[reg].type;
        if (type == RegType::Uninitialized || type == RegType::Unknown) {
            fail(ErrorCode::UninitializedRegister, pc,
                 std::string(where) + " reads uninitialized or incompatible R" +
                     std::to_string(reg));
            return false;
        }
        return true;
    }

    bool write_register(State& state, std::uint8_t reg, Value value,
                        std::size_t pc) {
        if (reg == 10U) {
            fail(ErrorCode::InvalidRegister, pc, "R10 is read-only");
            return false;
        }
        state.regs[reg] = std::move(value);
        return true;
    }

    bool stack_address(std::int64_t offset, std::uint8_t width,
                       std::size_t pc) {
        const std::int64_t end = offset + static_cast<std::int64_t>(width);
        if (offset < kStackMin || end > 0) {
            fail(ErrorCode::StackOutOfBounds, pc,
                 "stack access [" + std::to_string(offset) + ", " +
                     std::to_string(end) + ") is outside [-512, 0)");
            return false;
        }
        const std::int64_t signed_width = static_cast<std::int64_t>(width);
        if (offset % signed_width != 0) {
            fail(ErrorCode::StackMisaligned, pc,
                 "stack access is not aligned to its access width");
            return false;
        }
        return true;
    }

    bool stack_read(State& state, std::int64_t offset, std::uint8_t width,
                    std::size_t pc, Value& result) {
        if (!stack_address(offset, width, pc)) {
            return false;
        }
        const std::size_t first_byte =
            static_cast<std::size_t>(offset + static_cast<std::int64_t>(kStackSize));
        for (std::size_t index = 0U; index < width; ++index) {
            const std::size_t byte = first_byte + index;
            const std::size_t slot = byte / 8U;
            const std::uint8_t bit = static_cast<std::uint8_t>(1U << (byte % 8U));
            if ((state.stack[slot].initialized & bit) == 0U) {
                fail(ErrorCode::StackUninitialized, pc,
                     "stack read reads bytes that were never initialized");
                return false;
            }
        }
        if (width == 8U && offset % 8 == 0) {
            const std::size_t slot =
                static_cast<std::size_t>((offset + static_cast<std::int64_t>(kStackSize)) /
                                         8);
            if (state.stack[slot].value.type != RegType::Uninitialized &&
                state.stack[slot].value.type != RegType::Unknown) {
                result = state.stack[slot].value;
                return true;
            }
        }
        result = make_scalar_value(make_loaded_scalar(width));
        return true;
    }

    bool stack_write(State& state, std::int64_t offset, std::uint8_t width,
                     const Value& source, std::size_t pc) {
        if (!stack_address(offset, width, pc)) {
            return false;
        }
        if (width != 8U && is_pointer(source.type)) {
            fail(ErrorCode::TypeMismatch, pc,
                 "pointer values must be spilled with a full 64-bit stack store");
            return false;
        }
        const std::size_t first_byte =
            static_cast<std::size_t>(offset + static_cast<std::int64_t>(kStackSize));
        const std::size_t slot = first_byte / 8U;
        const std::uint8_t intra = static_cast<std::uint8_t>(first_byte % 8U);
        const std::uint8_t mask =
            width == 8U
                ? 0xffU
                : static_cast<std::uint8_t>(
                      ((static_cast<std::uint16_t>(1U) << width) - 1U) << intra);

        if (width == 8U) {
            state.stack[slot].initialized = 0xffU;
            state.stack[slot].value = source;
            return true;
        }
        if (state.stack[slot].initialized != 0xffU) {
            state.stack[slot].value = make_scalar_value();
        } else {
            state.stack[slot].value = make_scalar_value();
        }
        state.stack[slot].initialized =
            static_cast<std::uint8_t>(state.stack[slot].initialized | mask);
        return true;
    }

    void invalidate_stack_pointers(State& state) {
        for (StackSlot& slot : state.stack) {
            if (slot.value.type == RegType::PacketPtr ||
                slot.value.type == RegType::PacketEnd ||
                slot.value.type == RegType::Unknown) {
                slot = StackSlot{};
            }
        }
    }

    bool merge_states(State& destination, const State& source, std::size_t pc) {
        if (destination.packet_epoch != source.packet_epoch) {
            fail(ErrorCode::PacketStateMismatch, pc,
                 "packet generation differs between control-flow paths");
            return false;
        }
        for (std::size_t reg = 0U; reg < kRegisterCount; ++reg) {
            destination.regs[reg] =
                merge_values(destination.regs[reg], source.regs[reg]);
        }
        for (std::size_t slot = 0U; slot < kStackSlotCount; ++slot) {
            StackSlot& left = destination.stack[slot];
            const StackSlot& right = source.stack[slot];
            const std::uint8_t initialized =
                static_cast<std::uint8_t>(left.initialized & right.initialized);
            if (initialized == 0U) {
                left = StackSlot{};
                continue;
            }
            if (initialized != left.initialized) {
                left.value = make_scalar_value();
            } else if (!same_value(left.value, right.value)) {
                if (left.value.type == RegType::Scalar &&
                    right.value.type == RegType::Scalar) {
                    left.value = make_scalar_value();
                } else {
                    left.value = make_typed(RegType::Unknown);
                }
            }
            left.initialized = initialized;
        }

        std::map<std::uint64_t, std::int64_t> merged_limits;
        for (const auto& entry : destination.packet_limits) {
            const auto other = source.packet_limits.find(entry.first);
            const std::int64_t other_limit =
                other == source.packet_limits.end() ? 0 : other->second;
            merged_limits.emplace(entry.first,
                                  std::min(entry.second, other_limit));
        }
        for (const auto& entry : source.packet_limits) {
            if (destination.packet_limits.find(entry.first) ==
                destination.packet_limits.end()) {
                merged_limits.emplace(entry.first, 0);
            }
        }
        destination.packet_limits = std::move(merged_limits);

        std::map<std::uint64_t, std::int64_t> merged_dynamic_limits;
        for (const auto& entry : destination.dynamic_limits) {
            const auto other = source.dynamic_limits.find(entry.first);
            const std::int64_t other_limit =
                other == source.dynamic_limits.end() ? 0 : other->second;
            merged_dynamic_limits.emplace(entry.first,
                                          std::min(entry.second, other_limit));
        }
        for (const auto& entry : source.dynamic_limits) {
            if (destination.dynamic_limits.find(entry.first) ==
                destination.dynamic_limits.end()) {
                merged_dynamic_limits.emplace(entry.first, 0);
            }
        }
        destination.dynamic_limits = std::move(merged_dynamic_limits);
        return true;
    }

    bool check_packet_fresh(const State& state, const Value& value,
                            std::size_t pc) {
        if ((value.type == RegType::PacketPtr ||
             value.type == RegType::PacketEnd) &&
            value.packet_id != state.packet_epoch) {
            fail(ErrorCode::StalePacketState, pc,
                 "packet pointer/end belongs to an invalidated packet generation");
            return false;
        }
        return true;
    }

    bool packet_access(State& state, const Value& base, std::int64_t instruction_off,
                       std::uint8_t width, std::size_t pc, const char* operation) {
        if (!check_packet_fresh(state, base, pc)) {
            return false;
        }
        if (base.type != RegType::PacketPtr) {
            fail(ErrorCode::TypeMismatch, pc,
                 std::string(operation) + " requires a packet pointer base");
            return false;
        }
        std::int64_t start = 0;
        std::int64_t end = 0;
        if (!checked_add(base.off_min, instruction_off, start) ||
            !checked_add(base.off_max, instruction_off, end) ||
            !checked_add(end, static_cast<std::int64_t>(width), end)) {
            fail(ErrorCode::PointerArithmeticOverflow, pc,
                 "packet access offset overflows 64-bit pointer arithmetic");
            return false;
        }
        if (start < 0 || end > max_packet_offset_) {
            fail(ErrorCode::PacketAccessOutOfBounds, pc,
                 "packet access is outside the supported packet offset");
            return false;
        }
        if (base.exact_offset) {
            const auto limit = state.packet_limits.find(base.packet_id);
            const std::int64_t verified =
                limit == state.packet_limits.end() ? 0 : limit->second;
            if (end > verified) {
                fail(ErrorCode::PacketAccessOutOfBounds, pc,
                     "packet access [" + std::to_string(start) + ", " +
                         std::to_string(end) + ") exceeds verified range [0, " +
                         std::to_string(verified) + ")");
                return false;
            }
            return true;
        }
        if (base.dynamic_token == 0U || base.var_min < 0) {
            fail(ErrorCode::TypeMismatch, pc,
                 "packet access through an unconstrained variable-offset pointer");
            return false;
        }
        const std::int64_t static_off = base.off_min - base.var_min;
        std::int64_t required = 0;
        if (!checked_add(static_off, instruction_off, required) ||
            !checked_add(required, static_cast<std::int64_t>(width), required)) {
            fail(ErrorCode::PointerArithmeticOverflow, pc,
                 "dynamic packet access width overflows 64-bit arithmetic");
            return false;
        }
        const auto limit = state.dynamic_limits.find(base.dynamic_token);
        const std::int64_t verified =
            limit == state.dynamic_limits.end() ? 0 : limit->second;
        if (required > verified) {
            fail(ErrorCode::PacketAccessOutOfBounds, pc,
                 "dynamic packet access needs " + std::to_string(required) +
                     " bytes but only " + std::to_string(verified) +
                     " are proven for this offset expression");
            return false;
        }
        return true;
    }

    bool add_pointer_delta(State& state, std::uint8_t dst, const Value& source,
                           bool subtract, bool is32, std::size_t pc) {
        Value& pointer = state.regs[dst];
        if (!check_packet_fresh(state, pointer, pc)) {
            return false;
        }
        if (pointer.type != RegType::PacketPtr) {
            fail(ErrorCode::TypeMismatch, pc,
                 "pointer arithmetic is only supported on packet data pointers");
            return false;
        }
        if (is32) {
            fail(ErrorCode::TruncatedPointerComparison, pc,
                 "32-bit ALU operation would truncate a 64-bit packet pointer");
            return false;
        }
        if (source.type != RegType::Scalar) {
            fail(ErrorCode::TypeMismatch, pc,
                 "packet pointer arithmetic requires a scalar offset");
            return false;
        }
        if (!source.scalar.constant &&
            (!source.scalar.has_unsigned || !source.scalar.has_signed)) {
            fail(ErrorCode::PointerArithmetic, pc,
                 "variable packet offset has no bounded 64-bit value");
            return false;
        }

        std::int64_t delta_min = 0;
        std::int64_t delta_max = 0;
        if (source.scalar.constant) {
            if (source.scalar.value >
                static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "packet offset constant does not fit in a signed 64-bit value");
                return false;
            }
            delta_min = static_cast<std::int64_t>(source.scalar.value);
            delta_max = delta_min;
        } else {
            if (source.scalar.smin < 0) {
                fail(ErrorCode::PointerArithmetic, pc,
                     "variable packet offset may be negative");
                return false;
            }
            if (source.scalar.umax >
                static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "variable packet offset exceeds signed 64-bit range");
                return false;
            }
            delta_min = source.scalar.smin;
            delta_max = static_cast<std::int64_t>(source.scalar.umax);
        }

        std::int64_t new_min = 0;
        std::int64_t new_max = 0;
        if (!subtract) {
            if (delta_min < 0) {
                fail(ErrorCode::PointerArithmetic, pc,
                     "packet pointer offset may become negative");
                return false;
            }
            if (!checked_add(pointer.off_min, delta_min, new_min) ||
                !checked_add(pointer.off_max, delta_max, new_max)) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "packet pointer addition overflows 64 bits");
                return false;
            }
        } else {
            if (!checked_sub(pointer.off_min, delta_max, new_min) ||
                !checked_sub(pointer.off_max, delta_min, new_max)) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "packet pointer subtraction overflows 64 bits");
                return false;
            }
        }
        if (new_min < 0) {
            fail(ErrorCode::PointerArithmetic, pc,
                 "packet pointer offset is negative");
            return false;
        }
        if (new_max > max_packet_offset_) {
            fail(ErrorCode::PointerArithmeticOverflow, pc,
                 "packet pointer offset exceeds MAX_PACKET_OFF");
            return false;
        }

        if (!source.scalar.constant) {
            if (subtract) {
                fail(ErrorCode::PointerArithmetic, pc,
                     "variable packet pointer subtraction cannot be bounded");
                return false;
            }
            std::int64_t old_static = 0;
            std::int64_t old_var_min = 0;
            std::int64_t old_var_max = 0;
            if (pointer.exact_offset) {
                old_static = pointer.off_min;
            } else if (pointer.dynamic_token != 0U) {
                old_static = pointer.off_min - pointer.var_min;
                old_var_min = pointer.var_min;
                old_var_max = pointer.var_max;
            } else {
                old_var_min = pointer.off_min;
                old_var_max = pointer.off_max;
            }
            std::int64_t new_var_min = 0;
            std::int64_t new_var_max = 0;
            if (!checked_add(old_var_min, delta_min, new_var_min) ||
                !checked_add(old_var_max, delta_max, new_var_max)) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "variable packet offset overflows 64 bits");
                return false;
            }
            if (next_dynamic_token_ ==
                std::numeric_limits<std::uint64_t>::max()) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "dynamic packet offset token counter overflow");
                return false;
            }
            ++next_dynamic_token_;
            Value variable = make_variable_pointer(
                pointer.packet_id, old_static, new_var_min, new_var_max,
                next_dynamic_token_);
            variable.off_min = new_min;
            variable.off_max = new_max;
            pointer = variable;
            return true;
        }

        if (!pointer.exact_offset && pointer.dynamic_token != 0U &&
            pointer.var_min >= 0) {
            const std::int64_t new_static = new_min - pointer.var_min;
            if (new_static < 0) {
                pointer.dynamic_token = 0U;
                pointer.var_min = 0;
                pointer.var_max = 0;
            }
        }
        pointer.off_min = new_min;
        pointer.off_max = new_max;
        return true;
    }

    bool update_scalar_from_comparison(Value& value, const Value& constant_value,
                                       CmpOp op) {
        if (value.type != RegType::Scalar || !constant_value.scalar.constant) {
            return true;
        }
        const std::uint64_t constant = constant_value.scalar.value;
        const std::int64_t signed_constant =
            static_cast<std::int64_t>(constant);
        ScalarInfo& scalar = value.scalar;
        switch (op) {
            case CmpOp::Jeq:
                value.scalar = make_constant(constant);
                return true;
            case CmpOp::Jne:
            case CmpOp::Jset:
                return true;
            case CmpOp::Jgt:
                if (!scalar.has_unsigned) {
                    scalar.has_unsigned = true;
                    scalar.umin = 0U;
                    scalar.umax = std::numeric_limits<std::uint64_t>::max();
                }
                scalar.umin = std::max(
                    scalar.umin,
                    constant == std::numeric_limits<std::uint64_t>::max()
                        ? constant
                        : constant + 1U);
                break;
            case CmpOp::Jge:
                if (!scalar.has_unsigned) {
                    scalar.has_unsigned = true;
                    scalar.umin = 0U;
                    scalar.umax = std::numeric_limits<std::uint64_t>::max();
                }
                scalar.umin = std::max(scalar.umin, constant);
                break;
            case CmpOp::Jlt:
                if (!scalar.has_unsigned) {
                    scalar.has_unsigned = true;
                    scalar.umin = 0U;
                    scalar.umax = std::numeric_limits<std::uint64_t>::max();
                }
                scalar.umax = std::min(
                    scalar.umax, constant == 0U ? 0U : constant - 1U);
                break;
            case CmpOp::Jle:
                if (!scalar.has_unsigned) {
                    scalar.has_unsigned = true;
                    scalar.umin = 0U;
                    scalar.umax = std::numeric_limits<std::uint64_t>::max();
                }
                scalar.umax = std::min(scalar.umax, constant);
                break;
            case CmpOp::Jsgt:
                if (!scalar.has_signed) {
                    scalar.has_signed = true;
                    scalar.smin = std::numeric_limits<std::int64_t>::min();
                    scalar.smax = std::numeric_limits<std::int64_t>::max();
                }
                scalar.smin = std::max(
                    scalar.smin,
                    signed_constant == std::numeric_limits<std::int64_t>::max()
                        ? signed_constant
                        : signed_constant + 1);
                break;
            case CmpOp::Jsge:
                if (!scalar.has_signed) {
                    scalar.has_signed = true;
                    scalar.smin = std::numeric_limits<std::int64_t>::min();
                    scalar.smax = std::numeric_limits<std::int64_t>::max();
                }
                scalar.smin = std::max(scalar.smin, signed_constant);
                break;
            case CmpOp::Jslt:
                if (!scalar.has_signed) {
                    scalar.has_signed = true;
                    scalar.smin = std::numeric_limits<std::int64_t>::min();
                    scalar.smax = std::numeric_limits<std::int64_t>::max();
                }
                scalar.smax = std::min(
                    scalar.smax,
                    signed_constant == std::numeric_limits<std::int64_t>::min()
                        ? signed_constant
                        : signed_constant - 1);
                break;
            case CmpOp::Jsle:
                if (!scalar.has_signed) {
                    scalar.has_signed = true;
                    scalar.smin = std::numeric_limits<std::int64_t>::min();
                    scalar.smax = std::numeric_limits<std::int64_t>::max();
                }
                scalar.smax = std::min(scalar.smax, signed_constant);
                break;
        }
        scalar.constant = false;
        if (scalar.has_unsigned && !scalar.has_signed &&
            scalar.umax <=
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::int64_t>::max())) {
            scalar.has_signed = true;
            scalar.smin = static_cast<std::int64_t>(scalar.umin);
            scalar.smax = static_cast<std::int64_t>(scalar.umax);
        } else if (scalar.has_unsigned && scalar.has_signed) {
            if (scalar.umax <=
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::int64_t>::max())) {
                scalar.smin = static_cast<std::int64_t>(scalar.umin);
                scalar.smax = static_cast<std::int64_t>(scalar.umax);
            }
        }
        if (scalar.has_signed && scalar.smin >= 0) {
            scalar.has_unsigned = true;
            scalar.umin = static_cast<std::uint64_t>(scalar.smin);
            scalar.umax = static_cast<std::uint64_t>(scalar.smax);
        }
        return true;
    }

    bool narrow_scalar(State& state, std::uint8_t left_reg, std::uint8_t right_reg,
                       bool right_is_register, std::int32_t immediate,
                       CmpOp op, bool is32) {
        if (is32) {
            return true;
        }
        Value& left = state.regs[left_reg];
        const Value right =
            right_is_register
                ? state.regs[right_reg]
                : make_scalar_value(make_constant(static_cast<std::uint64_t>(
                      static_cast<std::int64_t>(immediate))));
        if (left.type != RegType::Scalar || right.type != RegType::Scalar) {
            return true;
        }
        if (right_is_register && left.scalar.constant &&
            !state.regs[right_reg].scalar.constant) {
            return update_scalar_from_comparison(state.regs[right_reg], left,
                                                 flip_cmp(op));
        }
        if (!left.scalar.constant && right.scalar.constant) {
            return update_scalar_from_comparison(left, right, op);
        }
        return true;
    }

    CmpOp flip_cmp(CmpOp op) {
        switch (op) {
            case CmpOp::Jeq:
                return CmpOp::Jeq;
            case CmpOp::Jne:
                return CmpOp::Jne;
            case CmpOp::Jgt:
                return CmpOp::Jlt;
            case CmpOp::Jlt:
                return CmpOp::Jgt;
            case CmpOp::Jge:
                return CmpOp::Jle;
            case CmpOp::Jle:
                return CmpOp::Jge;
            case CmpOp::Jsgt:
                return CmpOp::Jslt;
            case CmpOp::Jslt:
                return CmpOp::Jsgt;
            case CmpOp::Jsge:
                return CmpOp::Jsle;
            case CmpOp::Jsle:
                return CmpOp::Jsge;
            case CmpOp::Jset:
                return CmpOp::Jset;
        }
        return op;
    }

    bool record_packet_bound(State& state, const Value& pointer, bool strict,
                             std::size_t pc) {
        const std::int64_t extra = strict ? 1 : 0;
        std::int64_t bound = 0;
        if (!checked_add(pointer.off_min, extra, bound) ||
            bound < 0 || bound > max_packet_offset_) {
            fail(ErrorCode::PointerArithmeticOverflow, pc,
                 "verified packet bound overflows the pointer range");
            return false;
        }
        auto& limit = state.packet_limits[pointer.packet_id];
        limit = std::max(limit, bound);

        if (!pointer.exact_offset && pointer.dynamic_token != 0U &&
            pointer.var_min >= 0) {
            const std::int64_t static_off = pointer.off_min - pointer.var_min;
            std::int64_t dynamic_bound = 0;
            if (!checked_add(static_off, extra, dynamic_bound) ||
                dynamic_bound < 0 || dynamic_bound > max_packet_offset_) {
                fail(ErrorCode::PointerArithmeticOverflow, pc,
                     "verified dynamic packet bound overflows the pointer range");
                return false;
            }
            auto& dynamic = state.dynamic_limits[pointer.dynamic_token];
            dynamic = std::max(dynamic, dynamic_bound);
        }
        return true;
    }

    bool apply_branch(State& state, std::uint8_t left_reg, std::uint8_t right_reg,
                      bool right_is_register, std::int32_t immediate,
                      CmpOp branch_op, bool taken, bool is32, std::size_t pc) {
        const Value& left = state.regs[left_reg];
        const Value right =
            right_is_register
                ? state.regs[right_reg]
                : make_scalar_value(make_constant(static_cast<std::uint64_t>(
                      static_cast<std::int64_t>(immediate))));
        const bool pointer_operand = is_pointer(left.type) || is_pointer(right.type);
        const CmpOp op = taken ? branch_op : invert_cmp(branch_op);

        if (is32 && pointer_operand) {
            fail(ErrorCode::TruncatedPointerComparison, pc,
                 "JMP32 comparison of a 64-bit pointer would truncate it");
            return false;
        }
        if (!pointer_operand) {
            narrow_scalar(state, left_reg, right_reg, right_is_register,
                          immediate, op, is32);
            return true;
        }

        const bool left_packet =
            left.type == RegType::PacketPtr || left.type == RegType::PacketEnd;
        const bool right_packet =
            right.type == RegType::PacketPtr || right.type == RegType::PacketEnd;
        if (left_packet && !check_packet_fresh(state, left, pc)) {
            return false;
        }
        if (right_packet && !check_packet_fresh(state, right, pc)) {
            return false;
        }
        if (!left_packet || !right_packet) {
            fail(ErrorCode::TypeMismatch, pc,
                 "pointer values may only be compared with packet bounds");
            return false;
        }
        if ((op == CmpOp::Jsgt || op == CmpOp::Jsge ||
             op == CmpOp::Jslt || op == CmpOp::Jsle)) {
            fail(ErrorCode::TypeMismatch, pc,
                 "signed comparison is invalid for packet pointers");
            return false;
        }

        const bool left_ptr = left.type == RegType::PacketPtr;
        const bool right_end = right.type == RegType::PacketEnd;
        const bool left_end = left.type == RegType::PacketEnd;
        const bool right_ptr = right.type == RegType::PacketPtr;
        if ((left_ptr || left_end) && (right_ptr || right_end) &&
            left.packet_id != right.packet_id) {
            fail(ErrorCode::StalePacketState, pc,
                 "packet pointer and packet end have different generations");
            return false;
        }

        bool prove_le = false;
        bool prove_lt = false;
        if (left_ptr && right_end) {
            prove_le = op == CmpOp::Jle;
            prove_lt = op == CmpOp::Jlt;
        } else if (left_end && right_ptr) {
            prove_le = op == CmpOp::Jge;
            prove_lt = op == CmpOp::Jgt;
        }
        if ((prove_le || prove_lt) && left_ptr) {
            if (!record_packet_bound(state, left, prove_lt, pc)) {
                return false;
            }
        } else if ((prove_le || prove_lt) && right_ptr) {
            if (!record_packet_bound(state, right, prove_lt, pc)) {
                return false;
            }
        } else if (!((left_ptr && right_end) || (left_end && right_ptr)) &&
                   op != CmpOp::Jeq && op != CmpOp::Jne) {
            fail(ErrorCode::TypeMismatch, pc,
                 "packet pointers only support equality with another pointer");
            return false;
        }
        return true;
    }

    bool context_load(State& state, const bpf_insn& insn, std::uint8_t width,
                      std::size_t pc, Value& result) {
        if (width != 4U || insn.off < 0 || (insn.off % 4) != 0) {
            fail(ErrorCode::InvalidContextAccess, pc,
                 "context loads must be aligned 32-bit reads");
            return false;
        }
        switch (insn.off) {
            case 0:
                result = make_packet_pointer(state.packet_epoch, 0, 0, true);
                state.packet_limits.try_emplace(state.packet_epoch, 0);
                return true;
            case 4:
                result = make_packet_end(state.packet_epoch);
                state.packet_limits.try_emplace(state.packet_epoch, 0);
                return true;
            case 8:
            case 12:
            case 16:
            case 20:
                result = make_scalar_value(
                    make_unsigned_range(0U, std::numeric_limits<std::uint32_t>::max()));
                return true;
            default:
                fail(ErrorCode::InvalidContextAccess, pc,
                     "context offset is outside the xdp_md structure");
                return false;
        }
    }

    bool process_ldx(State& state, const bpf_insn& insn, std::uint8_t width,
                     std::size_t pc) {
        if (!require_initialized(state, insn.src_reg, pc, "load")) {
            return false;
        }
        const Value base = state.regs[insn.src_reg];
        Value loaded;
        if (base.type == RegType::Context) {
            if (!context_load(state, insn, width, pc, loaded)) {
                return false;
            }
        } else if (base.type == RegType::FramePtr) {
            if (!stack_read(state, insn.off, width, pc, loaded)) {
                return false;
            }
        } else if (base.type == RegType::PacketPtr) {
            if (!packet_access(state, base, insn.off, width, pc, "load")) {
                return false;
            }
            loaded = make_scalar_value(make_loaded_scalar(width));
        } else if (base.type == RegType::PacketEnd) {
            fail(ErrorCode::TypeMismatch, pc,
                 "cannot dereference the packet end pointer");
            return false;
        } else {
            fail(ErrorCode::TypeMismatch, pc,
                 "load base is not a context, stack, or packet pointer");
            return false;
        }
        return write_register(state, insn.dst_reg, std::move(loaded), pc);
    }

    bool process_store(State& state, const bpf_insn& insn, std::uint8_t width,
                       bool has_register_source, std::size_t pc) {
        if (!require_initialized(state, insn.dst_reg, pc, "store")) {
            return false;
        }
        Value source;
        if (has_register_source) {
            if (!require_initialized(state, insn.src_reg, pc, "store")) {
                return false;
            }
            source = state.regs[insn.src_reg];
        } else {
            source = make_scalar_value(
                make_constant(static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(insn.imm))));
        }

        const Value base = state.regs[insn.dst_reg];
        if (base.type == RegType::Context) {
            fail(ErrorCode::ContextWrite, pc,
                 "xdp_md context fields are read-only");
            return false;
        }
        if (base.type == RegType::FramePtr) {
            return stack_write(state, insn.off, width, source, pc);
        }
        if (base.type == RegType::PacketPtr) {
            if (is_pointer(source.type)) {
                fail(ErrorCode::TypeMismatch, pc,
                     "pointer values cannot be written into packet data");
                return false;
            }
            return packet_access(state, base, insn.off, width, pc, "store");
        }
        if (base.type == RegType::PacketEnd) {
            fail(ErrorCode::TypeMismatch, pc,
                 "cannot write through the packet end pointer");
            return false;
        }
        fail(ErrorCode::TypeMismatch, pc,
             "store base is not a context, stack, or packet pointer");
        return false;
    }

    bool process_alu(State& state, const bpf_insn& insn, std::size_t pc) {
        const std::uint8_t op =
            static_cast<std::uint8_t>(insn.code & kOpMask);
        const bool is32 =
            static_cast<std::uint8_t>(insn.code & kClassMask) == kClassAlu;
        const bool source_is_register =
            (insn.code & kSourceRegister) != 0U;

        if (op == kOpEnd) {
            if (!require_initialized(state, insn.dst_reg, pc, "endian conversion")) {
                return false;
            }
            if (insn.imm != 16 && insn.imm != 32 && insn.imm != 64) {
                fail(ErrorCode::InvalidInstruction, pc,
                     "byte-order conversion width must be 16, 32, or 64");
                return false;
            }
            return write_register(state, insn.dst_reg,
                                  make_scalar_value(make_unknown_scalar()), pc);
        }

        const bool reads_destination = op != kOpMov;
        if (reads_destination &&
            !require_initialized(state, insn.dst_reg, pc, "ALU operation")) {
            return false;
        }
        Value source;
        if (source_is_register) {
            if (!require_initialized(state, insn.src_reg, pc, "ALU operation")) {
                return false;
            }
            source = state.regs[insn.src_reg];
        } else {
            source = make_scalar_value(
                make_constant(static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(insn.imm))));
        }

        if (op == kOpMov) {
            if (is32 && is_pointer(source.type)) {
                fail(ErrorCode::TruncatedPointerComparison, pc,
                     "32-bit MOV would truncate a 64-bit pointer");
                return false;
            }
            return write_register(state, insn.dst_reg, source, pc);
        }

        const Value& destination = state.regs[insn.dst_reg];
        if (is_pointer(destination.type)) {
            if (op == kOpAdd || op == kOpSub) {
                return add_pointer_delta(state, insn.dst_reg, source,
                                         op == kOpSub, is32, pc);
            }
            fail(ErrorCode::PointerArithmetic, pc,
                 "unsupported arithmetic on a packet pointer");
            return false;
        }
        if (is_pointer(source.type)) {
            if (op == kOpSub && !is32 &&
                destination.type == RegType::Scalar &&
                (source.type == RegType::PacketPtr ||
                 source.type == RegType::PacketEnd)) {
                fail(ErrorCode::PointerArithmetic, pc,
                     "packet pointer differences are not used by this policy");
                return false;
            }
            fail(ErrorCode::TypeMismatch, pc,
                 "pointer values cannot be used as scalar ALU operands");
            return false;
        }
        if (destination.type != RegType::Scalar) {
            fail(ErrorCode::TypeMismatch, pc,
                 "ALU destination is not scalar or a packet pointer");
            return false;
        }
        if (source.type != RegType::Scalar) {
            fail(ErrorCode::TypeMismatch, pc,
                 "ALU source is not scalar");
            return false;
        }
        if ((op == kOpDiv || op == kOpMod) && source.scalar.constant &&
            source.scalar.value == 0U) {
            fail(ErrorCode::InvalidInstruction, pc,
                 "division or modulo by a constant zero");
            return false;
        }
        if (op == kOpNeg && source_is_register) {
            fail(ErrorCode::InvalidInstruction, pc,
                 "NEG does not take a source register");
            return false;
        }

        ScalarInfo result =
            scalar_binary(destination.scalar, source.scalar, op, is32);
        if (is32) {
            result.constant = result.constant &&
                              result.value <= std::numeric_limits<std::uint32_t>::max();
            if (result.constant) {
                result = make_constant(result.value & 0xffffffffULL);
            }
        }
        return write_register(state, insn.dst_reg,
                              make_scalar_value(result), pc);
    }

    bool process_call(State& state, const bpf_insn& insn, std::size_t pc) {
        const std::uint32_t helper = static_cast<std::uint32_t>(insn.imm);
        if (helper != kHelperXdpAdjustHead && helper != kHelperXdpAdjustTail) {
            fail(ErrorCode::HelperNotAllowed, pc,
                 "helper " + std::to_string(helper) +
                     " is not on the admission allowlist");
            return false;
        }
        if (!require_initialized(state, 1U, pc, "helper call") ||
            !require_initialized(state, 2U, pc, "helper call")) {
            return false;
        }
        if (state.regs[1].type != RegType::Context) {
            fail(ErrorCode::TypeMismatch, pc,
                 "packet adjustment helper requires R1 to be xdp_md context");
            return false;
        }
        if (state.regs[2].type != RegType::Scalar) {
            fail(ErrorCode::TypeMismatch, pc,
                 "packet adjustment helper requires a scalar delta in R2");
            return false;
        }
        if (state.packet_epoch == std::numeric_limits<std::uint64_t>::max()) {
            fail(ErrorCode::PointerArithmeticOverflow, pc,
                 "packet generation counter overflow");
            return false;
        }
        ++state.packet_epoch;
        state.dynamic_limits.clear();
        invalidate_stack_pointers(state);
        state.regs[0] = make_scalar_value(make_unknown_scalar());
        for (std::size_t reg = 1U; reg <= 5U; ++reg) {
            state.regs[reg] = Value{};
        }
        return true;
    }

    bool process_instruction(State& state, std::size_t pc,
                             std::optional<State>& fallthrough,
                             std::optional<State>& jump) {
        const bpf_insn& insn = instructions_[pc];
        const std::uint8_t cls = static_cast<std::uint8_t>(insn.code & kClassMask);
        const std::uint8_t op = static_cast<std::uint8_t>(insn.code & kOpMask);

        if (cls == kClassLd) {
            const std::uint64_t low = static_cast<std::uint32_t>(insn.imm);
            const std::uint64_t high =
                static_cast<std::uint32_t>(instructions_[pc + 1U].imm);
            const std::uint64_t value = low | (high << 32U);
            if (!write_register(state, insn.dst_reg,
                                make_scalar_value(make_constant(value)), pc)) {
                return false;
            }
            fallthrough = std::move(state);
            return true;
        }

        if (cls == kClassLdx) {
            const std::uint8_t width = width_from_code(insn.code);
            if (!process_ldx(state, insn, width, pc)) {
                return false;
            }
            fallthrough = std::move(state);
            return true;
        }
        if (cls == kClassSt || cls == kClassStx) {
            const std::uint8_t width = width_from_code(insn.code);
            if (!process_store(state, insn, width, cls == kClassStx, pc)) {
                return false;
            }
            fallthrough = std::move(state);
            return true;
        }
        if (cls == kClassAlu || cls == kClassAlu64) {
            if (!process_alu(state, insn, pc)) {
                return false;
            }
            fallthrough = std::move(state);
            return true;
        }
        if (cls == kClassJmp || cls == kClassJmp32) {
            if (op == kOpExit) {
                if (!require_initialized(state, 0U, pc, "EXIT")) {
                    return false;
                }
                if (state.regs[0].type != RegType::Scalar) {
                    fail(ErrorCode::TypeMismatch, pc,
                         "EXIT requires a scalar return value in R0");
                    return false;
                }
                return true;
            }
            if (op == kOpCall) {
                if (!process_call(state, insn, pc)) {
                    return false;
                }
                fallthrough = std::move(state);
                return true;
            }
            if (op == kOpJa) {
                jump = std::move(state);
                return true;
            }
            const auto comparison = cmp_from_op(op);
            if (!comparison.has_value()) {
                fail(ErrorCode::UnsupportedInstruction, pc,
                     "unsupported conditional jump opcode");
                return false;
            }
            const bool right_is_register =
                (insn.code & kSourceRegister) != 0U;
            if (!require_initialized(state, insn.dst_reg, pc, "jump")) {
                return false;
            }
            if (right_is_register &&
                !require_initialized(state, insn.src_reg, pc, "jump")) {
                return false;
            }
            State taken = state;
            State not_taken = state;
            if (!apply_branch(taken, insn.dst_reg, insn.src_reg,
                              right_is_register, insn.imm, *comparison, true,
                              cls == kClassJmp32, pc) ||
                !apply_branch(not_taken, insn.dst_reg, insn.src_reg,
                              right_is_register, insn.imm, *comparison, false,
                              cls == kClassJmp32, pc)) {
                return false;
            }
            fallthrough = std::move(not_taken);
            jump = std::move(taken);
            return true;
        }
        fail(ErrorCode::UnsupportedInstruction, pc,
             "unsupported instruction class");
        return false;
    }

    void verify_dataflow() {
        std::vector<std::optional<State>> incoming(count_);
        incoming[0] = initial_state();
        const auto merge_edge = [&](std::size_t target, State state) {
            if (!incoming[target].has_value()) {
                incoming[target] = std::move(state);
                return;
            }
            (void)merge_states(*incoming[target], state, target);
        };

        // order_ is a reverse post-order of the already validated DAG, so every
        // predecessor is merged before its successor is visited.
        for (const std::size_t pc : order_) {
            if (!incoming[pc].has_value()) {
                continue;
            }
            State state = *incoming[pc];
            std::optional<State> fallthrough;
            std::optional<State> jump;
            if (!process_instruction(state, pc, fallthrough, jump)) {
                continue;
            }
            if (fallthrough.has_value()) {
                const std::size_t target =
                    instructions_[pc].code == 0x18U ? pc + 2U : pc + 1U;
                merge_edge(target, std::move(*fallthrough));
            }
            if (jump.has_value()) {
                const std::size_t target = static_cast<std::size_t>(
                    static_cast<std::int64_t>(pc) + 1 +
                    static_cast<std::int64_t>(instructions_[pc].off));
                merge_edge(target, std::move(*jump));
            }
        }
    }

    const bpf_insn* instructions_ = nullptr;
    std::size_t count_ = 0U;
    Options options_;
    std::int64_t max_packet_offset_ = static_cast<std::int64_t>(kDefaultMaxPacketOffset);
    std::vector<bool> continuation_;
    std::vector<std::vector<std::size_t>> edges_;
    std::vector<std::size_t> order_;
    std::vector<Issue> issues_;
    std::uint64_t next_dynamic_token_ = 0U;
};

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::InvalidProgram:
            return "InvalidProgram";
        case ErrorCode::InvalidInstruction:
            return "InvalidInstruction";
        case ErrorCode::InvalidRegister:
            return "InvalidRegister";
        case ErrorCode::InvalidJump:
            return "InvalidJump";
        case ErrorCode::ControlFlowCycle:
            return "ControlFlowCycle";
        case ErrorCode::UninitializedRegister:
            return "UninitializedRegister";
        case ErrorCode::UnsupportedInstruction:
            return "UnsupportedInstruction";
        case ErrorCode::InvalidContextAccess:
            return "InvalidContextAccess";
        case ErrorCode::ContextWrite:
            return "ContextWrite";
        case ErrorCode::StackOutOfBounds:
            return "StackOutOfBounds";
        case ErrorCode::StackMisaligned:
            return "StackMisaligned";
        case ErrorCode::StackUninitialized:
            return "StackUninitialized";
        case ErrorCode::TypeMismatch:
            return "TypeMismatch";
        case ErrorCode::PacketAccessOutOfBounds:
            return "PacketAccessOutOfBounds";
        case ErrorCode::PointerArithmetic:
            return "PointerArithmetic";
        case ErrorCode::PointerArithmeticOverflow:
            return "PointerArithmeticOverflow";
        case ErrorCode::TruncatedPointerComparison:
            return "TruncatedPointerComparison";
        case ErrorCode::StalePacketState:
            return "StalePacketState";
        case ErrorCode::HelperNotAllowed:
            return "HelperNotAllowed";
        case ErrorCode::PacketStateMismatch:
            return "PacketStateMismatch";
    }
    return "Unknown";
}

XdpVerifier::XdpVerifier(Options options) : options_(options) {}

Result XdpVerifier::verify(const bpf_insn* instructions, std::size_t count) const {
    VerifierImpl impl(instructions, count, options_);
    return impl.run();
}

Result XdpVerifier::verify(std::initializer_list<bpf_insn> instructions) const {
    return verify(instructions.begin(), instructions.size());
}

Result XdpVerifier::verify(const std::vector<bpf_insn>& instructions) const {
    return verify(instructions.data(), instructions.size());
}

Result verify(const bpf_insn* instructions, std::size_t count, Options options) {
    XdpVerifier verifier(options);
    return verifier.verify(instructions, count);
}

Result verify(const std::vector<bpf_insn>& instructions, Options options) {
    return verify(instructions.data(), instructions.size(), options);
}

}  // namespace ebpf::xdp
