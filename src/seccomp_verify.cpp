#include "seccomp_verify/seccomp_verify.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <queue>
#include <sstream>
#include <utility>

namespace seccomp_verify {
namespace {

constexpr std::uint16_t kClassMask = 0x07U;
constexpr std::uint16_t kClassLd = 0x00U;
constexpr std::uint16_t kClassLdx = 0x01U;
constexpr std::uint16_t kClassSt = 0x02U;
constexpr std::uint16_t kClassStx = 0x03U;
constexpr std::uint16_t kClassAlu = 0x04U;
constexpr std::uint16_t kClassJmp = 0x05U;
constexpr std::uint16_t kClassRet = 0x06U;
constexpr std::uint16_t kClassMisc = 0x07U;

constexpr std::uint16_t kSizeWord = 0x00U;
constexpr std::uint16_t kModeImm = 0x00U;
constexpr std::uint16_t kModeAbs = 0x20U;
constexpr std::uint16_t kModeMem = 0x60U;
constexpr std::uint16_t kModeLen = 0x80U;

constexpr std::uint16_t kOpAdd = 0x00U;
constexpr std::uint16_t kOpSub = 0x10U;
constexpr std::uint16_t kOpMul = 0x20U;
constexpr std::uint16_t kOpDiv = 0x30U;
constexpr std::uint16_t kOpOr = 0x40U;
constexpr std::uint16_t kOpAnd = 0x50U;
constexpr std::uint16_t kOpLsh = 0x60U;
constexpr std::uint16_t kOpRsh = 0x70U;
constexpr std::uint16_t kOpNeg = 0x80U;
constexpr std::uint16_t kOpMod = 0x90U;
constexpr std::uint16_t kOpXor = 0xA0U;

constexpr std::uint16_t kOpJa = 0x00U;
constexpr std::uint16_t kOpJeq = 0x10U;
constexpr std::uint16_t kOpJgt = 0x20U;
constexpr std::uint16_t kOpJge = 0x30U;
constexpr std::uint16_t kOpJset = 0x40U;

constexpr std::uint16_t kSrcK = 0x00U;
constexpr std::uint16_t kSrcX = 0x08U;
constexpr std::uint16_t kRetA = 0x10U;
constexpr std::uint16_t kMiscTax = 0x00U;
constexpr std::uint16_t kMiscTxa = 0x80U;

constexpr std::uint16_t bpf_ld_w_abs = kClassLd | kSizeWord | kModeAbs;
constexpr std::uint16_t bpf_ld_w_len = kClassLd | kSizeWord | kModeLen;
constexpr std::uint16_t bpf_ld_w_imm = kClassLd | kSizeWord | kModeImm;
constexpr std::uint16_t bpf_ld_w_mem = kClassLd | kSizeWord | kModeMem;
constexpr std::uint16_t bpf_ldx_w_len = kClassLdx | kSizeWord | kModeLen;
constexpr std::uint16_t bpf_ldx_w_imm = kClassLdx | kSizeWord | kModeImm;
constexpr std::uint16_t bpf_ldx_w_mem = kClassLdx | kSizeWord | kModeMem;
constexpr std::uint16_t bpf_st = kClassSt;
constexpr std::uint16_t bpf_stx = kClassStx;
constexpr std::uint16_t bpf_ret_k = kClassRet;
constexpr std::uint16_t bpf_ret_a = kClassRet | kRetA;
constexpr std::uint16_t bpf_misc_tax = kClassMisc | kMiscTax;
constexpr std::uint16_t bpf_misc_txa = kClassMisc | kMiscTxa;

constexpr std::uint32_t kActionMask = 0xFFFF0000U;
constexpr std::uint32_t kRetKillThread = 0x00000000U;
constexpr std::uint32_t kRetKillProcess = 0x80000000U;
constexpr std::uint32_t kRetTrap = 0x00030000U;
constexpr std::uint32_t kRetErrno = 0x00050000U;
constexpr std::uint32_t kRetUserNotif = 0x7FC00000U;
constexpr std::uint32_t kRetTrace = 0x7FF00000U;
constexpr std::uint32_t kRetLog = 0x7FFC0000U;
constexpr std::uint32_t kRetAllow = 0x7FFF0000U;

constexpr std::size_t kInputWords = 16;
constexpr std::size_t kNrWord = 0;
constexpr std::size_t kArchWord = 1;
constexpr std::size_t kIpLowWord = 2;
constexpr std::size_t kIpHighWord = 3;
constexpr std::size_t kArgWordBase = 4;

constexpr std::uint32_t kInputIndexMask = 0x03U;

ValidationError make_error(ValidationErrorCode code,
                           std::size_t pc,
                           std::string message) {
  ValidationError error;
  error.code = code;
  error.pc = pc;
  error.message = std::move(message);
  return error;
}

bool is_conditional_jump(std::uint16_t code) {
  return code == (kClassJmp | kOpJeq | kSrcK) ||
         code == (kClassJmp | kOpJeq | kSrcX) ||
         code == (kClassJmp | kOpJgt | kSrcK) ||
         code == (kClassJmp | kOpJgt | kSrcX) ||
         code == (kClassJmp | kOpJge | kSrcK) ||
         code == (kClassJmp | kOpJge | kSrcX) ||
         code == (kClassJmp | kOpJset | kSrcK) ||
         code == (kClassJmp | kOpJset | kSrcX);
}

bool is_store_instruction(std::uint16_t code) {
  return code == bpf_st || code == bpf_stx;
}

bool has_fallthrough(std::uint16_t code) {
  return code != bpf_ret_k && code != bpf_ret_a &&
         code != (kClassJmp | kOpJa);
}

std::optional<std::size_t> jump_target(std::size_t pc,
                                       std::uint32_t offset,
                                       std::size_t length) {
  const std::uint64_t target =
      static_cast<std::uint64_t>(pc) + 1U + static_cast<std::uint64_t>(offset);
  if (target >= static_cast<std::uint64_t>(length)) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(target);
}

std::optional<std::size_t> conditional_target(std::size_t pc,
                                              std::uint8_t offset,
                                              std::size_t length) {
  return jump_target(pc, static_cast<std::uint32_t>(offset), length);
}

std::vector<std::size_t> successors(const std::vector<SockFilter>& filter,
                                    std::size_t pc) {
  std::vector<std::size_t> result;
  if (pc >= filter.size()) {
    return result;
  }
  const std::uint16_t code = filter[pc].code;
  if (code == bpf_ret_k || code == bpf_ret_a) {
    return result;
  }
  if (code == (kClassJmp | kOpJa)) {
    const auto target = jump_target(pc, filter[pc].k, filter.size());
    if (target.has_value()) {
      result.push_back(*target);
    }
    return result;
  }
  if (is_conditional_jump(code)) {
    const auto jt = conditional_target(pc, filter[pc].jt, filter.size());
    const auto jf = conditional_target(pc, filter[pc].jf, filter.size());
    if (jt.has_value()) {
      result.push_back(*jt);
    }
    if (jf.has_value()) {
      result.push_back(*jf);
    }
    return result;
  }
  if (has_fallthrough(code) && pc + 1U < filter.size()) {
    result.push_back(pc + 1U);
  }
  return result;
}

bool is_valid_opcode(const std::vector<SockFilter>& filter,
                     std::size_t pc,
                     std::vector<ValidationError>& errors) {
  const std::uint16_t code = filter[pc].code;
  const std::uint32_t k = filter[pc].k;

  if ((code & 0xFF00U) != 0U) {
    errors.push_back(make_error(
        ValidationErrorCode::invalid_opcode, pc,
        "classic-BPF opcode has non-zero reserved high bits"));
    return false;
  }

  switch (code) {
    case bpf_ld_w_abs:
      if ((k & kInputIndexMask) != 0U) {
        errors.push_back(make_error(
            ValidationErrorCode::unaligned_absolute_offset, pc,
            "BPF_LD|BPF_W|BPF_ABS offset must be 4-byte aligned"));
        return false;
      }
      if (static_cast<std::uint64_t>(k) + 4U > kSeccompDataSize) {
        errors.push_back(make_error(
            ValidationErrorCode::invalid_absolute_offset, pc,
            "BPF_LD|BPF_W|BPF_ABS offset is outside struct seccomp_data"));
        return false;
      }
      return true;
    case bpf_ld_w_len:
    case bpf_ld_w_imm:
      return true;
    case bpf_ldx_w_mem:
    case bpf_st:
    case bpf_stx:
      if (k >= kScratchWords) {
        errors.push_back(make_error(
            ValidationErrorCode::invalid_scratch_index, pc,
            "scratch memory index must be in [0, 15]"));
        return false;
      }
      return true;
    case bpf_ldx_w_len:
    case bpf_ldx_w_imm:
      return true;
    case bpf_misc_tax:
    case bpf_misc_txa:
      return true;
    case bpf_ret_k:
      if (!is_valid_return_value(k)) {
        errors.push_back(make_error(
            ValidationErrorCode::invalid_return_action, pc,
            "BPF_RET|BPF_K carries an unknown SECCOMP_RET_* action"));
        return false;
      }
      return true;
    case bpf_ret_a:
      return true;
    default:
      break;
  }

  if (code == (kClassJmp | kOpJa)) {
    return true;
  }
  if (is_conditional_jump(code)) {
    return true;
  }
  if ((code & kClassMask) == kClassAlu) {
    const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
    const std::uint16_t src = static_cast<std::uint16_t>(code & 0x08U);
    const bool valid_op = op == kOpAdd || op == kOpSub || op == kOpMul ||
                          op == kOpDiv || op == kOpOr || op == kOpAnd ||
                          op == kOpLsh || op == kOpRsh || op == kOpNeg ||
                          op == kOpMod || op == kOpXor;
    if (!valid_op) {
      errors.push_back(make_error(ValidationErrorCode::invalid_opcode, pc,
                                  "unsupported ALU operation"));
      return false;
    }
    if (op == kOpNeg && src != kSrcK) {
      errors.push_back(make_error(ValidationErrorCode::invalid_opcode, pc,
                                  "BPF_NEG has no X-source form"));
      return false;
    }
    if ((op == kOpDiv || op == kOpMod) && src == kSrcK && k == 0U) {
      errors.push_back(make_error(ValidationErrorCode::division_by_zero, pc,
                                  "constant division or modulo by zero"));
      return false;
    }
    return true;
  }

  errors.push_back(make_error(ValidationErrorCode::invalid_opcode, pc,
                              "unsupported seccomp classic-BPF opcode"));
  return false;
}

bool validate_jumps(const std::vector<SockFilter>& filter,
                    std::vector<ValidationError>& errors) {
  bool ok = true;
  const std::size_t length = filter.size();
  for (std::size_t pc = 0; pc < length; ++pc) {
    const std::uint16_t code = filter[pc].code;
    if (code == (kClassJmp | kOpJa)) {
      const auto target = jump_target(pc, filter[pc].k, length);
      if (!target.has_value()) {
        errors.push_back(make_error(
            ValidationErrorCode::jump_out_of_bounds, pc,
            "BPF_JA target is outside the instruction array"));
        ok = false;
      } else if (*target <= pc) {
        errors.push_back(make_error(ValidationErrorCode::backward_jump, pc,
                                    "BPF_JA would jump backwards"));
        ok = false;
      }
      continue;
    }
    if (!is_conditional_jump(code)) {
      if (has_fallthrough(code) && pc + 1U >= length) {
        errors.push_back(make_error(
            ValidationErrorCode::jump_out_of_bounds, pc,
            "instruction falls through past the end of the filter"));
        ok = false;
      }
      continue;
    }
    const auto jt = conditional_target(pc, filter[pc].jt, length);
    const auto jf = conditional_target(pc, filter[pc].jf, length);
    if (!jt.has_value() || !jf.has_value() || pc + 1U >= length) {
      errors.push_back(make_error(
          ValidationErrorCode::jump_out_of_bounds, pc,
          "conditional jump target or fallthrough is out of bounds"));
      ok = false;
      continue;
    }
    if (*jt <= pc || *jf <= pc) {
      errors.push_back(make_error(ValidationErrorCode::backward_jump, pc,
                                  "conditional jump would move backwards"));
      ok = false;
    }
  }
  return ok;
}

bool validate_returns_reachable(const std::vector<SockFilter>& filter,
                                std::vector<ValidationError>& errors) {
  if (filter.empty()) {
    return true;
  }
  std::vector<bool> can_return(filter.size(), false);
  for (std::size_t index = filter.size(); index > 0; --index) {
    const std::size_t pc = index - 1U;
    const std::uint16_t code = filter[pc].code;
    if (code == bpf_ret_k || code == bpf_ret_a) {
      can_return[pc] = true;
      continue;
    }
    for (std::size_t target : successors(filter, pc)) {
      if (can_return[target]) {
        can_return[pc] = true;
        break;
      }
    }
  }
  if (!can_return[0]) {
    errors.push_back(make_error(
        ValidationErrorCode::missing_return, 0,
        "not every reachable control-flow path terminates in BPF_RET"));
    return false;
  }
  return true;
}

void validate_scratch_initialization(const std::vector<SockFilter>& filter,
                                     std::vector<ValidationError>& errors) {
  if (filter.empty()) {
    return;
  }
  std::vector<std::uint16_t> incoming(filter.size(), 0U);
  std::vector<bool> reachable(filter.size(), false);
  std::vector<bool> queued(filter.size(), false);
  std::queue<std::size_t> work;

  incoming[0] = 0U;
  reachable[0] = true;
  queued[0] = true;
  work.push(0U);

  while (!work.empty()) {
    const std::size_t pc = work.front();
    work.pop();
    queued[pc] = false;
    std::uint16_t state = incoming[pc];
    if (is_store_instruction(filter[pc].code)) {
      const std::uint16_t slot =
          static_cast<std::uint16_t>(1U << filter[pc].k);
      state = static_cast<std::uint16_t>(state | slot);
    }
    for (std::size_t target : successors(filter, pc)) {
      if (target >= filter.size()) {
        continue;
      }
      if (!reachable[target]) {
        reachable[target] = true;
        incoming[target] = state;
      } else {
        incoming[target] =
            static_cast<std::uint16_t>(incoming[target] & state);
      }
      if (!queued[target]) {
        queued[target] = true;
        work.push(target);
      }
    }
  }

  for (std::size_t pc = 0; pc < filter.size(); ++pc) {
    if (!reachable[pc]) {
      continue;
    }
    const std::uint16_t code = filter[pc].code;
    if (code != bpf_ld_w_mem && code != bpf_ldx_w_mem) {
      continue;
    }
    const std::uint16_t slot =
        static_cast<std::uint16_t>(1U << filter[pc].k);
    if ((incoming[pc] & slot) == 0U) {
      errors.push_back(make_error(
          ValidationErrorCode::uninitialized_scratch, pc,
          "scratch memory is read before being initialized on every path"));
    }
  }
}

std::uint32_t low32(std::uint64_t value) {
  return static_cast<std::uint32_t>(value & 0xFFFFFFFFULL);
}

std::uint32_t high32(std::uint64_t value) {
  return static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFULL);
}

std::uint64_t combine64(std::uint32_t low, std::uint32_t high) {
  return static_cast<std::uint64_t>(low) |
         (static_cast<std::uint64_t>(high) << 32U);
}

std::uint32_t action_bits(std::uint32_t value) {
  return value & kActionMask;
}

int action_rank(Action action) {
  switch (action) {
    case Action::kill_process:
      return 8;
    case Action::kill_thread:
      return 7;
    case Action::trap:
      return 6;
    case Action::errno_action:
      return 5;
    case Action::user_notif:
      return 4;
    case Action::trace:
      return 3;
    case Action::log:
      return 2;
    case Action::allow:
      return 1;
    case Action::unknown:
      return 0;
  }
  return 0;
}

bool argument_matches(const ArgumentConstraint& constraint,
                      std::uint64_t value) {
  switch (constraint.predicate) {
    case ArgumentPredicate::equal:
      return value == constraint.value;
    case ArgumentPredicate::not_equal:
      return value != constraint.value;
    case ArgumentPredicate::any_bits_set:
      return (value & constraint.value) != 0U;
    case ArgumentPredicate::all_bits_set:
      return (value & constraint.value) == constraint.value;
    case ArgumentPredicate::bits_clear:
      return (value & constraint.value) == 0U;
    case ArgumentPredicate::non_zero:
      return value != 0U;
    case ArgumentPredicate::high32_non_zero:
      return high32(value) != 0U;
  }
  return false;
}

bool forbidden_matches(const ForbiddenSyscall& forbidden,
                       const Witness& witness) {
  if (static_cast<std::uint32_t>(witness.nr) != forbidden.nr) {
    return false;
  }
  for (const ArgumentConstraint& constraint : forbidden.arguments) {
    if (constraint.index >= witness.args.size()) {
      return false;
    }
    if (!argument_matches(constraint, witness.args[constraint.index])) {
      return false;
    }
  }
  return true;
}

bool arch_allowed(const Policy& policy, std::uint32_t arch) {
  if (policy.allowed_architectures.empty()) {
    return true;
  }
  return std::find(policy.allowed_architectures.begin(),
                   policy.allowed_architectures.end(),
                   arch) != policy.allowed_architectures.end();
}

std::vector<std::uint32_t> known_architectures() {
  return {kAuditArchX86_64, kAuditArchI386, kAuditArchAarch64,
          kAuditArchArm, kAuditArchRiscv64};
}

struct Domain {
  std::uint32_t lo = 0U;
  std::uint32_t hi = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t zeros = 0U;
  std::uint32_t ones = 0U;
  std::vector<std::uint32_t> any;

  bool impossible() const {
    if (lo > hi || (zeros & ones) != 0U) {
      return true;
    }
    if (lo == hi) {
      if ((lo & zeros) != 0U || (lo & ones) != ones) {
        return true;
      }
      for (std::uint32_t mask : any) {
        if ((lo & mask) == 0U) {
          return true;
        }
      }
    }
    for (std::uint32_t mask : any) {
      if ((mask & ~zeros) == 0U && (mask & ones) == 0U) {
        return true;
      }
    }
    return false;
  }

  std::optional<std::uint32_t> single_value() const {
    if (impossible()) {
      return std::nullopt;
    }
    if (lo == hi) {
      return lo;
    }
    if (((ones | zeros) == 0xFFFFFFFFU) && (ones & zeros) == 0U) {
      return ones;
    }
    return std::nullopt;
  }

  void require_ones(std::uint32_t mask) {
    ones |= mask;
  }

  void require_zeros(std::uint32_t mask) {
    zeros |= mask;
  }

  void require_any(std::uint32_t mask) {
    if ((mask & ones) != 0U) {
      return;
    }
    if ((mask & ~zeros) == 0U) {
      lo = 1U;
      hi = 0U;
      return;
    }
    any.push_back(mask);
  }

  void require_gt(std::uint32_t value) {
    if (value == std::numeric_limits<std::uint32_t>::max()) {
      lo = 1U;
      hi = 0U;
      return;
    }
    lo = std::max(lo, static_cast<std::uint32_t>(value + 1U));
  }

  void require_ge(std::uint32_t value) { lo = std::max(lo, value); }

  void require_le(std::uint32_t value) { hi = std::min(hi, value); }

  void require_lt(std::uint32_t value) {
    if (value == 0U) {
      lo = 1U;
      hi = 0U;
      return;
    }
    hi = std::min(hi, static_cast<std::uint32_t>(value - 1U));
  }
};

enum class ExprKind { constant, bits, opaque };

struct Expr {
  ExprKind kind = ExprKind::constant;
  std::uint32_t constant = 0U;
  std::size_t input = 0U;
  std::uint32_t dynamic_mask = 0U;
  std::uint32_t xor_mask = 0U;
  std::uint32_t ones_mask = 0U;
};

Expr make_constant(std::uint32_t value) {
  Expr expr;
  expr.kind = ExprKind::constant;
  expr.constant = value;
  return expr;
}

Expr make_input(std::size_t index) {
  Expr expr;
  expr.kind = ExprKind::bits;
  expr.input = index;
  expr.dynamic_mask = 0xFFFFFFFFU;
  return expr;
}

Expr make_opaque() {
  Expr expr;
  expr.kind = ExprKind::opaque;
  return expr;
}

Expr normalize_bits(Expr expr) {
  if (expr.kind != ExprKind::bits) {
    return expr;
  }
  expr.dynamic_mask &= 0xFFFFFFFFU;
  expr.xor_mask &= expr.dynamic_mask;
  expr.ones_mask &= ~expr.dynamic_mask;
  if (expr.dynamic_mask == 0U) {
    return make_constant(expr.ones_mask);
  }
  return expr;
}

Expr expr_and(Expr expr, std::uint32_t value) {
  if (expr.kind == ExprKind::constant) {
    return make_constant(expr.constant & value);
  }
  if (expr.kind == ExprKind::bits) {
    expr.dynamic_mask &= value;
    expr.xor_mask &= value;
    expr.ones_mask &= value;
    return normalize_bits(expr);
  }
  return make_opaque();
}

Expr expr_or(Expr expr, std::uint32_t value) {
  if (expr.kind == ExprKind::constant) {
    return make_constant(expr.constant | value);
  }
  if (expr.kind == ExprKind::bits) {
    expr.dynamic_mask &= ~value;
    expr.xor_mask &= ~value;
    expr.ones_mask |= value;
    return normalize_bits(expr);
  }
  return make_opaque();
}

Expr expr_xor(Expr expr, std::uint32_t value) {
  if (expr.kind == ExprKind::constant) {
    return make_constant(expr.constant ^ value);
  }
  if (expr.kind == ExprKind::bits) {
    expr.xor_mask ^= (value & expr.dynamic_mask);
    expr.ones_mask ^= (value & ~expr.dynamic_mask);
    return normalize_bits(expr);
  }
  return make_opaque();
}

std::optional<std::uint32_t> eval_expr_constant(const Expr& expr) {
  if (expr.kind == ExprKind::constant) {
    return expr.constant;
  }
  return std::nullopt;
}

std::optional<std::uint32_t> eval_expr_in_state(const Expr& expr,
                                                const std::array<Domain, 16>& input) {
  if (expr.kind == ExprKind::constant) {
    return expr.constant;
  }
  if (expr.kind != ExprKind::bits) {
    return std::nullopt;
  }
  if (expr.dynamic_mask == 0U) {
    return expr.ones_mask;
  }
  const Domain& domain = input[expr.input];
  const auto single = domain.single_value();
  if (!single.has_value()) {
    return std::nullopt;
  }
  const std::uint32_t dynamic =
      (*single & expr.dynamic_mask) ^ expr.xor_mask;
  return static_cast<std::uint32_t>(expr.ones_mask | dynamic);
}

enum class Cmp { equal, gt, ge, set };

struct MaskConstraint {
  std::size_t input = 0U;
  std::uint32_t dynamic_mask = 0U;
  std::uint32_t xor_mask = 0U;
  std::uint32_t ones_mask = 0U;
  Cmp cmp = Cmp::equal;
  bool truth = true;
  std::uint32_t rhs = 0U;
};

bool compare_value(std::uint32_t lhs, Cmp cmp, std::uint32_t rhs) {
  switch (cmp) {
    case Cmp::equal:
      return lhs == rhs;
    case Cmp::gt:
      return lhs > rhs;
    case Cmp::ge:
      return lhs >= rhs;
    case Cmp::set:
      return (lhs & rhs) != 0U;
  }
  return false;
}

bool mask_constraint_matches(const MaskConstraint& constraint,
                             std::uint32_t value) {
  const std::uint32_t dynamic =
      (value & constraint.dynamic_mask) ^ constraint.xor_mask;
  const std::uint32_t lhs = constraint.ones_mask | dynamic;
  const bool result = compare_value(lhs, constraint.cmp, constraint.rhs);
  return result == constraint.truth;
}

struct PathState {
  std::vector<std::size_t> path;
  std::size_t pc = 0U;
  std::array<Domain, kInputWords> input{};
  Expr a = make_constant(0U);
  Expr x = make_constant(0U);
  std::array<Expr, kScratchWords> memory{};
  std::array<bool, kScratchWords> initialized{};
  std::vector<MaskConstraint> masks;
  bool conditional_seen = false;
};

PathState initial_state() {
  PathState state;
  for (Expr& expr : state.memory) {
    expr = make_constant(0U);
  }
  return state;
}

bool apply_condition(PathState& state,
                     const Expr& expr,
                     Cmp cmp,
                     bool truth,
                     std::uint32_t rhs) {
  if (expr.kind == ExprKind::constant) {
    return compare_value(expr.constant, cmp, rhs) == truth;
  }
  if (expr.kind == ExprKind::opaque) {
    return true;
  }

  const std::uint32_t dynamic_mask = expr.dynamic_mask;
  const std::uint32_t fixed = expr.ones_mask;

  if (cmp == Cmp::equal && truth) {
    if ((rhs & ~dynamic_mask) != fixed) {
      return false;
    }
    const std::uint32_t wanted =
        (rhs & dynamic_mask) ^ (expr.xor_mask & dynamic_mask);
    state.input[expr.input].require_ones(wanted);
    state.input[expr.input].require_zeros(
        static_cast<std::uint32_t>((~wanted) & dynamic_mask));
    return !state.input[expr.input].impossible();
  }

  if (cmp == Cmp::set && !truth) {
    if ((fixed & rhs) != 0U) {
      return false;
    }
    const std::uint32_t dynamic = rhs & dynamic_mask;
    state.input[expr.input].require_ones(expr.xor_mask & dynamic);
    state.input[expr.input].require_zeros(
        static_cast<std::uint32_t>((~expr.xor_mask) & dynamic));
    return !state.input[expr.input].impossible();
  }

  if (cmp == Cmp::set && truth && (fixed & rhs) != 0U) {
    return true;
  }

  if (cmp == Cmp::set && truth) {
    const std::uint32_t dynamic = rhs & dynamic_mask;
    if (dynamic == 0U) {
      return false;
    }
    if ((expr.xor_mask & dynamic) == 0U) {
      state.input[expr.input].require_any(dynamic);
      return !state.input[expr.input].impossible();
    }
  }

  if ((cmp == Cmp::gt || cmp == Cmp::ge) && dynamic_mask == 0xFFFFFFFFU &&
      expr.xor_mask == 0U && fixed == 0U) {
    Domain& domain = state.input[expr.input];
    if (truth) {
      if (cmp == Cmp::gt) {
        domain.require_gt(rhs);
      } else {
        domain.require_ge(rhs);
      }
    } else {
      if (cmp == Cmp::gt) {
        domain.require_le(rhs);
      } else {
        domain.require_lt(rhs);
      }
    }
    return !domain.impossible();
  }

  MaskConstraint constraint;
  constraint.input = expr.input;
  constraint.dynamic_mask = expr.dynamic_mask;
  constraint.xor_mask = expr.xor_mask;
  constraint.ones_mask = expr.ones_mask;
  constraint.cmp = cmp;
  constraint.truth = truth;
  constraint.rhs = rhs;
  state.masks.push_back(constraint);
  return true;
}

struct WordRequirements {
  bool exact = false;
  std::uint32_t exact_value = 0U;
  std::uint32_t ones = 0U;
  std::uint32_t zeros = 0U;
  std::vector<std::uint32_t> not_equal;
};

bool apply_exact(WordRequirements& requirements, std::uint32_t value) {
  if (requirements.exact && requirements.exact_value != value) {
    return false;
  }
  if ((value & requirements.zeros) != 0U ||
      (value & requirements.ones) != requirements.ones) {
    return false;
  }
  requirements.exact = true;
  requirements.exact_value = value;
  requirements.ones = value;
  requirements.zeros = ~value;
  return true;
}

struct Target {
  std::array<WordRequirements, kInputWords> words{};
  std::string label;
};

bool find_masked_in_range(std::uint32_t lo,
                          std::uint32_t hi,
                          std::uint32_t ones,
                          std::uint32_t zeros,
                          std::uint32_t& value) {
  if (lo > hi || (ones & zeros) != 0U) {
    return false;
  }
  bool failed[32][2][2] = {};
  bool visited[32][2][2] = {};

  const auto dfs = [&](const auto& self,
                       int bit,
                       bool tight_lo,
                       bool tight_hi,
                       std::uint32_t prefix) -> std::optional<std::uint32_t> {
    if (bit < 0) {
      if (prefix >= lo && prefix <= hi) {
        return prefix;
      }
      return std::nullopt;
    }
    const int slot_bit = bit;
    const int slot_lo = tight_lo ? 1 : 0;
    const int slot_hi = tight_hi ? 1 : 0;
    if (failed[slot_bit][slot_lo][slot_hi]) {
      return std::nullopt;
    }
    if (visited[slot_bit][slot_lo][slot_hi]) {
      return std::nullopt;
    }
    visited[slot_bit][slot_lo][slot_hi] = true;

    const std::uint32_t bit_value = 1U << static_cast<unsigned>(bit);
    const std::uint32_t lo_bit = lo & bit_value;
    const std::uint32_t hi_bit = hi & bit_value;

    for (int chosen = 0; chosen <= 1; ++chosen) {
      if (chosen == 1 && (zeros & bit_value) != 0U) {
        continue;
      }
      if (chosen == 0 && (ones & bit_value) != 0U) {
        continue;
      }
      bool next_tight_lo = tight_lo;
      bool next_tight_hi = tight_hi;
      if (tight_lo) {
        if (chosen == 0 && lo_bit != 0U) {
          continue;
        }
        if (chosen == 1 && lo_bit == 0U) {
          next_tight_lo = false;
        }
      }
      if (tight_hi) {
        if (chosen == 1 && hi_bit == 0U) {
          continue;
        }
        if (chosen == 0 && hi_bit != 0U) {
          next_tight_hi = false;
        }
      }
      const std::uint32_t next_prefix =
          prefix | (chosen == 0 ? 0U : bit_value);
      auto result = self(self, bit - 1, next_tight_lo, next_tight_hi,
                         next_prefix);
      if (result.has_value()) {
        return result;
      }
    }
    failed[slot_bit][slot_lo][slot_hi] = true;
    return std::nullopt;
  };

  auto result = dfs(dfs, 31, true, true, 0U);
  if (!result.has_value()) {
    return false;
  }
  value = *result;
  return true;
}

bool satisfies_any(const Domain& domain, std::uint32_t value) {
  for (std::uint32_t mask : domain.any) {
    if ((value & mask) == 0U) {
      return false;
    }
  }
  return true;
}

bool pick_masked_value(const Domain& domain,
                       std::uint32_t extra_ones,
                       std::uint32_t extra_zeros,
                       const std::vector<std::uint32_t>& not_equal,
                       std::uint32_t& value) {
  const std::uint32_t ones = domain.ones | extra_ones;
  const std::uint32_t zeros = domain.zeros | extra_zeros;
  if ((ones & zeros) != 0U || domain.lo > domain.hi) {
    return false;
  }

  std::vector<std::uint32_t> any = domain.any;
  const auto solve_any = [&](const auto& self,
                             std::size_t index,
                             std::uint32_t forced_ones,
                             std::uint32_t forced_zeros,
                             std::uint32_t& result) -> bool {
    if (index == any.size()) {
      std::uint32_t candidate = 0U;
      if (!find_masked_in_range(domain.lo, domain.hi, forced_ones,
                                forced_zeros, candidate)) {
        return false;
      }
      for (std::uint32_t forbidden : not_equal) {
        if (candidate == forbidden) {
          return false;
        }
      }
      result = candidate;
      return true;
    }
    const std::uint32_t mask = any[index];
    if ((mask & forced_ones) != 0U) {
      return self(self, index + 1U, forced_ones, forced_zeros, result);
    }
    std::uint32_t choices = mask & ~forced_zeros;
    while (choices != 0U) {
      const std::uint32_t bit = choices & (~choices + 1U);
      choices &= ~bit;
      if (self(self, index + 1U, forced_ones | bit, forced_zeros, result)) {
        return true;
      }
    }
    return false;
  };

  if (solve_any(solve_any, 0U, ones, zeros, value)) {
    return true;
  }
  {
    for (std::size_t index = 0; index < not_equal.size(); ++index) {
      const std::uint32_t forbidden = not_equal[index];
      for (int bit = 0; bit < 32; ++bit) {
        const std::uint32_t bit_value = 1U << static_cast<unsigned>(bit);
        if ((forbidden & bit_value) != 0U) {
          if ((zeros & bit_value) != 0U || (ones & bit_value) != 0U) {
            continue;
          }
          std::vector<std::uint32_t> narrowed = not_equal;
          narrowed.erase(narrowed.begin() + static_cast<std::ptrdiff_t>(index));
          if (pick_masked_value(domain, extra_ones, extra_zeros | bit_value,
                                narrowed, value)) {
            return true;
          }
        } else {
          if ((zeros & bit_value) != 0U) {
            continue;
          }
          std::vector<std::uint32_t> narrowed = not_equal;
          narrowed.erase(narrowed.begin() + static_cast<std::ptrdiff_t>(index));
          if (pick_masked_value(domain, extra_ones | bit_value, extra_zeros,
                                narrowed, value)) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

bool pick_word(const PathState& state,
               std::size_t index,
               const WordRequirements& requirements,
               std::uint32_t& value) {
  const Domain& domain = state.input[index];
  std::uint32_t candidate = 0U;
  if (requirements.exact) {
    candidate = requirements.exact_value;
    if (candidate < domain.lo || candidate > domain.hi ||
        (candidate & domain.zeros) != 0U ||
        (candidate & domain.ones) != domain.ones ||
        !satisfies_any(domain, candidate)) {
      return false;
    }
    for (std::uint32_t forbidden : requirements.not_equal) {
      if (candidate == forbidden) {
        return false;
      }
    }
    value = candidate;
    return true;
  }
  return pick_masked_value(domain, requirements.ones, requirements.zeros,
                           requirements.not_equal, value);
}

std::vector<std::uint32_t> desired_outputs(const MaskConstraint& constraint) {
  const std::uint32_t fixed = constraint.ones_mask & ~constraint.dynamic_mask;
  const std::uint32_t dynamic = constraint.dynamic_mask;
  const std::uint32_t max_dynamic = dynamic;
  std::vector<std::uint32_t> outputs;
  const auto add = [&](std::uint32_t value) {
    if ((value & ~dynamic) == fixed) {
      outputs.push_back(value);
    }
  };

  if (constraint.cmp == Cmp::equal) {
    if (constraint.truth) {
      add(constraint.rhs);
    } else {
      add(static_cast<std::uint32_t>(constraint.rhs + 1U));
      add(static_cast<std::uint32_t>(constraint.rhs - 1U));
      add(fixed);
    }
  } else if (constraint.cmp == Cmp::gt) {
    if (constraint.truth) {
      add(static_cast<std::uint32_t>(constraint.rhs + 1U));
      add(max_dynamic | fixed);
    } else {
      add(constraint.rhs);
      add(fixed);
    }
  } else if (constraint.cmp == Cmp::ge) {
    if (constraint.truth) {
      add(constraint.rhs);
      add(max_dynamic | fixed);
    } else {
      add(static_cast<std::uint32_t>(constraint.rhs - 1U));
      add(fixed);
    }
  } else {
    if (constraint.truth) {
      add(constraint.rhs);
      std::uint32_t bits = constraint.rhs & dynamic;
      while (bits != 0U) {
        const std::uint32_t bit = bits & (~bits + 1U);
        bits &= ~bit;
        add(fixed | bit);
      }
    } else {
      add(fixed);
    }
  }
  std::sort(outputs.begin(), outputs.end());
  outputs.erase(std::unique(outputs.begin(), outputs.end()), outputs.end());
  return outputs;
}

bool masks_match_for_input(const PathState& state,
                           std::size_t index,
                           std::uint32_t value) {
  for (const MaskConstraint& constraint : state.masks) {
    if (constraint.input == index &&
        !mask_constraint_matches(constraint, value)) {
      return false;
    }
  }
  return true;
}

bool pick_path_word(const PathState& state,
                    std::size_t index,
                    const WordRequirements& requirements,
                    std::uint32_t& value) {
  if (pick_word(state, index, requirements, value) &&
      masks_match_for_input(state, index, value)) {
    return true;
  }

  for (const MaskConstraint& constraint : state.masks) {
    if (constraint.input != index) {
      continue;
    }
    for (std::uint32_t desired : desired_outputs(constraint)) {
      const std::uint32_t needed_dynamic =
          (desired ^ constraint.xor_mask) & constraint.dynamic_mask;
      const std::uint32_t ones =
          requirements.ones | needed_dynamic;
      const std::uint32_t zeros =
          requirements.zeros |
          static_cast<std::uint32_t>((~needed_dynamic) &
                                     constraint.dynamic_mask);
      std::uint32_t candidate = 0U;
      if (pick_masked_value(state.input[index], ones, zeros,
                            requirements.not_equal, candidate) &&
          masks_match_for_input(state, index, candidate)) {
        value = candidate;
        return true;
      }
    }
  }
  return false;
}

std::optional<Witness> make_witness(const PathState& state,
                                    const Target& target) {
  std::array<std::uint32_t, kInputWords> words{};
  for (std::size_t index = 0; index < kInputWords; ++index) {
    if (!pick_path_word(state, index, target.words[index], words[index])) {
      return std::nullopt;
    }
  }
  Witness witness;
  witness.arch = words[kArchWord];
  std::memcpy(&witness.nr, &words[kNrWord], sizeof(witness.nr));
  witness.instruction_pointer =
      combine64(words[kIpLowWord], words[kIpHighWord]);
  for (std::size_t index = 0; index < witness.args.size(); ++index) {
    witness.args[index] =
        combine64(words[kArgWordBase + index * 2U],
                  words[kArgWordBase + index * 2U + 1U]);
  }
  return witness;
}

SeccompData to_seccomp_data(const Witness& witness) {
  SeccompData data{};
  data.nr = witness.nr;
  data.arch = witness.arch;
  data.instruction_pointer = witness.instruction_pointer;
  data.args = witness.args;
  return data;
}

std::array<std::uint32_t, kInputWords> input_words(const SeccompData& data) {
  std::array<std::uint32_t, kInputWords> words{};
  std::uint32_t nr_bits = 0U;
  std::memcpy(&nr_bits, &data.nr, sizeof(nr_bits));
  words[kNrWord] = nr_bits;
  words[kArchWord] = data.arch;
  words[kIpLowWord] = low32(data.instruction_pointer);
  words[kIpHighWord] = high32(data.instruction_pointer);
  for (std::size_t index = 0; index < data.args.size(); ++index) {
    words[kArgWordBase + index * 2U] = low32(data.args[index]);
    words[kArgWordBase + index * 2U + 1U] = high32(data.args[index]);
  }
  return words;
}

std::uint32_t shift_count(std::uint32_t value) {
  return value & 0x1FU;
}

struct Exploration {
  std::vector<PathState> terminals;
  bool complete = true;
  bool path_limit_reached = false;
};

Exploration explore(const std::vector<SockFilter>& filter,
                    const AnalysisOptions& options) {
  Exploration result;
  std::vector<PathState> pending;
  PathState initial = initial_state();
  initial.pc = 0U;
  pending.push_back(std::move(initial));
  std::size_t visited = 0U;

  while (!pending.empty()) {
    if (visited >= options.max_paths) {
      result.path_limit_reached = true;
      result.complete = false;
      break;
    }
    ++visited;
    PathState state = std::move(pending.back());
    pending.pop_back();
    if (state.pc >= filter.size() || state.path.size() > filter.size()) {
      result.complete = false;
      continue;
    }
    state.path.push_back(state.pc);
    const SockFilter& instruction = filter[state.pc];
    const std::uint16_t code = instruction.code;

    if (code == bpf_ret_k || code == bpf_ret_a) {
      result.terminals.push_back(std::move(state));
      continue;
    }

    if (code == bpf_ld_w_abs) {
      state.a = make_input(static_cast<std::size_t>(instruction.k) / 4U);
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ld_w_len) {
      state.a = make_constant(static_cast<std::uint32_t>(kSeccompDataSize));
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ld_w_imm) {
      state.a = make_constant(instruction.k);
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ld_w_mem) {
      state.a = state.memory[instruction.k];
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ldx_w_len) {
      state.x = make_constant(static_cast<std::uint32_t>(kSeccompDataSize));
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ldx_w_imm) {
      state.x = make_constant(instruction.k);
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_ldx_w_mem) {
      state.x = state.memory[instruction.k];
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_st) {
      state.memory[instruction.k] = state.a;
      state.initialized[instruction.k] = true;
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_stx) {
      state.memory[instruction.k] = state.x;
      state.initialized[instruction.k] = true;
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_misc_tax) {
      state.x = state.a;
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }
    if (code == bpf_misc_txa) {
      state.a = state.x;
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }

    if ((code & kClassMask) == kClassAlu) {
      const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
      const bool from_x = (code & 0x08U) != 0U;
      const Expr rhs = from_x ? state.x : make_constant(instruction.k);
      const auto rhs_constant = eval_expr_constant(rhs);
      const auto a_constant = eval_expr_constant(state.a);
      if (op == kOpNeg) {
        if (a_constant.has_value()) {
          state.a = make_constant(0U - *a_constant);
        } else {
          state.a = make_opaque();
        }
      } else if (rhs_constant.has_value()) {
        if (a_constant.has_value()) {
          std::uint32_t value = 0U;
          switch (op) {
            case kOpAdd:
              value = static_cast<std::uint32_t>(*a_constant + *rhs_constant);
              break;
            case kOpSub:
              value = static_cast<std::uint32_t>(*a_constant - *rhs_constant);
              break;
            case kOpMul:
              value = static_cast<std::uint32_t>(*a_constant * *rhs_constant);
              break;
            case kOpDiv:
              value = *rhs_constant == 0U ? 0U : *a_constant / *rhs_constant;
              break;
            case kOpMod:
              value = *rhs_constant == 0U ? 0U : *a_constant % *rhs_constant;
              break;
            case kOpOr:
              value = *a_constant | *rhs_constant;
              break;
            case kOpAnd:
              value = *a_constant & *rhs_constant;
              break;
            case kOpLsh:
              value = static_cast<std::uint32_t>(
                  *a_constant << shift_count(*rhs_constant));
              break;
            case kOpRsh:
              value = *a_constant >> shift_count(*rhs_constant);
              break;
            case kOpXor:
              value = *a_constant ^ *rhs_constant;
              break;
            default:
              value = 0U;
              break;
          }
          state.a = make_constant(value);
        } else {
          switch (op) {
            case kOpAnd:
              state.a = expr_and(state.a, *rhs_constant);
              break;
            case kOpOr:
              state.a = expr_or(state.a, *rhs_constant);
              break;
            case kOpXor:
              state.a = expr_xor(state.a, *rhs_constant);
              break;
            default:
              state.a = make_opaque();
              break;
          }
        }
      } else {
        state.a = make_opaque();
      }
      ++state.pc;
      pending.push_back(std::move(state));
      continue;
    }

    if (code == (kClassJmp | kOpJa)) {
      const auto target = jump_target(state.pc, instruction.k, filter.size());
      if (!target.has_value()) {
        result.complete = false;
        continue;
      }
      state.pc = *target;
      pending.push_back(std::move(state));
      continue;
    }

    if (is_conditional_jump(code)) {
      const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
      const bool from_x = (code & 0x08U) != 0U;
      const Expr rhs = from_x ? state.x : make_constant(instruction.k);
      const auto rhs_constant = eval_expr_constant(rhs);
      const auto lhs = eval_expr_in_state(state.a, state.input);
      const auto jt = conditional_target(state.pc, instruction.jt,
                                         filter.size());
      const auto jf = conditional_target(state.pc, instruction.jf,
                                         filter.size());
      if (!jt.has_value() || !jf.has_value() || !rhs_constant.has_value()) {
        result.complete = false;
        continue;
      }
      const Cmp cmp = op == kOpJeq ? Cmp::equal
                       : op == kOpJgt ? Cmp::gt
                       : op == kOpJge ? Cmp::ge
                                      : Cmp::set;
      if (lhs.has_value()) {
        const bool taken = compare_value(*lhs, cmp, *rhs_constant);
        state.conditional_seen = true;
        state.pc = taken ? *jt : *jf;
        pending.push_back(std::move(state));
        continue;
      }

      const bool opaque_lhs = state.a.kind == ExprKind::opaque;
      PathState false_state = state;
      state.conditional_seen = true;
      false_state.conditional_seen = true;
      if (apply_condition(state, state.a, cmp, true, *rhs_constant)) {
        state.pc = *jt;
        pending.push_back(std::move(state));
      }
      if (apply_condition(false_state, false_state.a, cmp, false,
                          *rhs_constant)) {
        false_state.pc = *jf;
        pending.push_back(std::move(false_state));
      }
      if (opaque_lhs) {
        result.complete = false;
      }
      continue;
    }

    result.complete = false;
  }
  return result;
}

bool add_target_unique(std::vector<Target>& targets, const Target& target) {
  for (const Target& existing : targets) {
    bool same = true;
    for (std::size_t index = 0; index < kInputWords; ++index) {
      const WordRequirements& left = existing.words[index];
      const WordRequirements& right = target.words[index];
      if (left.exact != right.exact || left.exact_value != right.exact_value ||
          left.ones != right.ones || left.zeros != right.zeros ||
          left.not_equal != right.not_equal) {
        same = false;
        break;
      }
    }
    if (same) {
      return false;
    }
  }
  targets.push_back(target);
  return true;
}

bool require_word_bits(Target& target,
                       std::size_t index,
                       std::uint32_t ones,
                       std::uint32_t zeros) {
  WordRequirements& word = target.words[index];
  if ((ones & zeros) != 0U) {
    return false;
  }
  if (word.exact) {
    if ((word.exact_value & ones) != ones ||
        (word.exact_value & zeros) != 0U) {
      return false;
    }
  }
  word.ones |= ones;
  word.zeros |= zeros;
  return true;
}

bool require_word_exact(Target& target, std::size_t index, std::uint32_t value) {
  return apply_exact(target.words[index], value);
}

std::vector<Target> forbidden_targets_for_arch(std::uint32_t arch,
                                               const ForbiddenSyscall& forbidden) {
  Target base;
  base.label = "forbidden syscall";
  if (!require_word_exact(base, kArchWord, arch) ||
      !require_word_exact(base, kNrWord, forbidden.nr)) {
    return {};
  }
  std::vector<Target> targets;
  targets.push_back(base);

  for (const ArgumentConstraint& constraint : forbidden.arguments) {
    if (constraint.index >= 6U) {
      return {};
    }
    const std::size_t low_index =
        kArgWordBase + static_cast<std::size_t>(constraint.index) * 2U;
    const std::size_t high_index = low_index + 1U;
    const std::uint32_t low = low32(constraint.value);
    const std::uint32_t high = high32(constraint.value);
    std::vector<Target> expanded;
    for (const Target& target : targets) {
      switch (constraint.predicate) {
        case ArgumentPredicate::equal: {
          Target next = target;
          if (require_word_exact(next, low_index, low) &&
              require_word_exact(next, high_index, high)) {
            add_target_unique(expanded, next);
          }
          break;
        }
        case ArgumentPredicate::not_equal: {
          Target low_variant = target;
          low_variant.words[low_index].not_equal.push_back(low);
          add_target_unique(expanded, low_variant);
          Target high_variant = target;
          high_variant.words[high_index].not_equal.push_back(high);
          add_target_unique(expanded, high_variant);
          break;
        }
        case ArgumentPredicate::any_bits_set: {
          std::uint64_t bits = constraint.value;
          while (bits != 0U) {
            const std::size_t word_index =
                (bits & 0xFFFFFFFFULL) != 0U ? low_index : high_index;
            const std::uint32_t word_mask =
                (bits & 0xFFFFFFFFULL) != 0U
                    ? low32(bits)
                    : high32(bits);
            const std::uint32_t bit = word_mask & (0U - word_mask);
            Target next = target;
            if (require_word_bits(next, word_index, bit, 0U)) {
              add_target_unique(expanded, next);
            }
            bits &= ~(static_cast<std::uint64_t>(bit)
                      << (word_index == low_index ? 0U : 32U));
          }
          break;
        }
        case ArgumentPredicate::all_bits_set: {
          Target next = target;
          if (require_word_bits(next, low_index, low, 0U) &&
              require_word_bits(next, high_index, high, 0U)) {
            add_target_unique(expanded, next);
          }
          break;
        }
        case ArgumentPredicate::bits_clear: {
          Target next = target;
          if (require_word_bits(next, low_index, 0U, low) &&
              require_word_bits(next, high_index, 0U, high)) {
            add_target_unique(expanded, next);
          }
          break;
        }
        case ArgumentPredicate::non_zero: {
          Target low_variant = target;
          low_variant.words[low_index].not_equal.push_back(0U);
          add_target_unique(expanded, low_variant);
          Target high_variant = target;
          high_variant.words[high_index].not_equal.push_back(0U);
          add_target_unique(expanded, high_variant);
          break;
        }
        case ArgumentPredicate::high32_non_zero: {
          Target next = target;
          next.words[high_index].not_equal.push_back(0U);
          add_target_unique(expanded, next);
          break;
        }
      }
    }
    targets = std::move(expanded);
    if (targets.empty()) {
      return {};
    }
  }
  return targets;
}

std::vector<Target> architecture_targets(const Policy& policy) {
  std::vector<Target> targets;
  if (policy.allowed_architectures.empty()) {
    return targets;
  }
  for (std::uint32_t arch : known_architectures()) {
    if (arch_allowed(policy, arch)) {
      continue;
    }
    Target target;
    target.label = "disallowed architecture";
    if (require_word_exact(target, kArchWord, arch)) {
      targets.push_back(target);
    }
  }
  return targets;
}

std::vector<Target> forbidden_targets(const Policy& policy) {
  std::vector<Target> targets;
  if (policy.forbidden_syscalls.empty()) {
    return targets;
  }
  std::vector<std::uint32_t> arches = policy.allowed_architectures;
  if (arches.empty()) {
    arches.push_back(kAuditArchX86_64);
  }
  for (const ForbiddenSyscall& forbidden : policy.forbidden_syscalls) {
    for (std::uint32_t arch : arches) {
      std::vector<Target> generated =
          forbidden_targets_for_arch(arch, forbidden);
      for (Target& target : generated) {
        add_target_unique(targets, target);
      }
    }
  }
  return targets;
}

std::vector<Target> x32_targets(const Policy& policy) {
  std::vector<Target> targets;
  if (!policy.reject_x32_syscall_bit) {
    return targets;
  }
  Target target;
  target.label = "x32 syscall-number bypass";
  if (!require_word_exact(target, kArchWord, kAuditArchX86_64)) {
    return targets;
  }
  if (!require_word_bits(target, kNrWord, kX32SyscallBit, 0U)) {
    return targets;
  }
  targets.push_back(target);
  return targets;
}

std::vector<FindingKind> policy_violations(const Witness& witness,
                                           const Policy& policy) {
  std::vector<FindingKind> kinds;
  if (!arch_allowed(policy, witness.arch)) {
    kinds.push_back(FindingKind::architecture_confusion);
  }
  if (policy.reject_x32_syscall_bit &&
      witness.arch == kAuditArchX86_64 &&
      (static_cast<std::uint32_t>(witness.nr) & kX32SyscallBit) != 0U) {
    kinds.push_back(FindingKind::x32_bypass);
  }
  for (const ForbiddenSyscall& forbidden : policy.forbidden_syscalls) {
    if (forbidden_matches(forbidden, witness)) {
      kinds.push_back(FindingKind::forbidden_syscall);
      if (!forbidden.arguments.empty()) {
        kinds.push_back(FindingKind::argument_constraint_violation);
      }
      break;
    }
  }
  return kinds;
}

void add_kind_if_missing(std::vector<FindingKind>& kinds, FindingKind kind) {
  if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) {
    kinds.push_back(kind);
  }
}

std::string kinds_to_string(const std::vector<FindingKind>& kinds) {
  std::ostringstream out;
  bool first = true;
  for (FindingKind kind : kinds) {
    if (!first) {
      out << ", ";
    }
    first = false;
    switch (kind) {
      case FindingKind::architecture_confusion:
        out << "architecture_confusion";
        break;
      case FindingKind::x32_bypass:
        out << "x32_bypass";
        break;
      case FindingKind::forbidden_syscall:
        out << "forbidden_syscall";
        break;
      case FindingKind::argument_constraint_violation:
        out << "argument_constraint_violation";
        break;
      case FindingKind::default_allow:
        out << "default_allow";
        break;
      case FindingKind::invalid_return_action:
        out << "invalid_return_action";
        break;
      case FindingKind::analysis_incomplete:
        out << "analysis_incomplete";
        break;
    }
  }
  return out.str();
}

bool same_witness(const Witness& left, const Witness& right) {
  return left.arch == right.arch && left.nr == right.nr &&
         left.instruction_pointer == right.instruction_pointer &&
         left.args == right.args;
}

bool add_finding(std::vector<Finding>& findings,
                 const Finding& finding,
                 std::size_t limit) {
  for (Finding& existing : findings) {
    if (existing.filter_index == finding.filter_index &&
        existing.return_pc == finding.return_pc &&
        same_witness(existing.witness, finding.witness)) {
      for (FindingKind kind : finding.kinds) {
        add_kind_if_missing(existing.kinds, kind);
      }
      existing.explanation = kinds_to_string(existing.kinds);
      return false;
    }
  }
  if (findings.size() >= limit) {
    return false;
  }
  findings.push_back(finding);
  return true;
}

std::string summarize(bool safe,
                      bool complete,
                      bool path_limit,
                      const std::vector<Finding>& findings) {
  std::ostringstream out;
  if (safe) {
    out << "no policy bypass found";
  } else {
    out << findings.size() << " policy bypass witness(es)";
  }
  if (!complete) {
    out << "; analysis incomplete";
  }
  if (path_limit) {
    out << "; path limit reached";
  }
  return out.str();
}

}  // namespace

bool parse_filter_bytes(const std::uint8_t* bytes,
                        std::size_t size,
                        std::vector<SockFilter>& out,
                        ValidationError* error) {
  out.clear();
  if (bytes == nullptr || (size % 8U) != 0U) {
    if (error != nullptr) {
      *error = make_error(ValidationErrorCode::input_size, 0U,
                          "raw sock_filter input must be a multiple of 8 bytes");
    }
    return false;
  }
  const std::size_t count = size / 8U;
  out.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    const std::uint8_t* cursor = bytes + index * 8U;
    SockFilter instruction{};
    instruction.code = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(cursor[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(cursor[1]) << 8U));
    instruction.jt = cursor[2];
    instruction.jf = cursor[3];
    instruction.k =
        static_cast<std::uint32_t>(cursor[4]) |
        (static_cast<std::uint32_t>(cursor[5]) << 8U) |
        (static_cast<std::uint32_t>(cursor[6]) << 16U) |
        (static_cast<std::uint32_t>(cursor[7]) << 24U);
    out.push_back(instruction);
  }
  return true;
}

ValidationResult validate_filter(const std::vector<SockFilter>& filter,
                                 const ValidationOptions& options) {
  ValidationResult result;
  const std::size_t maximum =
      std::min(options.max_instructions, kMaxInstructions);
  if (filter.size() > maximum) {
    result.errors.push_back(make_error(
        ValidationErrorCode::too_many_instructions, 0U,
        "filter exceeds the configured maximum instruction count"));
  }
  if (filter.empty()) {
    result.errors.push_back(make_error(
        ValidationErrorCode::missing_return, 0U, "filter is empty"));
    return result;
  }

  bool opcodes_ok = true;
  for (std::size_t pc = 0; pc < filter.size(); ++pc) {
    if (!is_valid_opcode(filter, pc, result.errors)) {
      opcodes_ok = false;
    }
  }
  if (opcodes_ok) {
    validate_jumps(filter, result.errors);
    validate_returns_reachable(filter, result.errors);
  }
  if (opcodes_ok) {
    validate_scratch_initialization(filter, result.errors);
  }
  return result;
}

ValidationResult validate_filter_bytes(const std::uint8_t* bytes,
                                       std::size_t size,
                                       const ValidationOptions& options) {
  ValidationResult result;
  std::vector<SockFilter> filter;
  ValidationError parse_error;
  if (!parse_filter_bytes(bytes, size, filter, &parse_error)) {
    result.errors.push_back(std::move(parse_error));
    return result;
  }
  return validate_filter(filter, options);
}

Action decode_action(std::uint32_t return_value) noexcept {
  switch (action_bits(return_value)) {
    case kRetKillProcess:
      return Action::kill_process;
    case kRetKillThread:
      return Action::kill_thread;
    case kRetTrap:
      return Action::trap;
    case kRetErrno:
      return Action::errno_action;
    case kRetUserNotif:
      return Action::user_notif;
    case kRetTrace:
      return Action::trace;
    case kRetLog:
      return Action::log;
    case kRetAllow:
      return Action::allow;
    default:
      return Action::unknown;
  }
}

bool is_valid_return_value(std::uint32_t return_value) noexcept {
  return decode_action(return_value) != Action::unknown;
}

bool is_allow(std::uint32_t return_value) noexcept {
  return decode_action(return_value) == Action::allow;
}

const char* action_name(Action action) noexcept {
  switch (action) {
    case Action::kill_process:
      return "KILL_PROCESS";
    case Action::kill_thread:
      return "KILL_THREAD";
    case Action::trap:
      return "TRAP";
    case Action::errno_action:
      return "ERRNO";
    case Action::user_notif:
      return "USER_NOTIF";
    case Action::trace:
      return "TRACE";
    case Action::log:
      return "LOG";
    case Action::allow:
      return "ALLOW";
    case Action::unknown:
      return "UNKNOWN";
  }
  return "UNKNOWN";
}

std::uint32_t compose_actions(std::uint32_t current,
                              std::uint32_t candidate) noexcept {
  const Action current_action = decode_action(current);
  const Action candidate_action = decode_action(candidate);
  if (current_action == Action::unknown || candidate_action == Action::unknown) {
    return current_action == Action::unknown ? current : candidate;
  }
  if (action_rank(candidate_action) > action_rank(current_action)) {
    return candidate;
  }
  return current;
}

bool evaluate_filter(const std::vector<SockFilter>& filter,
                     const SeccompData& data,
                     std::uint32_t& return_value,
                     std::size_t* steps) {
  if (filter.empty() || filter.size() > kMaxInstructions) {
    return false;
  }
  const std::array<std::uint32_t, kInputWords> words = input_words(data);
  std::uint32_t a = 0U;
  std::uint32_t x = 0U;
  std::array<std::uint32_t, kScratchWords> memory{};
  std::array<bool, kScratchWords> initialized{};
  std::size_t pc = 0U;
  std::size_t count = 0U;

  while (pc < filter.size()) {
    if (count++ > filter.size()) {
      return false;
    }
    const SockFilter& instruction = filter[pc];
    const std::uint16_t code = instruction.code;
    if (code == bpf_ld_w_abs) {
      if ((instruction.k & kInputIndexMask) != 0U ||
          static_cast<std::uint64_t>(instruction.k) + 4U >
              kSeccompDataSize) {
        return false;
      }
      const std::size_t index = static_cast<std::size_t>(instruction.k) / 4U;
      if (index >= words.size()) {
        return false;
      }
      a = words[index];
      ++pc;
    } else if (code == bpf_ld_w_len) {
      a = static_cast<std::uint32_t>(kSeccompDataSize);
      ++pc;
    } else if (code == bpf_ld_w_imm) {
      a = instruction.k;
      ++pc;
    } else if (code == bpf_ld_w_mem) {
      if (instruction.k >= kScratchWords || !initialized[instruction.k]) {
        return false;
      }
      a = memory[instruction.k];
      ++pc;
    } else if (code == bpf_ldx_w_len) {
      x = static_cast<std::uint32_t>(kSeccompDataSize);
      ++pc;
    } else if (code == bpf_ldx_w_imm) {
      x = instruction.k;
      ++pc;
    } else if (code == bpf_ldx_w_mem) {
      if (instruction.k >= kScratchWords || !initialized[instruction.k]) {
        return false;
      }
      x = memory[instruction.k];
      ++pc;
    } else if (code == bpf_st) {
      if (instruction.k >= kScratchWords) {
        return false;
      }
      memory[instruction.k] = a;
      initialized[instruction.k] = true;
      ++pc;
    } else if (code == bpf_stx) {
      if (instruction.k >= kScratchWords) {
        return false;
      }
      memory[instruction.k] = x;
      initialized[instruction.k] = true;
      ++pc;
    } else if (code == bpf_misc_tax) {
      x = a;
      ++pc;
    } else if (code == bpf_misc_txa) {
      a = x;
      ++pc;
    } else if ((code & kClassMask) == kClassAlu) {
      const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
      const bool from_x = (code & 0x08U) != 0U;
      const std::uint32_t rhs = from_x ? x : instruction.k;
      std::uint32_t value = 0U;
      switch (op) {
        case kOpAdd:
          value = static_cast<std::uint32_t>(a + rhs);
          break;
        case kOpSub:
          value = static_cast<std::uint32_t>(a - rhs);
          break;
        case kOpMul:
          value = static_cast<std::uint32_t>(a * rhs);
          break;
        case kOpDiv:
          if (rhs == 0U) {
            return false;
          }
          value = a / rhs;
          break;
        case kOpMod:
          if (rhs == 0U) {
            return false;
          }
          value = a % rhs;
          break;
        case kOpOr:
          value = a | rhs;
          break;
        case kOpAnd:
          value = a & rhs;
          break;
        case kOpLsh:
          value = static_cast<std::uint32_t>(a << shift_count(rhs));
          break;
        case kOpRsh:
          value = a >> shift_count(rhs);
          break;
        case kOpNeg:
          value = 0U - a;
          break;
        case kOpXor:
          value = a ^ rhs;
          break;
        default:
          return false;
      }
      a = value;
      ++pc;
    } else if (code == (kClassJmp | kOpJa)) {
      const auto target = jump_target(pc, instruction.k, filter.size());
      if (!target.has_value()) {
        return false;
      }
      pc = *target;
    } else if (is_conditional_jump(code)) {
      const std::uint16_t op = static_cast<std::uint16_t>(code & 0xF0U);
      const bool from_x = (code & 0x08U) != 0U;
      const std::uint32_t rhs = from_x ? x : instruction.k;
      bool taken = false;
      if (op == kOpJeq) {
        taken = a == rhs;
      } else if (op == kOpJgt) {
        taken = a > rhs;
      } else if (op == kOpJge) {
        taken = a >= rhs;
      } else if (op == kOpJset) {
        taken = (a & rhs) != 0U;
      } else {
        return false;
      }
      const std::uint8_t offset = taken ? instruction.jt : instruction.jf;
      const auto target = conditional_target(pc, offset, filter.size());
      if (!target.has_value()) {
        return false;
      }
      pc = *target;
    } else if (code == bpf_ret_k) {
      return_value = instruction.k;
      if (steps != nullptr) {
        *steps = count;
      }
      return true;
    } else if (code == bpf_ret_a) {
      return_value = a;
      if (steps != nullptr) {
        *steps = count;
      }
      return true;
    } else {
      return false;
    }
  }
  return false;
}

bool evaluate_stack(const std::vector<std::vector<SockFilter>>& filters,
                    const SeccompData& data,
                    std::uint32_t& return_value) noexcept {
  std::uint32_t composed = kRetAllow;
  for (const std::vector<SockFilter>& filter : filters) {
    std::uint32_t current = 0U;
    if (!evaluate_filter(filter, data, current)) {
      return false;
    }
    composed = compose_actions(composed, current);
    if (decode_action(composed) == Action::unknown) {
      return_value = composed;
      return true;
    }
  }
  return_value = composed;
  return true;
}

AnalysisResult analyze_filter(const std::vector<SockFilter>& filter,
                              const Policy& policy,
                              const AnalysisOptions& options) {
  AnalysisResult result;
  result.validation = validate_filter(filter);
  if (!result.validation.ok()) {
    result.safe = false;
    result.complete = false;
    result.summary = "filter failed seccomp instruction validation";
    return result;
  }

  const Exploration exploration = explore(filter, options);
  result.complete = exploration.complete;
  result.path_limit_reached = exploration.path_limit_reached;
  std::vector<Target> targets = architecture_targets(policy);
  const std::vector<Target> forbidden = forbidden_targets(policy);
  targets.insert(targets.end(), forbidden.begin(), forbidden.end());
  const std::vector<Target> x32 = x32_targets(policy);
  targets.insert(targets.end(), x32.begin(), x32.end());

  for (const PathState& terminal : exploration.terminals) {
    if (filter[terminal.path.back()].code == bpf_ret_a) {
      const auto return_constant =
          eval_expr_in_state(terminal.a, terminal.input);
      if (!return_constant.has_value()) {
        result.complete = false;
        continue;
      }
      if (!is_valid_return_value(*return_constant)) {
        const Target empty_target;
        const auto witness = make_witness(terminal, empty_target);
        if (witness.has_value()) {
          Finding finding;
          finding.kinds.push_back(FindingKind::invalid_return_action);
          finding.witness = *witness;
          finding.return_value = *return_constant;
          finding.return_pc = terminal.path.back();
          finding.path = terminal.path;
          finding.explanation =
              "BPF_RET|BPF_A produces an invalid SECCOMP_RET_* value";
          add_finding(result.findings, finding, options.max_findings);
        }
        continue;
      }
    }
    std::vector<Target> path_targets = targets;
    for (const Target& target : path_targets) {
      const auto witness = make_witness(terminal, target);
      if (!witness.has_value()) {
        continue;
      }
      const SeccompData data = to_seccomp_data(*witness);
      std::uint32_t return_value = 0U;
      if (!evaluate_filter(filter, data, return_value)) {
        result.complete = false;
        continue;
      }
      if (!is_allow(return_value)) {
        if (decode_action(return_value) == Action::unknown) {
          Finding finding;
          finding.kinds.push_back(FindingKind::invalid_return_action);
          finding.witness = *witness;
          finding.return_value = return_value;
          finding.return_pc = terminal.path.back();
          finding.path = terminal.path;
          finding.explanation =
              "filter returned an unknown SECCOMP_RET_* value";
          add_finding(result.findings, finding, options.max_findings);
        }
        continue;
      }
      std::vector<FindingKind> kinds = policy_violations(*witness, policy);
      if (kinds.empty()) {
        continue;
      }
      if (terminal.conditional_seen) {
        add_kind_if_missing(kinds, FindingKind::default_allow);
      }
      Finding finding;
      finding.kinds = std::move(kinds);
      finding.witness = *witness;
      finding.return_value = return_value;
      finding.return_pc = terminal.path.back();
      finding.path = terminal.path;
      finding.explanation = kinds_to_string(finding.kinds);
      add_finding(result.findings, finding, options.max_findings);
    }
  }

  if (result.findings.size() >= options.max_findings) {
    result.complete = false;
  }
  if (!result.complete) {
    Finding finding;
    finding.kinds.push_back(FindingKind::analysis_incomplete);
    finding.explanation =
        "symbolic exploration was incomplete; safe cannot be proven";
    add_finding(result.findings, finding, options.max_findings);
  }
  result.safe = result.findings.empty() && result.complete;
  result.summary = summarize(result.safe, result.complete,
                             result.path_limit_reached, result.findings);
  return result;
}

AnalysisResult analyze_filter_bytes(const std::uint8_t* bytes,
                                    std::size_t size,
                                    const Policy& policy,
                                    const AnalysisOptions& options) {
  AnalysisResult result;
  std::vector<SockFilter> filter;
  ValidationError parse_error;
  if (!parse_filter_bytes(bytes, size, filter, &parse_error)) {
    result.validation.errors.push_back(std::move(parse_error));
    result.safe = false;
    result.complete = false;
    result.summary = "raw filter could not be parsed";
    return result;
  }
  return analyze_filter(filter, policy, options);
}

AnalysisResult analyze_stack(
    const std::vector<std::vector<SockFilter>>& filters,
    const Policy& policy,
    const AnalysisOptions& options) {
  AnalysisResult result;
  if (filters.empty()) {
    result.safe = false;
    result.complete = false;
    result.summary = "empty filter stack";
    return result;
  }

  std::vector<AnalysisResult> individual;
  individual.reserve(filters.size());
  for (const std::vector<SockFilter>& filter : filters) {
    individual.push_back(analyze_filter(filter, policy, options));
    for (const ValidationError& error : individual.back().validation.errors) {
      result.validation.errors.push_back(error);
    }
    result.complete = result.complete && individual.back().complete;
    result.path_limit_reached =
        result.path_limit_reached || individual.back().path_limit_reached;
  }
  if (!result.validation.ok()) {
    result.safe = false;
    result.complete = false;
    result.summary = "filter stack failed instruction validation";
    return result;
  }

  for (std::size_t index = 0; index < individual.size(); ++index) {
    for (const Finding& candidate : individual[index].findings) {
      if (candidate.kinds.size() == 1U &&
          candidate.kinds[0] == FindingKind::analysis_incomplete) {
        continue;
      }
      const SeccompData data = to_seccomp_data(candidate.witness);
      std::uint32_t composed = 0U;
      if (!evaluate_stack(filters, data, composed)) {
        result.complete = false;
        continue;
      }
      if (!is_allow(composed)) {
        continue;
      }
      std::vector<FindingKind> kinds =
          policy_violations(candidate.witness, policy);
      if (kinds.empty()) {
        continue;
      }
      if (std::find(candidate.kinds.begin(), candidate.kinds.end(),
                    FindingKind::default_allow) != candidate.kinds.end()) {
        add_kind_if_missing(kinds, FindingKind::default_allow);
      }
      Finding finding;
      finding.kinds = std::move(kinds);
      finding.witness = candidate.witness;
      finding.return_value = composed;
      finding.return_pc = candidate.return_pc;
      finding.filter_index = index;
      finding.path = candidate.path;
      finding.explanation = kinds_to_string(finding.kinds);
      add_finding(result.findings, finding, options.max_findings);
    }
  }
  if (result.findings.size() >= options.max_findings) {
    result.complete = false;
  }
  result.safe = result.findings.empty() && result.complete;
  result.summary = summarize(result.safe, result.complete,
                             result.path_limit_reached, result.findings);
  return result;
}

}  // namespace seccomp_verify
