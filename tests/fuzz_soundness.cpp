#include "ebpf_verify.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>

namespace {

using namespace ebpf;

struct FuzzContext {
    std::uint64_t seed{0};
    std::uint64_t iteration{0};
    const char* phase{"startup"};
};

FuzzContext context;
std::uint64_t checks = 0;

[[noreturn]] void fail_impl(const char* expression, const char* file,
                            int line)
{
    std::fprintf(stderr,
                 "SOUNDNESS FAILURE\n"
                 "  expression: %s\n"
                 "  location:   %s:%d\n"
                 "  phase:      %s\n"
                 "  seed:       0x%016llx\n"
                 "  iteration:  %llu\n",
                 expression, file, line, context.phase,
                 static_cast<unsigned long long>(context.seed),
                 static_cast<unsigned long long>(context.iteration));
    std::exit(1);
}

#define REQUIRE(cond)                                                    \
    do {                                                                 \
        ++checks;                                                        \
        if (!(cond))                                                     \
            fail_impl(#cond, __FILE__, __LINE__);                        \
    } while (false)

std::uint64_t random_delta(std::mt19937_64& rng)
{
    switch (static_cast<unsigned int>(rng() % 5u)) {
    case 0:
        return 0;
    case 1:
        return rng() % 64u;
    case 2:
        return rng() % 4096u;
    case 3:
        return rng() % (std::uint64_t{1} << 20);
    default:
        return rng();
    }
}

RegState random_state_containing(std::uint64_t seed, std::mt19937_64& rng)
{
    RegState state;

    std::uint64_t mask = 0;
    switch (static_cast<unsigned int>(rng() % 6u)) {
    case 0:
        mask = 0;
        break;
    case 1:
        mask = rng() & 0xffu;
        break;
    case 2:
        mask = rng() & 0xffffu;
        break;
    case 3:
        mask = rng() & 0xffffffffu;
        break;
    case 4:
        mask = rng() & rng();
        break;
    default:
        mask = rng();
        break;
    }
    state.var_off = tnum{seed & ~mask, mask};

    const std::uint64_t du = random_delta(rng);
    const std::uint64_t dv = random_delta(rng);
    state.bounds.umin_value = seed >= du ? seed - du : 0;
    state.bounds.umax_value =
        U64_MAX_VALUE - seed >= dv ? seed + dv : U64_MAX_VALUE;

    const std::int64_t sx = u64_as_s64(seed);
    if ((rng() % 8u) == 0) {
        state.bounds.smin_value =
            std::numeric_limits<std::int64_t>::min();
        state.bounds.smax_value =
            std::numeric_limits<std::int64_t>::max();
    } else {
        const std::int64_t delta =
            static_cast<std::int64_t>(rng() % 4096u);
        state.bounds.smin_value =
            sx < std::numeric_limits<std::int64_t>::min() + delta
                ? std::numeric_limits<std::int64_t>::min()
                : sx - delta;
        state.bounds.smax_value =
            sx > std::numeric_limits<std::int64_t>::max() - delta
                ? std::numeric_limits<std::int64_t>::max()
                : sx + delta;
    }

    const std::uint32_t low = low32(seed);
    if ((rng() % 8u) == 0) {
        state.bounds.u32_min_value = 0;
        state.bounds.u32_max_value = U32_MAX_VALUE;
    } else {
        const std::uint32_t delta =
            static_cast<std::uint32_t>(rng() % 65536u);
        state.bounds.u32_min_value =
            low >= delta ? low - delta : 0;
        state.bounds.u32_max_value =
            U32_MAX_VALUE - low >= delta ? low + delta : U32_MAX_VALUE;
    }

    const std::int64_t slow = u32_as_s32(low);
    if ((rng() % 8u) == 0) {
        state.bounds.s32_min_value =
            std::numeric_limits<std::int32_t>::min();
        state.bounds.s32_max_value =
            std::numeric_limits<std::int32_t>::max();
    } else {
        const std::int64_t delta =
            static_cast<std::int64_t>(rng() % 65536u);
        const std::int64_t lo = slow - delta;
        const std::int64_t hi = slow + delta;
        state.bounds.s32_min_value =
            lo < std::numeric_limits<std::int32_t>::min()
                ? std::numeric_limits<std::int32_t>::min()
                : static_cast<std::int32_t>(lo);
        state.bounds.s32_max_value =
            hi > std::numeric_limits<std::int32_t>::max()
                ? std::numeric_limits<std::int32_t>::max()
                : static_cast<std::int32_t>(hi);
    }

    state.sync();
    REQUIRE(state.valid);
    REQUIRE(state.contains(seed));
    return state;
}

std::vector<std::uint64_t> sample_members(const RegState& state,
                                          std::uint64_t seed,
                                          std::mt19937_64& rng,
                                          std::size_t max_count)
{
    std::vector<std::uint64_t> out;
    out.push_back(seed);

    const auto add = [&](std::uint64_t v) {
        if (out.size() >= max_count)
            return;
        if (!state.contains(v))
            return;
        for (const std::uint64_t existing : out) {
            if (existing == v)
                return;
        }
        out.push_back(v);
    };

    add(state.bounds.umin_value);
    add(state.bounds.umax_value);
    for (unsigned int attempt = 0;
         attempt < 64 && out.size() < max_count; ++attempt) {
        const std::uint64_t candidate =
            state.var_off.value |
            (rng() & state.var_off.mask);
        add(candidate);
    }
    return out;
}

std::uint64_t concrete_alu(std::uint64_t x, std::uint64_t y,
                           AluOp op, bool is32)
{
    if (is32) {
        const std::uint32_t a = low32(x);
        const std::uint32_t b = low32(y);
        std::uint32_t r = 0;
        switch (op) {
        case AluOp::Add:
            r = a + b;
            break;
        case AluOp::Sub:
            r = a - b;
            break;
        case AluOp::Mul:
            r = a * b;
            break;
        case AluOp::And:
            r = a & b;
            break;
        case AluOp::Or:
            r = a | b;
            break;
        case AluOp::Xor:
            r = a ^ b;
            break;
        case AluOp::Neg:
            r = std::uint32_t{0} - a;
            break;
        case AluOp::Mov:
            r = b;
            break;
        case AluOp::Lsh:
        case AluOp::Rsh:
        case AluOp::Arsh:
            r = a;
            break;
        }
        return static_cast<std::uint64_t>(r);
    }

    switch (op) {
    case AluOp::Add:
        return x + y;
    case AluOp::Sub:
        return x - y;
    case AluOp::Mul:
        return x * y;
    case AluOp::And:
        return x & y;
    case AluOp::Or:
        return x | y;
    case AluOp::Xor:
        return x ^ y;
    case AluOp::Neg:
        return std::uint64_t{0} - x;
    case AluOp::Mov:
        return y;
    case AluOp::Lsh:
    case AluOp::Rsh:
    case AluOp::Arsh:
        return x;
    }
    return 0;
}

void check_binary_ops(const RegState& a, const RegState& b,
                      const std::vector<std::uint64_t>& xs,
                      const std::vector<std::uint64_t>& ys,
                      bool is32)
{
    const AluOp ops[] = {
        AluOp::Add, AluOp::Sub, AluOp::Mul,
        AluOp::And, AluOp::Or, AluOp::Xor,
    };
    for (const AluOp op : ops) {
        const RegState out = apply_alu(a, b, op, is32);
        REQUIRE(out.valid);
        for (const std::uint64_t x : xs) {
            for (const std::uint64_t y : ys)
                REQUIRE(out.contains(concrete_alu(x, y, op, is32)));
        }
    }
}

std::uint64_t concrete_shift(std::uint64_t x, unsigned int shift,
                             AluOp op, bool is32)
{
    if (is32) {
        const unsigned int s = shift & 31u;
        const std::uint32_t a = low32(x);
        if (op == AluOp::Lsh)
            return static_cast<std::uint64_t>(a << s);
        if (op == AluOp::Rsh)
            return static_cast<std::uint64_t>(a >> s);
        return static_cast<std::uint64_t>(
            tnum_arshift_bits32(a, s));
    }
    const unsigned int s = shift & 63u;
    if (op == AluOp::Lsh)
        return x << s;
    if (op == AluOp::Rsh)
        return x >> s;
    return tnum_arshift_bits(x, s);
}

void check_shift_ops(const RegState& a,
                     const std::vector<std::uint64_t>& xs,
                     const AluOp op, bool is32)
{
    const AluOp shifts[] = {AluOp::Lsh, AluOp::Rsh, AluOp::Arsh};
    for (const AluOp shift_op : shifts) {
        for (unsigned int s = 0; s < (is32 ? 32u : 64u); ++s) {
            const RegState out =
                apply_alu(a, RegState::constant(s), shift_op, is32);
            REQUIRE(out.valid);
            for (const std::uint64_t x : xs) {
                REQUIRE(out.contains(
                    concrete_shift(x, s, shift_op, is32)));
            }
        }
    }
    (void)op;
}

bool concrete_compare(std::uint64_t x, std::uint64_t y,
                      CompareOp op, bool is32)
{
    return evaluate_compare(x, y, op, is32);
}

void check_branch(const RegState& a, const RegState& b,
                  const std::vector<std::uint64_t>& xs,
                  const std::vector<std::uint64_t>& ys,
                  CompareOp op, bool is32)
{
    const BranchPaths paths = branch_narrow(a, b, op, is32);
    for (const std::uint64_t x : xs) {
        for (const std::uint64_t y : ys) {
            if (concrete_compare(x, y, op, is32)) {
                REQUIRE(paths.true_possible);
                REQUIRE(paths.dst_true.contains(x));
                REQUIRE(paths.src_true.contains(y));
            } else {
                REQUIRE(paths.false_possible);
                REQUIRE(paths.dst_false.contains(x));
                REQUIRE(paths.src_false.contains(y));
            }
        }
    }
}

void run_algebra_fuzz(std::uint64_t iterations, std::mt19937_64& rng)
{
    context.phase = "algebra";
    for (std::uint64_t i = 0; i < iterations; ++i) {
        context.iteration = i;
        const std::uint64_t x = rng();
        const std::uint64_t y = rng();
        const RegState a = random_state_containing(x, rng);
        const RegState b = random_state_containing(y, rng);
        const std::vector<std::uint64_t> xs =
            sample_members(a, x, rng, 3);
        const std::vector<std::uint64_t> ys =
            sample_members(b, y, rng, 3);

        check_binary_ops(a, b, xs, ys, false);
        check_binary_ops(a, b, xs, ys, true);

        if ((i % 16u) == 0) {
            check_shift_ops(a, xs, AluOp::Lsh, false);
            check_shift_ops(a, xs, AluOp::Rsh, true);
        }
    }
}

void run_state_preservation_fuzz(std::uint64_t iterations,
                                 std::mt19937_64& rng)
{
    context.phase = "state-preservation";
    for (std::uint64_t i = 0; i < iterations; ++i) {
        context.iteration = i;
        const std::uint64_t seed = rng();
        std::uint64_t mask = rng() & rng();
        if ((rng() % 4u) == 0)
            mask &= 0xffffu;
        const std::uint64_t value = seed & ~mask;

        std::vector<std::uint64_t> members;
        members.push_back(seed);
        for (unsigned int k = 0; k < 3; ++k)
            members.push_back(value | (rng() & mask));

        RegState state;
        state.var_off = tnum{value, mask};
        std::uint64_t umin = members[0];
        std::uint64_t umax = members[0];
        std::int64_t smin = u64_as_s64(members[0]);
        std::int64_t smax = smin;
        std::uint32_t u32min = low32(members[0]);
        std::uint32_t u32max = u32min;
        std::int32_t s32min = u32_as_s32(u32min);
        std::int32_t s32max = s32min;
        for (const std::uint64_t v : members) {
            umin = std::min(umin, v);
            umax = std::max(umax, v);
            smin = std::min(smin, u64_as_s64(v));
            smax = std::max(smax, u64_as_s64(v));
            u32min = std::min(u32min, low32(v));
            u32max = std::max(u32max, low32(v));
            s32min = std::min(s32min, u32_as_s32(low32(v)));
            s32max = std::max(s32max, u32_as_s32(low32(v)));
        }
        state.bounds.umin_value = umin;
        state.bounds.umax_value = umax;
        state.bounds.smin_value = smin;
        state.bounds.smax_value = smax;
        state.bounds.u32_min_value = u32min;
        state.bounds.u32_max_value = u32max;
        state.bounds.s32_min_value = s32min;
        state.bounds.s32_max_value = s32max;

        state.sync();
        REQUIRE(state.valid);
        for (const std::uint64_t v : members)
            REQUIRE(state.contains(v));
    }
}

void run_branch_fuzz(std::uint64_t iterations, std::mt19937_64& rng)
{
    context.phase = "branch";
    const CompareOp ops[] = {
        CompareOp::JGT, CompareOp::JGE, CompareOp::JLT,
        CompareOp::JLE, CompareOp::JSGT, CompareOp::JSGE,
        CompareOp::JSLT, CompareOp::JSLE, CompareOp::JEQ,
        CompareOp::JNE,
    };

    for (std::uint64_t i = 0; i < iterations; ++i) {
        context.iteration = i;
        const std::uint64_t x = rng();
        const std::uint64_t y = rng();
        const RegState a = random_state_containing(x, rng);
        const RegState b = random_state_containing(y, rng);
        const std::vector<std::uint64_t> xs =
            sample_members(a, x, rng, 4);
        const std::vector<std::uint64_t> ys =
            sample_members(b, y, rng, 4);
        const CompareOp op =
            ops[static_cast<std::size_t>(rng() % 10u)];
        const bool is32 = (rng() % 2u) == 0;

        check_branch(a, b, xs, ys, op, is32);

        if ((i % 5u) == 0) {
            const BranchPaths same =
                branch_narrow(a, a, op, is32, true);
            for (const std::uint64_t sx : xs) {
                if (concrete_compare(sx, sx, op, is32)) {
                    REQUIRE(same.true_possible);
                    REQUIRE(same.dst_true.contains(sx));
                } else {
                    REQUIRE(same.false_possible);
                    REQUIRE(same.dst_false.contains(sx));
                }
            }
        }
    }
}

void run_variable_shift_fuzz(std::uint64_t iterations,
                             std::mt19937_64& rng)
{
    context.phase = "variable-shift";
    const AluOp shifts[] = {AluOp::Lsh, AluOp::Rsh, AluOp::Arsh};

    for (std::uint64_t i = 0; i < iterations; ++i) {
        context.iteration = i;
        const std::uint64_t x = rng();
        const RegState a = random_state_containing(x, rng);
        const bool is32 = (rng() % 2u) == 0;
        const AluOp op =
            shifts[static_cast<std::size_t>(rng() % 3u)];

        RegState shift_state;
        shift_state.bounds.umin_value = 0;
        shift_state.bounds.umax_value = is32 ? 31 : 63;
        shift_state.sync();
        REQUIRE(shift_state.valid);

        const RegState out = apply_alu(a, shift_state, op, is32);
        REQUIRE(out.valid);
        const std::vector<std::uint64_t> xs =
            sample_members(a, x, rng, 4);
        for (unsigned int k = 0; k < 8; ++k) {
            const unsigned int shift = static_cast<unsigned int>(
                rng() % (is32 ? 32u : 64u));
            REQUIRE(shift_state.contains(shift));
            for (const std::uint64_t value : xs) {
                REQUIRE(out.contains(
                    concrete_shift(value, shift, op, is32)));
            }
        }
    }
}

void run_tnum_fuzz(std::uint64_t iterations, std::mt19937_64& rng)
{
    context.phase = "tnum";
    for (std::uint64_t i = 0; i < iterations; ++i) {
        context.iteration = i;
        const std::uint64_t mask_a = rng() & rng();
        const std::uint64_t mask_b = rng() & rng();
        const tnum a{rng() & ~mask_a, mask_a};
        const tnum b{rng() & ~mask_b, mask_b};
        REQUIRE(a.well_formed());
        REQUIRE(b.well_formed());

        const tnum add = tnum_add(a, b);
        const tnum sub = tnum_sub(a, b);
        const tnum mul = tnum_mul(a, b);
        const tnum band = tnum_and(a, b);
        const tnum bor = tnum_or(a, b);
        const tnum bxor = tnum_xor(a, b);
        REQUIRE(add.well_formed());
        REQUIRE(sub.well_formed());
        REQUIRE(mul.well_formed());
        REQUIRE(band.well_formed());
        REQUIRE(bor.well_formed());
        REQUIRE(bxor.well_formed());

        for (unsigned int k = 0; k < 8; ++k) {
            const std::uint64_t x = a.value | (rng() & a.mask);
            const std::uint64_t y = b.value | (rng() & b.mask);
            REQUIRE(add.contains(x + y));
            REQUIRE(sub.contains(x - y));
            REQUIRE(mul.contains(x * y));
            REQUIRE(band.contains(x & y));
            REQUIRE(bor.contains(x | y));
            REQUIRE(bxor.contains(x ^ y));
        }

        const unsigned int shift =
            static_cast<unsigned int>(rng() % 64u);
        const std::uint64_t x = a.value | (rng() & a.mask);
        REQUIRE(tnum_lshift(a, shift).contains(x << shift));
        REQUIRE(tnum_rshift(a, shift).contains(x >> shift));
        REQUIRE(tnum_arshift(a, shift).contains(
            tnum_arshift_bits(x, shift)));

        const std::uint64_t lo = rng();
        const std::uint64_t hi = lo | (rng() & rng());
        const tnum range = tnum_range(lo, hi);
        REQUIRE(range.well_formed());
        REQUIRE(range.contains(lo));
        REQUIRE(range.contains(hi));
    }
}

void run_boundary_suite()
{
    context.phase = "cve-boundaries";
    const std::uint64_t values[] = {
        0,
        1,
        U64_MAX_VALUE,
        U64_MAX_VALUE - 1,
        std::uint64_t{1} << 63,
        (std::uint64_t{1} << 63) - 1,
        0xffffffffULL,
        0x80000000ULL,
        0x7fffffffULL,
    };
    const AluOp ops[] = {
        AluOp::Add, AluOp::Sub, AluOp::Mul,
        AluOp::And, AluOp::Or, AluOp::Xor,
    };
    const CompareOp cmps[] = {
        CompareOp::JGT, CompareOp::JGE, CompareOp::JLT,
        CompareOp::JLE, CompareOp::JSGT, CompareOp::JSGE,
        CompareOp::JSLT, CompareOp::JSLE, CompareOp::JEQ,
        CompareOp::JNE,
    };

    for (const std::uint64_t a : values) {
        for (const std::uint64_t b : values) {
            const std::vector<std::uint64_t> xs{a};
            const std::vector<std::uint64_t> ys{b};
            for (const bool is32 : {false, true}) {
                for (const AluOp op : ops) {
                    const RegState out = apply_alu(
                        RegState::constant(a), RegState::constant(b),
                        op, is32);
                    REQUIRE(out.valid);
                    REQUIRE(out.contains(
                        concrete_alu(a, b, op, is32)));
                }
                for (const CompareOp op : cmps) {
                    check_branch(RegState::constant(a),
                                 RegState::constant(b), xs, ys, op,
                                 is32);
                }
            }
        }
        for (unsigned int shift = 0; shift < 64; ++shift) {
            for (const AluOp op : {AluOp::Lsh, AluOp::Rsh,
                                   AluOp::Arsh}) {
                const RegState out = apply_alu(
                    RegState::constant(a), RegState::constant(shift),
                    op, false);
                REQUIRE(out.valid);
                REQUIRE(out.contains(
                    concrete_shift(a, shift, op, false)));
            }
        }
        for (unsigned int shift = 0; shift < 32; ++shift) {
            for (const AluOp op : {AluOp::Lsh, AluOp::Rsh,
                                   AluOp::Arsh}) {
                const RegState out = apply_alu(
                    RegState::constant(a), RegState::constant(shift),
                    op, true);
                REQUIRE(out.valid);
                REQUIRE(out.contains(
                    concrete_shift(a, shift, op, true)));
            }
        }
    }

    // Historical 32-bit subregister truncation shape: the high half must
    // not survive an ALU32 operation, even when the low half wraps.
    const RegState high =
        RegState::constant(0xffffffff80000000ULL);
    const RegState out = apply_alu(high, RegState::constant(0x80000000u),
                                   AluOp::Add, true);
    REQUIRE(out.is_const());
    REQUIRE(out.var_off.value == 0);
    REQUIRE(out.bounds.smin_value == 0);

    // A 32-bit conditional must not refine the 64-bit sign bit away.
    RegState wide;
    wide.var_off =
        tnum{0x8000000000000000ULL, 0x7fffffff00000001ULL};
    wide.bounds.u32_min_value = 0;
    wide.bounds.u32_max_value = 1;
    wide.sync();
    REQUIRE(wide.valid);
    const BranchPaths paths =
        branch_narrow(wide, RegState::constant(0),
                      CompareOp::JGT, true);
    REQUIRE(paths.true_possible);
    REQUIRE(paths.dst_true.bounds.smin_value < 0);
    REQUIRE(paths.dst_true.contains(0x8000000000000001ULL));
    REQUIRE(!paths.dst_true.contains(1));
}

} // namespace

int main(int argc, char** argv)
{
    std::uint64_t iterations = 30000;
    if (argc > 1) {
        const unsigned long long parsed =
            std::strtoull(argv[1], nullptr, 10);
        iterations = static_cast<std::uint64_t>(parsed);
    }
    if (iterations == 0)
        iterations = 1;

    std::uint64_t seed = 0x9e3779b97f4a7c15ULL;
    if (argc > 2) {
        const unsigned long long parsed_seed =
            std::strtoull(argv[2], nullptr, 0);
        seed = static_cast<std::uint64_t>(parsed_seed);
    }
    context.seed = seed;
    std::mt19937_64 rng(seed);

    run_algebra_fuzz(iterations, rng);
    run_state_preservation_fuzz(iterations / 2 + 1, rng);
    run_branch_fuzz(iterations / 3 + 1, rng);
    run_variable_shift_fuzz(iterations / 10 + 1, rng);
    run_tnum_fuzz(iterations / 5 + 1, rng);
    run_boundary_suite();

    std::printf(
        "soundness fuzz passed: %llu algebra states, %llu property checks, "
        "seed=0x%016llx\n",
        static_cast<unsigned long long>(iterations),
        static_cast<unsigned long long>(checks),
        static_cast<unsigned long long>(seed));
    return 0;
}
