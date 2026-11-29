#include "ebpf_verify.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

namespace {

using namespace ebpf;

int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,   \
                         #cond);                                            \
            ++failures;                                                     \
        }                                                                  \
    } while (false)

#define CHECK_TNUM(t)                                                      \
    do {                                                                   \
        const tnum check_tnum_value = (t);                                 \
        if (!check_tnum_value.well_formed()) {                              \
            std::fprintf(stderr, "FAIL %s:%d: bad tnum invariant\n",       \
                         __FILE__, __LINE__);                               \
            ++failures;                                                     \
        }                                                                  \
    } while (false)

std::uint64_t bits_set(std::uint64_t v)
{
    std::uint64_t count = 0;
    while (v != 0) {
        v &= v - 1;
        ++count;
    }
    return count;
}

std::vector<std::uint64_t> all_members(tnum t)
{
    std::vector<std::uint64_t> out;
    for (std::uint64_t x = t.mask;; x = (x - 1) & t.mask) {
        out.push_back(t.value | x);
        if (x == 0)
            break;
    }
    return out;
}

std::vector<std::uint64_t> sample_members(tnum t, std::mt19937_64& rng,
                                          std::size_t count)
{
    std::vector<std::uint64_t> out;
    out.push_back(t.value);
    for (std::size_t i = 0; i < count && t.mask != 0; ++i)
        out.push_back(t.value | (rng() & t.mask));
    return out;
}

void test_basic_tnum()
{
    const tnum zero = tnum::constant(0);
    const tnum unknown = tnum::unknown();
    CHECK(zero.is_const());
    CHECK(zero.contains(0));
    CHECK(!zero.contains(1));
    CHECK(unknown.is_unknown());
    CHECK(unknown.contains(0));
    CHECK(unknown.contains(U64_MAX_VALUE));

    CHECK_TNUM(tnum_add(tnum::constant(3), tnum::constant(5)));
    CHECK(tnum_add(tnum::constant(3), tnum::constant(5)) ==
          tnum::constant(8));
    CHECK(tnum_sub(tnum::constant(3), tnum::constant(5)) ==
          tnum::constant(static_cast<std::uint64_t>(-2)));
    CHECK(tnum_and(tnum::constant(0xf0), tnum::constant(0x3c)) ==
          tnum::constant(0x30));
    CHECK(tnum_or(tnum::constant(0xf0), tnum::constant(0x0c)) ==
          tnum::constant(0xfc));
    CHECK(tnum_xor(tnum::constant(0xf0), tnum::constant(0x3c)) ==
          tnum::constant(0xcc));

    const tnum carry_a = tnum::constant(0x7f);
    const tnum carry_b{0, 1};
    const tnum carry = tnum_add(carry_a, carry_b);
    CHECK_TNUM(carry);
    CHECK(carry.contains(0x7f));
    CHECK(carry.contains(0x80));

    const tnum mul_a{0, 1};
    const tnum mul = tnum_mul(mul_a, tnum::constant(3));
    CHECK_TNUM(mul);
    CHECK(mul.contains(0));
    CHECK(mul.contains(3));
}

void test_tnum_range()
{
    CHECK(tnum_range(0, 0) == tnum::constant(0));
    CHECK((tnum_range(0, 1) == tnum{0, 1}));
    CHECK((tnum_range(0, 2) == tnum{0, 3}));
    CHECK((tnum_range(0, 4) == tnum{0, 7}));
    CHECK((tnum_range(2, 3) == tnum{2, 1}));
    CHECK((tnum_range(4, 7) == tnum{4, 3}));
    CHECK((tnum_range(8, 16) == tnum{0, 31}));
    CHECK((tnum_range(0x1000, 0x1fff) == tnum{0x1000, 0xfff}));
    CHECK(tnum_range(3, 2).is_unknown());

    for (std::uint64_t a = 0; a < 64; ++a) {
        for (std::uint64_t b = a; b < 64; ++b) {
            const tnum r = tnum_range(a, b);
            CHECK_TNUM(r);
            for (std::uint64_t x = a; x <= b; ++x)
                CHECK(r.contains(x));
        }
    }

    const tnum high = tnum_range(0x12340000, 0x1234ffff);
    CHECK((high.value & ~high.mask) == 0x12340000);
    CHECK(high.mask == 0xffff);
}

void test_tnum_bitwise_members()
{
    const std::vector<tnum> values{
        tnum::constant(0),
        tnum::constant(0x55),
        tnum{0, 0x0f},
        tnum{0x10, 0x0f},
        tnum{0x80, 0x7f},
        tnum{0, 0xff},
    };

    for (const tnum a : values) {
        for (const tnum b : values) {
            const tnum results[] = {
                tnum_add(a, b), tnum_sub(a, b), tnum_mul(a, b),
                tnum_and(a, b), tnum_or(a, b), tnum_xor(a, b),
            };
            for (const tnum r : results)
                CHECK_TNUM(r);

            for (const std::uint64_t x : all_members(a)) {
                for (const std::uint64_t y : all_members(b)) {
                    CHECK(tnum_add(a, b).contains(x + y));
                    CHECK(tnum_sub(a, b).contains(x - y));
                    CHECK(tnum_mul(a, b).contains(x * y));
                    CHECK(tnum_and(a, b).contains(x & y));
                    CHECK(tnum_or(a, b).contains(x | y));
                    CHECK(tnum_xor(a, b).contains(x ^ y));
                }
            }
        }
    }
}

void test_tnum_shifts()
{
    const tnum one = tnum::constant(1);
    CHECK(tnum_lshift(one, 63).contains(std::uint64_t{1} << 63));
    CHECK(tnum_rshift(tnum::constant(std::uint64_t{1} << 63), 63) ==
          tnum::constant(1));
    CHECK_TNUM(tnum_lshift(tnum{0, 3}, 7));
    CHECK_TNUM(tnum_rshift(tnum{0, 3}, 7));
    CHECK_TNUM(tnum_arshift(tnum{0, 3}, 7));
    CHECK(tnum_arshift(tnum::constant(s64_as_u64(-8)), 1) ==
          tnum::constant(s64_as_u64(-4)));
    CHECK(tnum_arshift(tnum::constant(s64_as_u64(-1)), 63) ==
          tnum::constant(s64_as_u64(-1)));
    CHECK(tnum_lshift(one, 1, 32) == tnum::constant(2));
    CHECK(tnum_rshift(tnum::constant(0x80000000u), 31, 32) ==
          tnum::constant(1));
    CHECK(tnum_arshift(tnum::constant(s32_as_u32(-8)), 1, 32) ==
          tnum::constant(s32_as_u32(-4)));
}

void test_intersect_union()
{
    tnum out{};
    CHECK(!tnum_intersect(tnum::constant(1), tnum::constant(2), out));
    CHECK(tnum_intersect(tnum{0, 3}, tnum{1, 2}, out));
    CHECK((out == tnum{1, 2}));
    CHECK((tnum_intersect(tnum::constant(1), tnum::constant(0)) ==
           tnum::constant(1)));
    CHECK(!tnum_intersect(tnum::constant(1), tnum::constant(0), out));
    CHECK((tnum_union(tnum::constant(1), tnum::constant(2)) ==
           tnum{0, 3}));
    CHECK(tnum_is_subset(tnum::constant(2), tnum{0, 3}));
    CHECK(!tnum_is_subset(tnum{0, 3}, tnum::constant(2)));
}

void test_bounds_sync()
{
    RegState c = RegState::constant(0x123456789abcdef0ULL);
    CHECK(c.is_const());
    CHECK(c.contains(0x123456789abcdef0ULL));

    RegState positive;
    positive.bounds.umin_value = 0;
    positive.bounds.umax_value = 100;
    positive.sync();
    CHECK(positive.bounds.smin_value == 0);
    CHECK(positive.bounds.smax_value == 100);

    RegState negative;
    negative.bounds.umin_value = U64_MAX_VALUE - 15;
    negative.bounds.umax_value = U64_MAX_VALUE;
    negative.sync();
    CHECK(negative.bounds.smin_value == -16);
    CHECK(negative.bounds.smax_value == -1);

    RegState crossing;
    crossing.bounds.umin_value = 0;
    crossing.bounds.umax_value = 3;
    crossing.bounds.smin_value = -5;
    crossing.bounds.smax_value = 5;
    crossing.sync();
    CHECK(crossing.bounds.smin_value == 0);
    CHECK(crossing.bounds.smax_value == 3);

    RegState positive32;
    positive32.bounds.u32_min_value = 0;
    positive32.bounds.u32_max_value = 100;
    positive32.sync();
    CHECK(positive32.bounds.s32_min_value == 0);
    CHECK(positive32.bounds.s32_max_value == 100);

    RegState negative32;
    negative32.bounds.u32_min_value = U32_MAX_VALUE - 15;
    negative32.bounds.u32_max_value = U32_MAX_VALUE;
    negative32.sync();
    CHECK(negative32.bounds.s32_min_value == -16);
    CHECK(negative32.bounds.s32_max_value == -1);

    RegState low_range;
    low_range.bounds.umin_value = 0x12340000;
    low_range.bounds.umax_value = 0x1234ffff;
    low_range.sync();
    CHECK(low_range.var_off.value == 0x12340000);
    CHECK(low_range.var_off.mask == 0xffff);

    RegState t32;
    t32.var_off = tnum{0xffffffff00000000ULL, 0x00000000ffffffffULL};
    t32.bounds.u32_min_value = 0;
    t32.bounds.u32_max_value = 1;
    t32.sync();
    CHECK(t32.bounds.u32_max_value <= 1);
    CHECK((t32.bounds.umin_value >> 32) == 0xffffffffULL);

    RegState empty = RegState::unknown();
    empty.var_off = tnum{0, 1};
    empty.bounds.umin_value = 2;
    empty.bounds.umax_value = 2;
    empty.bounds.smin_value = 2;
    empty.bounds.smax_value = 2;
    empty.bounds.u32_min_value = 2;
    empty.bounds.u32_max_value = 2;
    empty.bounds.s32_min_value = 2;
    empty.bounds.s32_max_value = 2;
    empty.sync();
    CHECK(!empty.valid);
}

void test_alu_states()
{
    RegState a = RegState::constant(7);
    RegState b = RegState::constant(9);
    CHECK(apply_alu(a, b, AluOp::Add, false).is_const());
    CHECK(apply_alu(a, b, AluOp::Add, false).var_off.value == 16);
    CHECK(apply_alu(a, b, AluOp::Sub, false).var_off.value ==
          static_cast<std::uint64_t>(-2));
    CHECK(apply_alu(a, b, AluOp::Mul, false).var_off.value == 63);
    CHECK(apply_alu(a, b, AluOp::And, false).var_off.value == 1);
    CHECK(apply_alu(a, b, AluOp::Or, false).var_off.value == 15);
    CHECK(apply_alu(a, b, AluOp::Xor, false).var_off.value == 14);

    const RegState max = RegState::constant(U64_MAX_VALUE);
    const RegState one = RegState::constant(1);
    const RegState wrap = apply_alu(max, one, AluOp::Add, false);
    CHECK(wrap.is_const());
    CHECK(wrap.var_off.value == 0);

    const RegState high = RegState::constant(0xffffffff00000000ULL);
    const RegState add32 = apply_alu(high, one, AluOp::Add, true);
    CHECK(add32.is_const());
    CHECK(add32.var_off.value == 1);
    CHECK(add32.bounds.smin_value == 1);

    const RegState ff32 = RegState::constant(0xffffffffu);
    const RegState wrap32 = apply_alu(ff32, one, AluOp::Add, true);
    CHECK(wrap32.is_const());
    CHECK(wrap32.var_off.value == 0);

    const RegState mov32 = apply_alu(high, one, AluOp::Mov, true);
    CHECK(mov32.is_const());
    CHECK(mov32.var_off.value == 1);
    CHECK(mov32.bounds.umin_value == 1);
    CHECK(mov32.bounds.umax_value == 1);

    RegState shift_in = RegState::constant(1);
    CHECK(apply_alu(shift_in, RegState::constant(63), AluOp::Lsh,
                    false)
              .var_off.value == (std::uint64_t{1} << 63));
    CHECK(apply_alu(shift_in, RegState::constant(32), AluOp::Lsh,
                    false)
              .var_off.value == (std::uint64_t{1} << 32));
    CHECK(apply_alu(shift_in, RegState::constant(0), AluOp::Lsh,
                    true)
              .var_off.value == 1);

    RegState variable_shift;
    variable_shift.bounds.umin_value = 1;
    variable_shift.bounds.umax_value = 3;
    variable_shift.sync();
    const RegState shifted =
        apply_alu(RegState::constant(1), variable_shift, AluOp::Lsh,
                  false);
    CHECK(shifted.contains(2));
    CHECK(shifted.contains(4));
    CHECK(shifted.contains(8));
}

void test_branch_constants()
{
    const std::uint64_t samples[] = {
        0, 1, 5, 10, U64_MAX_VALUE, U64_MAX_VALUE - 1,
        std::uint64_t{1} << 63, (std::uint64_t{1} << 63) - 1,
    };
    const CompareOp ops[] = {
        CompareOp::JGT, CompareOp::JGE, CompareOp::JLT,
        CompareOp::JLE, CompareOp::JSGT, CompareOp::JSGE,
        CompareOp::JSLT, CompareOp::JSLE, CompareOp::JEQ,
        CompareOp::JNE,
    };

    for (const bool is32 : {false, true}) {
        for (const CompareOp op : ops) {
            for (const std::uint64_t x : samples) {
                for (const std::uint64_t y : samples) {
                    const bool taken = evaluate_compare(x, y, op, is32);
                    const BranchPaths paths =
                        branch_narrow(RegState::constant(x),
                                      RegState::constant(y), op, is32);
                    CHECK(paths.true_possible == taken);
                    CHECK(paths.false_possible == !taken);
                    if (taken)
                        CHECK(paths.dst_true.contains(x) &&
                              paths.src_true.contains(y));
                    else
                        CHECK(paths.dst_false.contains(x) &&
                              paths.src_false.contains(y));
                }
            }
        }
    }
}

void test_branch_ranges()
{
    RegState x;
    x.bounds.umin_value = 0;
    x.bounds.umax_value = 100;
    x.sync();
    const RegState c50 = RegState::constant(50);

    BranchPaths gt = branch_narrow(x, c50, CompareOp::JGT, false);
    CHECK(gt.true_possible);
    CHECK(gt.dst_true.bounds.umin_value >= 51);
    CHECK(gt.false_possible);
    CHECK(gt.dst_false.bounds.umax_value <= 50);

    BranchPaths eq = branch_narrow(x, c50, CompareOp::JEQ, false);
    CHECK(eq.true_possible);
    CHECK(eq.dst_true.is_const());
    CHECK(eq.dst_true.var_off.value == 50);
    CHECK(eq.false_possible);
    CHECK(eq.dst_false.var_off.contains(50));

    const RegState neg = RegState::constant(s64_as_u64(-5));
    const RegState zero = RegState::constant(0);
    BranchPaths sge =
        branch_narrow(neg, zero, CompareOp::JSGE, false);
    CHECK(!sge.true_possible);
    CHECK(sge.false_possible);

    const RegState max = RegState::constant(
        std::numeric_limits<std::uint64_t>::max());
    BranchPaths lt =
        branch_narrow(max, max, CompareOp::JLT, false);
    CHECK(!lt.true_possible);
    CHECK(lt.false_possible);

    const RegState one = RegState::constant(1);
    BranchPaths jgt = branch_narrow(one, one, CompareOp::JGT, false);
    CHECK(!jgt.true_possible);
    CHECK(jgt.false_possible);

    RegState ten_to_twenty;
    ten_to_twenty.bounds.umin_value = 10;
    ten_to_twenty.bounds.umax_value = 20;
    ten_to_twenty.sync();
    const RegState five = RegState::constant(5);
    const BranchPaths always_gt =
        branch_narrow(ten_to_twenty, five, CompareOp::JGT, false);
    CHECK(always_gt.true_possible);
    CHECK(!always_gt.false_possible);
    const BranchPaths always_le =
        branch_narrow(ten_to_twenty, five, CompareOp::JLE, false);
    CHECK(!always_le.true_possible);
    CHECK(always_le.false_possible);
    const BranchPaths never_eq =
        branch_narrow(ten_to_twenty, five, CompareOp::JEQ, false);
    CHECK(!never_eq.true_possible);
    CHECK(never_eq.false_possible);

    RegState true_clone = x;
    RegState false_clone = x;
    reg_set_min_max(true_clone, false_clone, 50, 50, CompareOp::JGT,
                    false);
    CHECK(true_clone.bounds.umin_value >= 51);
    CHECK(false_clone.bounds.umax_value <= 50);
}

void test_branch_32bit_does_not_poison_64bit()
{
    // The low 32 bits are 0 and the high 32 bits are unknown.  A JMP32
    // comparison must not turn this into a non-negative 64-bit value.
    RegState x;
    x.var_off =
        tnum{0x8000000000000000ULL, 0x7fffffff00000001ULL};
    x.bounds.u32_min_value = 0;
    x.bounds.u32_max_value = 1;
    x.sync();

    const BranchPaths paths =
        branch_narrow(x, RegState::constant(0), CompareOp::JGT, true);
    CHECK(paths.true_possible);
    CHECK(paths.dst_true.bounds.smin_value < 0);
    CHECK(paths.dst_true.contains(0x8000000000000001ULL));
    CHECK(!paths.dst_true.contains(1));

    const std::uint64_t high_a = 0xffffffff00000005ULL;
    const std::uint64_t low_b = 0x0000000000000005ULL;
    const BranchPaths eq32 = branch_narrow(
        RegState::constant(high_a), RegState::constant(low_b),
        CompareOp::JEQ, true);
    CHECK(eq32.true_possible);
    CHECK(eq32.dst_true.contains(high_a));
    CHECK(eq32.src_true.contains(low_b));
    CHECK(!eq32.false_possible);

    const BranchPaths eq64 = branch_narrow(
        RegState::constant(high_a), RegState::constant(low_b),
        CompareOp::JEQ, false);
    CHECK(!eq64.true_possible);
    CHECK(eq64.false_possible);
}

void test_same_register_branch()
{
    const RegState x = RegState::unknown();
    BranchPaths lt =
        branch_narrow(x, x, CompareOp::JLT, false, true);
    CHECK(!lt.true_possible);
    CHECK(lt.false_possible);
    BranchPaths ge =
        branch_narrow(x, x, CompareOp::JGE, false, true);
    CHECK(ge.true_possible);
    CHECK(!ge.false_possible);
    BranchPaths eq =
        branch_narrow(x, x, CompareOp::JEQ, false, true);
    CHECK(eq.true_possible);
    CHECK(!eq.false_possible);
    BranchPaths ne =
        branch_narrow(x, x, CompareOp::JNE, false, true);
    CHECK(!ne.true_possible);
    CHECK(ne.false_possible);
}

void test_machine()
{
    std::vector<MiniInsn> program;
    program.push_back(mini_alu_imm(1, AluOp::Mov, 5));
    program.push_back(
        mini_jmp_imm(1, CompareOp::JGT, 10, 1, false));
    program.push_back(mini_alu_imm(2, AluOp::Mov, 7));
    program.push_back(mini_exit());
    const AnalysisResult result = analyze_program(program);
    CHECK(result.dead_true_edges == 1);
    CHECK(result.reachable_exits >= 1);
    bool saw_seven = false;
    for (const RegFile& file : result.exit_states) {
        if (file[2].is_const() && file[2].var_off.value == 7)
            saw_seven = true;
    }
    CHECK(saw_seven);
}

void test_cve_boundaries()
{
    // ALU32 must discard every high bit, including a carry out of bit 31.
    const RegState high = RegState::constant(0xffffffff80000000ULL);
    const RegState r = apply_alu(high, RegState::constant(0x80000000u),
                                 AluOp::Add, true);
    CHECK(r.is_const());
    CHECK(r.var_off.value == 0);
    CHECK(r.bounds.smin_value == 0);

    // Bitwise ALU32 with unknown high bits must still produce a
    // zero-extended value.
    RegState unknown_low;
    unknown_low.var_off = tnum{0, 0xffffffff000000ffULL};
    unknown_low.bounds.u32_min_value = 0;
    unknown_low.bounds.u32_max_value = 0xff;
    unknown_low.sync();
    const RegState anded =
        apply_alu(unknown_low, RegState::constant(0xf0), AluOp::And,
                  true);
    CHECK(anded.valid);
    CHECK(anded.bounds.umax_value <= 0xf0);
    CHECK(anded.bounds.smax_value <= 0xf0);
    CHECK(anded.contains(0));
    CHECK(anded.contains(0xf0));

    RegState low_bit;
    low_bit.var_off = tnum{0, 1};
    low_bit.bounds.u32_min_value = 0;
    low_bit.bounds.u32_max_value = 1;
    low_bit.sync();
    const RegState ored =
        apply_alu(low_bit, RegState::constant(0x80000000u),
                  AluOp::Or, true);
    CHECK(ored.valid);
    CHECK(ored.contains(0x80000000ULL));
    CHECK(ored.contains(0x80000001ULL));
    CHECK(ored.bounds.umax_value <= 0x80000001ULL);
    CHECK(ored.bounds.smax_value <= 0x80000001LL);

    // Signed 32-bit shift must use bit 31 as the sign, not bit 63.
    const RegState neg32 =
        RegState::constant(s32_as_u32(-8)); // 0xfffffff8
    const RegState arsh =
        apply_alu(neg32, RegState::constant(1), AluOp::Arsh, true);
    CHECK(arsh.is_const());
    CHECK(arsh.var_off.value == s32_as_u32(-4));
    CHECK(arsh.bounds.smax_value == 4294967292LL);
}

void test_random_tnum_members()
{
    std::mt19937_64 rng(0x123456789abcdef0ULL);
    for (unsigned int i = 0; i < 5000; ++i) {
        std::uint64_t mask_a = rng() & rng();
        std::uint64_t mask_b = rng() & rng();
        if (bits_set(mask_a) > 10)
            mask_a &= 0x3ff;
        if (bits_set(mask_b) > 10)
            mask_b &= 0x3ff;
        const tnum a{rng() & ~mask_a, mask_a};
        const tnum b{rng() & ~mask_b, mask_b};
        const tnum aa = a;
        const tnum bb = b;
        CHECK_TNUM(tnum_add(aa, bb));
        CHECK_TNUM(tnum_sub(aa, bb));
        CHECK_TNUM(tnum_mul(aa, bb));
        CHECK_TNUM(tnum_and(aa, bb));
        CHECK_TNUM(tnum_or(aa, bb));
        CHECK_TNUM(tnum_xor(aa, bb));

        const tnum ops[] = {
            tnum_add(aa, bb), tnum_sub(aa, bb), tnum_mul(aa, bb),
            tnum_and(aa, bb), tnum_or(aa, bb), tnum_xor(aa, bb),
        };
        for (const std::uint64_t x : sample_members(aa, rng, 8)) {
            for (const std::uint64_t y : sample_members(bb, rng, 8)) {
                CHECK(ops[0].contains(x + y));
                CHECK(ops[1].contains(x - y));
                CHECK(ops[2].contains(x * y));
                CHECK(ops[3].contains(x & y));
                CHECK(ops[4].contains(x | y));
                CHECK(ops[5].contains(x ^ y));
            }
        }
    }
}

} // namespace

int main()
{
    test_basic_tnum();
    test_tnum_range();
    test_tnum_bitwise_members();
    test_tnum_shifts();
    test_intersect_union();
    test_bounds_sync();
    test_alu_states();
    test_branch_constants();
    test_branch_ranges();
    test_branch_32bit_does_not_poison_64bit();
    test_same_register_branch();
    test_machine();
    test_cve_boundaries();
    test_random_tnum_members();

    if (failures != 0) {
        std::fprintf(stderr, "%d unit test failure(s)\n", failures);
        return 1;
    }
    std::printf("tnum/bounds/branch unit tests passed\n");
    return 0;
}
