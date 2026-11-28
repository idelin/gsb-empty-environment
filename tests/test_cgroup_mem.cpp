// Acceptance and property tests for cgmem/cgroup_mem.hpp.
//
// Build:  g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude ...
// The suite is dependency-free (no test framework required).

#include "cgmem/cgroup_mem.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;
const char* g_current_test = "";

void report_failure(const char* file, int line, const std::string& message)
{
    ++g_failures;
    std::cerr << "FAIL [" << g_current_test << "] " << file << ":" << line
              << ": " << message << "\n";
}

template <typename A, typename B>
void check_eq(const A& actual, const B& expected, const char* actual_expr,
              const char* expected_expr, const char* file, int line)
{
    ++g_checks;
    if (!(actual == expected)) {
        std::ostringstream os;
        os << actual_expr << " == " << expected_expr << " (actual "
           << actual << ", expected " << expected << ")";
        report_failure(file, line, os.str());
    }
}

void check_true(bool condition, const char* expr, const char* file, int line)
{
    ++g_checks;
    if (!condition) {
        report_failure(file, line, std::string("CHECK(") + expr + ")");
    }
}

#define CHECK_EQ(actual, expected) \
    check_eq((actual), (expected), #actual, #expected, __FILE__, __LINE__)
#define CHECK_TRUE(expr) check_true((expr), #expr, __FILE__, __LINE__)

using cgmem::Config;
using cgmem::Id;
using cgmem::MemoryTree;
using cgmem::Pages;
using cgmem::Protection;
using cgmem::ReclaimPhase;
using cgmem::kNoId;
using cgmem::kUnlimited;

constexpr Pages KiB = 1024;
constexpr Pages MiB = 1024 * KiB;
constexpr Pages GiB = 1024 * MiB;

Protection prot_of(const MemoryTree& tree, Id id)
{
    return tree.protection(id);
}

void expect_prot(const MemoryTree& tree, Id id, Pages emin, Pages elow)
{
    const Protection p = prot_of(tree, id);
    CHECK_EQ(p.emin, emin);
    CHECK_EQ(p.elow, elow);
}

// ---------------------------------------------------------------------------
// 1. Tree maintenance and u64 accounting
// ---------------------------------------------------------------------------

void test_tree_basics()
{
    MemoryTree tree;
    CHECK_TRUE(tree.empty());
    CHECK_TRUE(tree.validate());

    const Id root = tree.create_root();
    CHECK_TRUE(root != kNoId);
    CHECK_EQ(tree.root(), root);
    CHECK_EQ(tree.create_root(), kNoId);

    const Id a = tree.add_child(root, Config{}, 100);
    const Id b = tree.add_child(root, Config{}, 250);
    const Id a1 = tree.add_child(a, Config{}, 400);
    CHECK_EQ(tree.size(), static_cast<std::size_t>(4));
    CHECK_EQ(tree.current(root), static_cast<Pages>(750));
    CHECK_EQ(tree.current(a), static_cast<Pages>(500));
    CHECK_EQ(tree.current(a1), static_cast<Pages>(400));
    CHECK_EQ(tree.self_current(a), static_cast<Pages>(100));
    CHECK_EQ(tree.depth(a1), static_cast<std::uint32_t>(2));
    CHECK_EQ(tree.parent(a1), a);
    CHECK_EQ(tree.child_count(root), static_cast<std::size_t>(2));
    CHECK_EQ(tree.child(root, 0), a);
    CHECK_EQ(tree.child(root, 1), b);
    CHECK_EQ(tree.child(root, 2), kNoId);
    CHECK_TRUE(tree.validate());

    CHECK_TRUE(tree.charge(a1, 50));
    CHECK_EQ(tree.current(a1), static_cast<Pages>(450));
    CHECK_EQ(tree.current(root), static_cast<Pages>(800));
    CHECK_TRUE(tree.uncharge(b, 50));
    CHECK_EQ(tree.current(root), static_cast<Pages>(750));
    CHECK_TRUE(!tree.uncharge(b, 1000000));
    CHECK_TRUE(!tree.charge(a1, kUnlimited));
    CHECK_TRUE(tree.validate());

    // Invalid ids are rejected without corrupting the tree.
    CHECK_TRUE(!tree.set_current(0, 1));
    CHECK_TRUE(!tree.set_current(123456789, 1));
    CHECK_TRUE(!tree.add_child(987654321));
    CHECK_TRUE(!tree.remove_subtree(0));
    CHECK_TRUE(tree.validate());

    CHECK_TRUE(tree.remove_subtree(a));
    CHECK_EQ(tree.size(), static_cast<std::size_t>(2));
    CHECK_EQ(tree.current(root), static_cast<Pages>(200));
    CHECK_EQ(tree.child_count(root), static_cast<std::size_t>(1));
    CHECK_TRUE(tree.info(a1).id == kNoId);
    CHECK_TRUE(tree.validate());
}

// ---------------------------------------------------------------------------
// 2. First level below the root uses the declared settings verbatim
// ---------------------------------------------------------------------------

void test_first_level_raw_settings()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 500;
    a_cfg.low = 100;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config b_cfg;
    b_cfg.min = 0;
    b_cfg.low = 700;
    const Id b = tree.add_child(root, b_cfg, 0);

    // Root protection is always zero.
    tree.set_min(root, 999);
    tree.set_low(root, 999);
    tree.compute_effective_protection();
    expect_prot(tree, root, 0, 0);
    // Declared values win, but elow is clamped up to emin.
    expect_prot(tree, a, 500, 500);
    expect_prot(tree, b, 0, 700);
}

// ---------------------------------------------------------------------------
// 3. Top-down requirement (default, non-recursive mode)
// ---------------------------------------------------------------------------

void test_top_down_requirement()
{
    {
        MemoryTree tree;
        const Id root = tree.create_root();
        const Id a = tree.add_child(root, Config{}, 0);  // min == 0
        Config b_cfg;
        b_cfg.min = 1000;
        const Id b = tree.add_child(a, b_cfg, 800);
        tree.compute_effective_protection();
        expect_prot(tree, a, 0, 0);
        // No ancestor chain protection: child min has no effect.
        expect_prot(tree, b, 0, 0);
    }
    {
        MemoryTree tree;
        const Id root = tree.create_root();
        Config a_cfg;
        a_cfg.min = 800;
        const Id a = tree.add_child(root, a_cfg, 0);
        Config b_cfg;
        b_cfg.min = 1000;
        const Id b = tree.add_child(a, b_cfg, 800);
        tree.compute_effective_protection();
        expect_prot(tree, a, 800, 800);
        // Parent affords 800, child uses 800: fully protected.
        expect_prot(tree, b, 800, 800);
    }
    {
        MemoryTree tree;
        const Id root = tree.create_root();
        Config a_cfg;
        a_cfg.min = 400;
        const Id a = tree.add_child(root, a_cfg, 0);
        Config b_cfg;
        b_cfg.min = 1000;
        const Id b = tree.add_child(a, b_cfg, 800);
        tree.compute_effective_protection();
        // Capped by the parent's effective protection.
        expect_prot(tree, b, 400, 400);
    }
}

// ---------------------------------------------------------------------------
// 4. memory_recursiveprot: ancestor protection flows to unconfigured children
// ---------------------------------------------------------------------------

void test_recursive_prot_switch()
{
    MemoryTree tree(false);
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 800;
    a_cfg.low = 800;
    const Id a = tree.add_child(root, a_cfg, 0);
    const Id b = tree.add_child(a, Config{}, 500);
    const Id c = tree.add_child(a, Config{}, 300);

    tree.compute_effective_protection();
    expect_prot(tree, a, 800, 800);
    expect_prot(tree, b, 0, 0);
    expect_prot(tree, c, 0, 0);

    tree.set_mount_recursive_prot(true);
    tree.compute_effective_protection();
    // Floating protection is distributed over unprotected usage.
    expect_prot(tree, b, 500, 500);
    expect_prot(tree, c, 300, 300);

    tree.set_mount_recursive_prot(false);
    tree.compute_effective_protection();
    expect_prot(tree, b, 0, 0);
    expect_prot(tree, c, 0, 0);

    // Per-subtree override, independent of the mount flag.
    CHECK_TRUE(tree.set_recursive_prot(a, true));
    tree.compute_effective_protection();
    expect_prot(tree, b, 500, 500);
    CHECK_TRUE(tree.clear_recursive_prot(a));
    tree.compute_effective_protection();
    expect_prot(tree, b, 0, 0);

    // Override only affects the configured subtree.
    const Id other = tree.add_child(root, a_cfg, 0);
    const Id other_child = tree.add_child(other, Config{}, 400);
    tree.set_mount_recursive_prot(true);
    CHECK_TRUE(tree.set_recursive_prot(a, false));
    tree.compute_effective_protection();
    expect_prot(tree, b, 0, 0);
    // "other"'s declared min (800) exceeds its actual usage (400); the
    // floating budget is therefore larger than the unprotected usage and the
    // kernel formula may report protection above usage.  Such a cgroup is
    // simply fully protected.
    expect_prot(tree, other_child, 800, 800);
}

// ---------------------------------------------------------------------------
// 5. Overcommit scaling by actual protected usage
// ---------------------------------------------------------------------------

void test_overcommit_scaling()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 1000;
    a_cfg.low = 1000;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config one;
    one.min = 1000;
    one.low = 1000;
    const Id a1 = tree.add_child(a, one, 700);
    const Id a2 = tree.add_child(a, one, 700);
    tree.compute_effective_protection();
    // 700 + 700 > 1000, proportional to min(usage, setting).
    expect_prot(tree, a1, 500, 500);
    expect_prot(tree, a2, 500, 500);

    const Id a3 = tree.add_child(a, one, 0);
    tree.set_current(a3, 300);
    tree.compute_effective_protection();
    // siblings = 700 + 700 + 300 = 1700.
    expect_prot(tree, a1, 700 * 1000 / 1700, 700 * 1000 / 1700);
    expect_prot(tree, a2, 700 * 1000 / 1700, 700 * 1000 / 1700);
    expect_prot(tree, a3, 300 * 1000 / 1700, 300 * 1000 / 1700);

    // A sibling with usage below its configured minimum only contributes its
    // actual usage to the denominator.
    tree.set_current(a3, 100);
    tree.compute_effective_protection();
    expect_prot(tree, a1, 700 * 1000 / 1500, 700 * 1000 / 1500);
    expect_prot(tree, a3, 100 * 1000 / 1500, 100 * 1000 / 1500);
}

void test_unused_protection_redistribution()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 1000;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config leaf;
    leaf.min = 1000;
    const Id greedy = tree.add_child(a, leaf, 900);
    const Id idle = tree.add_child(a, leaf, 100);
    tree.compute_effective_protection();
    // Static splitting would give 500/500.  Work-conserving accounting lets
    // the idle sibling contribute only its 100 pages of usage, so the greedy
    // sibling keeps its full 900 pages of protection.
    expect_prot(tree, greedy, 900, 900);
    expect_prot(tree, idle, 100, 100);

    // Add a third claimant: now the parent budget is genuinely overcommitted.
    const Id third = tree.add_child(a, leaf, 1000);
    tree.compute_effective_protection();
    expect_prot(tree, greedy, 900 * 1000 / 2000, 900 * 1000 / 2000);
    expect_prot(tree, idle, 100 * 1000 / 2000, 100 * 1000 / 2000);
    expect_prot(tree, third, 1000 * 1000 / 2000, 1000 * 1000 / 2000);
}

void test_overcommit_128bit()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 1ULL << 40;
    a_cfg.low = 1ULL << 40;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config leaf;
    leaf.min = 1ULL << 40;
    leaf.low = 1ULL << 40;
    const Id a1 = tree.add_child(a, leaf, 1ULL << 40);
    const Id a2 = tree.add_child(a, leaf, 1ULL << 40);
    tree.compute_effective_protection();
    // (2^40 * 2^40) / 2^41 == 2^39; a 64-bit product would overflow.
    expect_prot(tree, a1, 1ULL << 39, 1ULL << 39);
    expect_prot(tree, a2, 1ULL << 39, 1ULL << 39);
}

// ---------------------------------------------------------------------------
// 6. elow >= emin and the floating recursive distribution
// ---------------------------------------------------------------------------

void test_elow_at_least_emin()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 600;
    a_cfg.low = 900;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config b_cfg;
    b_cfg.min = 700;
    b_cfg.low = 500;
    const Id b = tree.add_child(a, b_cfg, 800);
    tree.compute_effective_protection();
    // Parent emin=600, elow=900.  b's emin is scaled to 600 and its computed
    // low (500) must not undercut it.
    expect_prot(tree, a, 600, 900);
    expect_prot(tree, b, 600, 600);

    tree.set_min(b, 100);
    tree.set_low(b, 800);
    tree.compute_effective_protection();
    expect_prot(tree, b, 100, 800);
}

void test_recursive_floating_distribution()
{
    MemoryTree tree(true);
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 1000;
    a_cfg.low = 1000;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config b_cfg;
    b_cfg.min = 100;
    const Id b = tree.add_child(a, b_cfg, 600);
    const Id c = tree.add_child(a, Config{}, 400);

    tree.compute_effective_protection();
    // b keeps its 100 declared pages plus a 500/900 share of the 900 floating
    // pages; c receives the rest of the floating budget.
    expect_prot(tree, b, 100 + 900 * 500 / 900, 100 + 900 * 500 / 900);
    expect_prot(tree, c, 900 * 400 / 900, 900 * 400 / 900);

    // Undercommitted parent: floating budget is 400, distributed over the
    // 900 unprotected pages among the children.
    tree.set_min(a, 500);
    tree.set_low(a, 500);
    tree.compute_effective_protection();
    expect_prot(tree, b, 100 + 400 * 500 / 900, 100 + 400 * 500 / 900);
    // emin distributes the floating budget over "usage - protected" (with
    // siblings_min removed from the denominator); elow uses siblings_low.
    expect_prot(tree, c, 400 * 400 / 900, 400 * 500 / 1000);

    // Without recursive protection the unconfigured child gets nothing.
    tree.set_mount_recursive_prot(false);
    tree.compute_effective_protection();
    expect_prot(tree, b, 100, 100);
    expect_prot(tree, c, 0, 0);
}

void test_recursive_through_unconfigured_levels()
{
    MemoryTree tree(false);
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 900;
    a_cfg.low = 900;
    const Id a = tree.add_child(root, a_cfg, 0);
    // Two unconfigured intermediate levels.
    const Id b = tree.add_child(a, Config{}, 0);
    const Id c = tree.add_child(b, Config{}, 0);
    const Id leaf1 = tree.add_child(c, Config{}, 600);
    const Id leaf2 = tree.add_child(c, Config{}, 300);

    tree.compute_effective_protection();
    // Default mode: every unconfigured level breaks the chain.
    expect_prot(tree, b, 0, 0);
    expect_prot(tree, c, 0, 0);
    expect_prot(tree, leaf1, 0, 0);
    expect_prot(tree, leaf2, 0, 0);

    tree.set_mount_recursive_prot(true);
    tree.compute_effective_protection();
    // a's 900-page protection flows through b and c to the leaves.
    expect_prot(tree, b, 900, 900);
    expect_prot(tree, c, 900, 900);
    expect_prot(tree, leaf1, 600, 600);
    expect_prot(tree, leaf2, 300, 300);
}

// ---------------------------------------------------------------------------
// 7. Two-phase reclaim
// ---------------------------------------------------------------------------

struct ReclaimFixture {
    MemoryTree tree;
    Id root;
    Id a;
    Id a1;
    Id a2;
    Id b;
    Id b1;

    ReclaimFixture()
    {
        root = tree.create_root();
        Config a_cfg;
        a_cfg.min = 400;
        a_cfg.low = 500;
        a = tree.add_child(root, a_cfg, 0);
        Config a1_cfg;
        a1_cfg.min = 100;
        a1_cfg.low = 200;
        a1 = tree.add_child(a, a1_cfg, 400);
        Config a2_cfg;
        a2_cfg.min = 150;
        a2_cfg.low = 300;
        a2 = tree.add_child(a, a2_cfg, 600);
        b = tree.add_child(root, Config{}, 0);
        b1 = tree.add_child(b, Config{}, 1000);
        tree.compute_effective_protection();
    }
};

void test_two_phase_reclaim()
{
    ReclaimFixture f;
    expect_prot(f.tree, f.a1, 100, 200);
    expect_prot(f.tree, f.a2, 150, 300);
    expect_prot(f.tree, f.b1, 0, 0);

    // Phase 1 alone can satisfy 1000 pages by scanning only above elow.
    auto plan = f.tree.plan_reclaim(f.root, 1000);
    CHECK_EQ(plan.reclaimed_total, static_cast<Pages>(1000));
    CHECK_EQ(plan.phase1_reclaimed, static_cast<Pages>(1000));
    CHECK_EQ(plan.phase2_reclaimed, static_cast<Pages>(0));
    CHECK_EQ(plan.unmet, static_cast<Pages>(0));
    CHECK_TRUE(!plan.oom_required);
    CHECK_EQ(plan.reclaimed_by(f.a1), static_cast<Pages>(133));
    CHECK_EQ(plan.reclaimed_by(f.a2), static_cast<Pages>(200));
    CHECK_EQ(plan.reclaimed_by(f.b1), static_cast<Pages>(667));

    // 1500 exactly exhausts every page above elow.
    auto plan_full = f.tree.plan_reclaim(f.root, 1500);
    CHECK_EQ(plan_full.phase1_reclaimed, static_cast<Pages>(1500));
    CHECK_EQ(plan_full.phase2_reclaimed, static_cast<Pages>(0));
    CHECK_EQ(plan_full.unmet, static_cast<Pages>(0));

    // 1600 needs phase 2: elow is relaxed, emin is still respected.
    auto plan2 = f.tree.plan_reclaim(f.root, 1600);
    CHECK_EQ(plan2.phase1_reclaimed, static_cast<Pages>(1500));
    CHECK_EQ(plan2.phase2_reclaimed, static_cast<Pages>(100));
    CHECK_EQ(plan2.reclaimed_total, static_cast<Pages>(1600));
    CHECK_EQ(plan2.unmet, static_cast<Pages>(0));
    CHECK_EQ(plan2.reclaimed_by(f.a1), static_cast<Pages>(240));
    CHECK_EQ(plan2.reclaimed_by(f.a2), static_cast<Pages>(360));
    CHECK_EQ(plan2.reclaimed_by(f.b1), static_cast<Pages>(1000));
    CHECK_TRUE(f.tree.current(f.a1) - plan2.reclaimed_by(f.a1) >=
               f.tree.protection(f.a1).emin);
    CHECK_TRUE(f.tree.current(f.a2) - plan2.reclaimed_by(f.a2) >=
               f.tree.protection(f.a2).emin);
    CHECK_TRUE(f.tree.current(f.a) - plan2.reclaimed_by(f.a1) -
                   plan2.reclaimed_by(f.a2) ==
               f.tree.protection(f.a).emin);

    const auto in_subtree = [&f](Id ancestor, Id node) {
        for (Id a = node; a != kNoId; a = f.tree.parent(a)) {
            if (a == ancestor) {
                return true;
            }
        }
        return false;
    };
    // Applying only phase 1 must never breach elow, even when the overall
    // plan needed phase 2.
    for (const Id id : f.tree.subtree_nodes(f.root)) {
        Pages phase1 = 0;
        for (const auto& alloc : plan2.allocations) {
            if (alloc.phase == ReclaimPhase::Low &&
                in_subtree(id, alloc.node)) {
                phase1 += alloc.self_pages;
            }
        }
        const Pages before = f.tree.current(id);
        const Pages elow = f.tree.protection(id).elow;
        CHECK_TRUE(before - phase1 >= std::min(before, elow));
    }
    // The full plan (phase 1 + phase 2) never breaches emin.
    for (const Id id : f.tree.subtree_nodes(f.root)) {
        Pages all = 0;
        for (const auto& alloc : plan2.allocations) {
            if (in_subtree(id, alloc.node)) {
                all += alloc.self_pages;
            }
        }
        const Pages before = f.tree.current(id);
        const Pages emin = f.tree.protection(id).emin;
        CHECK_TRUE(before - all >= std::min(before, emin));
    }

    // 1800 cannot be met without breaching emin.
    auto plan3 = f.tree.plan_reclaim(f.root, 1800);
    CHECK_EQ(plan3.reclaimed_total, static_cast<Pages>(1600));
    CHECK_EQ(plan3.unmet, static_cast<Pages>(200));
    CHECK_TRUE(plan3.oom_required);
    CHECK_TRUE(plan3.oom_satisfiable);
    CHECK_EQ(plan3.oom_victim, f.b1);
    CHECK_TRUE(plan3.oom_candidates.front().killable >= plan3.unmet);

    // Applying the plan updates usage exactly and keeps the tree valid.
    const Pages a1_before = f.tree.current(f.a1);
    const Pages a2_before = f.tree.current(f.a2);
    const auto generation_before = f.tree.generation();
    auto probe = f.tree.plan_reclaim(f.root, 1600);
    CHECK_EQ(f.tree.generation(), generation_before);
    CHECK_EQ(f.tree.current(f.root), static_cast<Pages>(2000));
    CHECK_EQ(probe.reclaimed_total, plan2.reclaimed_total);
    CHECK_TRUE(f.tree.apply(plan2));
    CHECK_EQ(f.tree.current(f.a1),
             a1_before - plan2.reclaimed_by(f.a1));
    CHECK_EQ(f.tree.current(f.a2),
             a2_before - plan2.reclaimed_by(f.a2));
    CHECK_EQ(f.tree.current(f.b1), static_cast<Pages>(0));
    CHECK_TRUE(f.tree.validate());
}

void test_reclaim_phase_boundaries()
{
    {
        MemoryTree tree;
        const Id root = tree.create_root();
        Config a_cfg;
        a_cfg.low = 1000;
        const Id a = tree.add_child(root, a_cfg, 100);
        const Id a1 = tree.add_child(a, Config{}, 100);
        tree.compute_effective_protection();
        // The whole subtree sits inside elow: phase 1 takes nothing.
        auto plan = tree.plan_reclaim(root, 100);
        CHECK_EQ(plan.phase1_reclaimed, static_cast<Pages>(0));
        CHECK_EQ(plan.phase2_reclaimed, static_cast<Pages>(100));
        CHECK_EQ(plan.unmet, static_cast<Pages>(0));
        CHECK_TRUE(!plan.allocations.empty());
        for (const auto& alloc : plan.allocations) {
            CHECK_TRUE(alloc.phase == ReclaimPhase::Min);
        }
        CHECK_EQ(plan.reclaimed_by(a) + plan.reclaimed_by(a1),
                 static_cast<Pages>(100));
    }
    {
        // A low-protected sibling is skipped in phase 1 but not in phase 2.
        MemoryTree tree;
        const Id root = tree.create_root();
        Config a_cfg;
        a_cfg.min = 200;
        a_cfg.low = 500;
        const Id a = tree.add_child(root, a_cfg, 0);
        Config protected_cfg;
        protected_cfg.low = 800;
        const Id protected_child = tree.add_child(a, protected_cfg, 400);
        const Id unprotected = tree.add_child(a, Config{}, 600);
        tree.compute_effective_protection();
        expect_prot(tree, protected_child, 0, 400);
        expect_prot(tree, unprotected, 0, 0);

        auto plan = tree.plan_reclaim(root, 500);
        CHECK_EQ(plan.phase1_reclaimed, static_cast<Pages>(500));
        CHECK_EQ(plan.reclaimed_by(protected_child), static_cast<Pages>(0));
        CHECK_EQ(plan.reclaimed_by(unprotected), static_cast<Pages>(500));

        auto plan2 = tree.plan_reclaim(root, 600);
        CHECK_EQ(plan2.phase1_reclaimed, static_cast<Pages>(500));
        CHECK_EQ(plan2.phase2_reclaimed, static_cast<Pages>(100));
        CHECK_EQ(plan2.reclaimed_by(protected_child),
                 static_cast<Pages>(80));
        CHECK_EQ(plan2.reclaimed_by(unprotected), static_cast<Pages>(520));
    }
}

void test_reclaim_exact_remainders()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    const Id a = tree.add_child(root, Config{}, 1);
    const Id b = tree.add_child(root, Config{}, 1);
    const Id c = tree.add_child(root, Config{}, 1);
    tree.compute_effective_protection();

    auto one = tree.plan_reclaim(root, 1);
    CHECK_EQ(one.reclaimed_total, static_cast<Pages>(1));
    CHECK_EQ(one.reclaimed_by(a), static_cast<Pages>(1));
    CHECK_EQ(one.reclaimed_by(b), static_cast<Pages>(0));
    CHECK_EQ(one.reclaimed_by(c), static_cast<Pages>(0));

    auto two = tree.plan_reclaim(root, 2);
    CHECK_EQ(two.reclaimed_total, static_cast<Pages>(2));
    CHECK_EQ(two.reclaimed_by(a), static_cast<Pages>(1));
    CHECK_EQ(two.reclaimed_by(b), static_cast<Pages>(1));
    CHECK_EQ(two.reclaimed_by(c), static_cast<Pages>(0));

    auto all = tree.plan_reclaim(root, 3);
    CHECK_EQ(all.reclaimed_total, static_cast<Pages>(3));
    CHECK_EQ(all.unmet, static_cast<Pages>(0));

    auto beyond = tree.plan_reclaim(root, 5);
    CHECK_EQ(beyond.reclaimed_total, static_cast<Pages>(3));
    CHECK_EQ(beyond.unmet, static_cast<Pages>(2));
    CHECK_TRUE(beyond.oom_required);
    CHECK_TRUE(!beyond.oom_satisfiable);
    CHECK_EQ(beyond.oom_candidates.size(), static_cast<std::size_t>(3));
    // All three leaves free one page; the lowest id wins the tie.
    CHECK_EQ(beyond.oom_victim, a);

    // Determinism.
    auto again = tree.plan_reclaim(root, 2);
    CHECK_EQ(again.allocations.size(), two.allocations.size());
    for (std::size_t i = 0; i < two.allocations.size(); ++i) {
        CHECK_EQ(again.allocations[i].node, two.allocations[i].node);
        CHECK_EQ(again.allocations[i].self_pages,
                 two.allocations[i].self_pages);
    }
}

// ---------------------------------------------------------------------------
// 8. OOM candidate selection
// ---------------------------------------------------------------------------

void test_oom_leaf_and_group()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    const Id g = tree.add_child(root, Config{}, 0);
    const Id g1 = tree.add_child(g, Config{}, 400);
    const Id g2 = tree.add_child(g, Config{}, 300);
    const Id l1 = tree.add_child(root, Config{}, 600);
    const Id l2 = tree.add_child(root, Config{}, 600);
    tree.set_oom_score_adj(g2, 900);
    tree.set_oom_score_adj(l2, 500);
    CHECK_TRUE(tree.set_oom_score_adj(l1, 5000));
    CHECK_EQ(tree.oom_score_adj(l1), static_cast<std::int32_t>(1000));
    CHECK_TRUE(tree.set_oom_score_adj(l1, -5000));
    CHECK_EQ(tree.oom_score_adj(l1), static_cast<std::int32_t>(-1000));
    CHECK_TRUE(tree.set_oom_score_adj(l1, 0));
    tree.compute_effective_protection();

    auto leaves = tree.plan_reclaim(root, 100000);
    CHECK_TRUE(leaves.oom_required);
    CHECK_EQ(leaves.oom_candidates.size(), static_cast<std::size_t>(4));
    // 600/600 tie breaks on oom_score_adj, then id.
    CHECK_EQ(leaves.oom_victim, l2);
    CHECK_EQ(leaves.oom_candidates[0].unit, l2);
    CHECK_EQ(leaves.oom_candidates[0].killable, static_cast<Pages>(600));
    CHECK_TRUE(!leaves.oom_candidates[0].group);
    CHECK_EQ(leaves.oom_candidates[1].unit, l1);
    CHECK_EQ(leaves.oom_candidates[2].unit, g1);

    // oom.group=1 turns the whole subtree into one killable unit.
    CHECK_TRUE(tree.set_oom_group(g, true));
    auto grouped = tree.plan_reclaim(root, 100000);
    CHECK_EQ(grouped.oom_candidates.size(), static_cast<std::size_t>(3));
    CHECK_EQ(grouped.oom_victim, g);
    CHECK_EQ(grouped.oom_candidates[0].unit, g);
    CHECK_TRUE(grouped.oom_candidates[0].group);
    CHECK_EQ(grouped.oom_candidates[0].killable, static_cast<Pages>(700));
    CHECK_EQ(grouped.oom_candidates[0].oom_score_adj, 900);
    // Descendants of an oom.group are not separate candidates.
    for (const auto& candidate : grouped.oom_candidates) {
        CHECK_TRUE(candidate.unit != g1 && candidate.unit != g2);
    }

    // A larger leaf elsewhere outranks the group; score breaks equal sizes.
    const Id huge = tree.add_child(root, Config{}, 5000);
    auto ranked = tree.plan_reclaim(root, 100000);
    CHECK_EQ(ranked.oom_victim, huge);
}

void test_oom_only_when_emin_saturated()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 300;
    const Id a = tree.add_child(root, a_cfg, 0);
    Config leaf_cfg;
    leaf_cfg.min = 400;
    const Id leaf = tree.add_child(a, leaf_cfg, 500);
    tree.compute_effective_protection();
    // a.emin == 300 (first level); leaf's 400 request is capped to 300.
    expect_prot(tree, leaf, 300, 300);

    auto plan = tree.plan_reclaim(root, 200);
    CHECK_EQ(plan.reclaimed_total, static_cast<Pages>(200));
    CHECK_TRUE(!plan.oom_required);
    CHECK_EQ(tree.current(leaf) - plan.reclaimed_by(leaf),
             static_cast<Pages>(300));

    auto plan2 = tree.plan_reclaim(root, 400);
    CHECK_EQ(plan2.reclaimed_total, static_cast<Pages>(200));
    CHECK_EQ(plan2.unmet, static_cast<Pages>(200));
    CHECK_TRUE(plan2.oom_required);
    CHECK_EQ(plan2.oom_victim, leaf);
    CHECK_TRUE(plan2.oom_satisfiable);
}

// ---------------------------------------------------------------------------
// 9. memory.high throttling and memory.max
// ---------------------------------------------------------------------------

void test_memory_high_and_max()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config cfg;
    cfg.high = 1000;
    cfg.max = 1100;
    const Id a = tree.add_child(root, cfg, 1200);
    auto t = tree.throttle(a);
    CHECK_TRUE(t.high_exceeded);
    CHECK_EQ(t.over_high, static_cast<Pages>(200));
    CHECK_EQ(t.throttle_ppm, static_cast<std::uint32_t>(200000));
    CHECK_TRUE(t.max_exceeded);
    CHECK_EQ(t.over_max, static_cast<Pages>(100));
    CHECK_EQ(tree.excess_over_max(a), static_cast<Pages>(100));

    tree.set_high(a, 1200);
    t = tree.throttle(a);
    CHECK_TRUE(!t.high_exceeded);
    CHECK_EQ(t.throttle_ppm, static_cast<std::uint32_t>(0));

    tree.set_high(a, 0);
    t = tree.throttle(a);
    CHECK_TRUE(t.high_exceeded);
    CHECK_EQ(t.throttle_ppm, static_cast<std::uint32_t>(1000000));

    tree.set_high(a, kUnlimited);
    tree.set_max(a, kUnlimited);
    t = tree.throttle(a);
    CHECK_TRUE(!t.high_exceeded);
    CHECK_TRUE(!t.max_exceeded);
    CHECK_EQ(tree.excess_over_max(a), static_cast<Pages>(0));

    auto plan = tree.plan_reclaim_to_max(a);
    CHECK_EQ(plan.target, static_cast<Pages>(0));
    CHECK_EQ(plan.reclaimed_total, static_cast<Pages>(0));
}

// ---------------------------------------------------------------------------
// 10. Moves, hot updates, and incremental recomputation
// ---------------------------------------------------------------------------

void test_move_subtree()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Config a_cfg;
    a_cfg.min = 500;
    a_cfg.low = 600;
    const Id a = tree.add_child(root, a_cfg, 0);
    const Id b = tree.add_child(root, Config{}, 0);
    Config leaf;
    leaf.min = 300;
    const Id a1 = tree.add_child(a, leaf, 700);
    const Id a1_child = tree.add_child(a1, Config{}, 50);
    tree.compute_effective_protection();
    expect_prot(tree, a1, 300, 300);

    CHECK_TRUE(tree.move_subtree(a1, b));
    CHECK_EQ(tree.current(a), static_cast<Pages>(0));
    CHECK_EQ(tree.current(b), static_cast<Pages>(750));
    CHECK_EQ(tree.current(root), static_cast<Pages>(750));
    CHECK_EQ(tree.parent(a1), b);
    CHECK_EQ(tree.depth(a1_child), static_cast<std::uint32_t>(3));
    CHECK_TRUE(tree.validate());
    tree.compute_effective_protection();
    // b is a first-level cgroup with min=0, so a1 is no longer protected.
    expect_prot(tree, a1, 0, 0);

    Config b_cfg;
    b_cfg.min = 1000;
    tree.set_config(b, b_cfg);
    tree.compute_effective_protection();
    expect_prot(tree, a1, 300, 300);

    // Cycles and root moves are rejected.
    CHECK_TRUE(!tree.move_subtree(a1, a1_child));
    CHECK_TRUE(tree.move_subtree(a1, root));
    CHECK_TRUE(!tree.move_subtree(a1, a1_child));
    CHECK_TRUE(tree.move_subtree(a1, b));
    CHECK_TRUE(!tree.move_subtree(root, b));
    CHECK_TRUE(tree.validate());
}

void test_incremental_matches_full()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    std::vector<Id> branches;
    for (int i = 0; i < 4; ++i) {
        Config cfg;
        cfg.min = static_cast<Pages>(100 * (i + 1));
        cfg.low = static_cast<Pages>(200 * (i + 1));
        const Id branch = tree.add_child(root, cfg, 10);
        branches.push_back(branch);
        for (int j = 0; j < 3; ++j) {
            Config mid;
            mid.min = static_cast<Pages>(50 * (j + 1));
            const Id node = tree.add_child(branch, mid, 20);
            for (int k = 0; k < 3; ++k) {
                Config leaf_cfg;
                leaf_cfg.min = static_cast<Pages>(10 * (k + 1));
                leaf_cfg.low = static_cast<Pages>(20 * (k + 1));
                (void)tree.add_child(node, leaf_cfg,
                                     static_cast<Pages>(100 + 10 * k));
            }
        }
    }
    const std::size_t total_nodes = tree.size();
    CHECK_EQ(total_nodes, static_cast<std::size_t>(53));

    tree.compute_effective_protection();
    tree.reset_stats();

    // Deep change: only the affected top-level branch should need recompute.
    const Id branch0 = branches[0];
    const Id deep = tree.child(tree.child(branch0, 1), 2);
    CHECK_TRUE(tree.set_current(deep, 500));
    const std::size_t visited = tree.recompute_dirty();
    CHECK_TRUE(visited > 0);
    CHECK_TRUE(visited < total_nodes);
    CHECK_TRUE(visited <= 13);

    // Incremental result must be identical to a full recomputation.
    std::vector<Protection> incremental;
    const std::vector<Id> ids = tree.nodes();
    incremental.reserve(ids.size());
    for (const Id id : ids) {
        incremental.push_back(tree.protection(id));
    }
    tree.compute_effective_protection();
    for (std::size_t i = 0; i < ids.size(); ++i) {
        CHECK_EQ(tree.protection(ids[i]).emin, incremental[i].emin);
        CHECK_EQ(tree.protection(ids[i]).elow, incremental[i].elow);
    }
    CHECK_TRUE(tree.validate());

    // Hot configuration update likewise converges to the full result.
    CHECK_TRUE(tree.set_min(branch0, 9000));
    CHECK_TRUE(tree.set_low(branch0, 12000));
    CHECK_TRUE(tree.set_recursive_prot(branch0, true));
    tree.recompute_dirty();
    incremental.clear();
    for (const Id id : ids) {
        incremental.push_back(tree.protection(id));
    }
    tree.compute_effective_protection();
    for (std::size_t i = 0; i < ids.size(); ++i) {
        CHECK_EQ(tree.protection(ids[i]).emin, incremental[i].emin);
        CHECK_EQ(tree.protection(ids[i]).elow, incremental[i].elow);
    }
}

// ---------------------------------------------------------------------------
// 11. Apply / generation safety
// ---------------------------------------------------------------------------

void test_apply_generation_guard()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    const Id a = tree.add_child(root, Config{}, 500);
    tree.compute_effective_protection();
    auto plan = tree.plan_reclaim(root, 200);
    CHECK_EQ(plan.tree_generation, tree.generation());
    CHECK_TRUE(tree.apply(plan));
    CHECK_EQ(tree.current(root), static_cast<Pages>(300));

    auto stale = tree.plan_reclaim(root, 100);
    CHECK_TRUE(tree.set_current(a, 400));
    CHECK_TRUE(!tree.apply(stale));
    CHECK_TRUE(tree.validate());
}

// ---------------------------------------------------------------------------
// 12. Deep trees (no recursion in the implementation)
// ---------------------------------------------------------------------------

void test_deep_tree()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    Id current = root;
    constexpr int kDepth = 20000;
    for (int i = 0; i < kDepth; ++i) {
        Config cfg;
        cfg.min = 0;
        cfg.low = 0;
        current = tree.add_child(current, cfg, 0);
        CHECK_TRUE(current != kNoId);
    }
    const Id leaf = current;
    CHECK_TRUE(tree.set_current(leaf, 5000));
    tree.compute_effective_protection();
    CHECK_EQ(tree.protection(leaf).emin, static_cast<Pages>(0));
    CHECK_EQ(tree.protection(leaf).elow, static_cast<Pages>(0));
    CHECK_TRUE(tree.validate());

    auto plan = tree.plan_reclaim(root, 1000);
    CHECK_EQ(plan.reclaimed_total, static_cast<Pages>(1000));
    CHECK_TRUE(tree.apply(plan));
    CHECK_EQ(tree.current(leaf), static_cast<Pages>(4000));
    CHECK_TRUE(tree.validate());
}

void test_wide_tree()
{
    MemoryTree tree;
    const Id root = tree.create_root();
    constexpr int kLeaves = 2000;
    std::vector<Id> leaves;
    leaves.reserve(kLeaves);
    for (int i = 0; i < kLeaves; ++i) {
        leaves.push_back(tree.add_child(root, Config{}, 10));
    }
    CHECK_EQ(tree.size(), static_cast<std::size_t>(kLeaves + 1));
    tree.compute_effective_protection();
    CHECK_TRUE(tree.validate());

    auto plan = tree.plan_reclaim(root, 1000);
    CHECK_EQ(plan.reclaimed_total, static_cast<Pages>(1000));
    CHECK_EQ(plan.unmet, static_cast<Pages>(0));
    std::size_t donors = 0;
    Pages sum = 0;
    for (const Id leaf : leaves) {
        const Pages pages = plan.reclaimed_by(leaf);
        CHECK_TRUE(pages <= 1);
        if (pages > 0) {
            ++donors;
        }
        sum += pages;
    }
    CHECK_EQ(sum, static_cast<Pages>(1000));
    // 1000 equal shares of 0.5 page: the lowest 1000 ids each get one page.
    CHECK_EQ(donors, static_cast<std::size_t>(1000));
    CHECK_EQ(plan.reclaimed_by(leaves[0]), static_cast<Pages>(1));
    CHECK_EQ(plan.reclaimed_by(leaves[999]), static_cast<Pages>(1));
    CHECK_EQ(plan.reclaimed_by(leaves[1000]), static_cast<Pages>(0));

    auto full = tree.plan_reclaim(root, 20000);
    CHECK_EQ(full.reclaimed_total, static_cast<Pages>(20000));
    CHECK_EQ(full.unmet, static_cast<Pages>(0));
    CHECK_TRUE(tree.apply(full));
    CHECK_EQ(tree.current(root), static_cast<Pages>(0));
    CHECK_TRUE(tree.validate());
}

// ---------------------------------------------------------------------------
// 13. Randomized differential testing
// ---------------------------------------------------------------------------

struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed) {}
    std::uint64_t next()
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return state;
    }
    std::uint64_t below(std::uint64_t n)
    {
        return n == 0 ? 0 : next() % n;
    }
};

bool is_descendant(const MemoryTree& tree, Id ancestor, Id node)
{
    for (Id a = node; a != kNoId; a = tree.parent(a)) {
        if (a == ancestor) {
            return true;
        }
    }
    return false;
}

void check_plan_invariants(MemoryTree& tree, Id from, Pages target,
                           const cgmem::ReclaimPlan& plan)
{
    CHECK_EQ(plan.root, from);
    CHECK_EQ(plan.target, target);
    CHECK_EQ(plan.reclaimed_total,
             plan.phase1_reclaimed + plan.phase2_reclaimed);
    CHECK_TRUE(plan.reclaimed_total <= target);
    const Pages usage_before = tree.current(from);
    CHECK_TRUE(plan.reclaimed_total <= usage_before);

    Pages sum = 0;
    std::vector<std::pair<Id, Pages>> per_node;
    for (const auto& alloc : plan.allocations) {
        CHECK_TRUE(tree.info(alloc.node).id == alloc.node);
        CHECK_TRUE(alloc.self_pages > 0);
        CHECK_TRUE(alloc.self_pages <= tree.self_current(alloc.node));
        CHECK_TRUE(alloc.phase == ReclaimPhase::Low ||
                   alloc.phase == ReclaimPhase::Min);
        sum += alloc.self_pages;
        bool found = false;
        for (auto& entry : per_node) {
            if (entry.first == alloc.node) {
                entry.second += alloc.self_pages;
                found = true;
                break;
            }
        }
        if (!found) {
            per_node.emplace_back(alloc.node, alloc.self_pages);
        }
    }
    CHECK_EQ(sum, plan.reclaimed_total);
    for (const auto& entry : per_node) {
        CHECK_TRUE(entry.second <= tree.self_current(entry.first));
    }

    if (plan.unmet > 0) {
        CHECK_TRUE(plan.oom_required);
        CHECK_EQ(plan.unmet, target - plan.reclaimed_total);
        if (!plan.oom_candidates.empty()) {
            CHECK_EQ(plan.oom_victim, plan.oom_candidates.front().unit);
            for (std::size_t i = 1; i < plan.oom_candidates.size(); ++i) {
                const auto& prev = plan.oom_candidates[i - 1];
                const auto& cur = plan.oom_candidates[i];
                CHECK_TRUE(prev.killable > cur.killable ||
                           (prev.killable == cur.killable &&
                            prev.oom_score_adj >= cur.oom_score_adj));
            }
        }
    } else {
        CHECK_TRUE(!plan.oom_required);
        CHECK_EQ(plan.oom_candidates.size(), static_cast<std::size_t>(0));
    }

    // Hard protection is never breached.
    for (const auto& entry : per_node) {
        const Pages after = tree.current(entry.first) - entry.second;
        const Pages constraint =
            std::min(tree.current(entry.first),
                     tree.protection(entry.first).emin);
        CHECK_TRUE(after >= constraint);
    }
    // Same check for every node in the scanned subtree (an allocation to a
    // descendant also reduces its ancestors' hierarchical usage).
    for (const Id id : tree.subtree_nodes(from)) {
        Pages phase1 = 0;
        Pages total = 0;
        for (const auto& alloc : plan.allocations) {
            if (!is_descendant(tree, id, alloc.node)) {
                continue;
            }
            total += alloc.self_pages;
            if (alloc.phase == ReclaimPhase::Low) {
                phase1 += alloc.self_pages;
            }
        }
        const Pages before = tree.current(id);
        const Protection prot = tree.protection(id);
        CHECK_TRUE(before - total >= std::min(before, prot.emin));
        if (plan.phase2_reclaimed > 0) {
            CHECK_TRUE(before - phase1 >= std::min(before, prot.elow));
        }
    }
}

void test_fuzz_differential()
{
    Rng rng(0x9e3779b97f4a7c15ULL);
    MemoryTree tree(false);
    const Id root = tree.create_root();
    std::vector<Id> ids{root};

    auto random_config = [&rng]() {
        Config cfg;
        cfg.min = rng.below(4000);
        cfg.low = rng.below(4000);
        cfg.high = rng.below(4) == 0 ? kUnlimited : 1000 + rng.below(4000);
        cfg.max = rng.below(4) == 0 ? kUnlimited : 2000 + rng.below(4000);
        return cfg;
    };
    auto random_id = [&]() {
        return ids[rng.below(static_cast<std::uint64_t>(ids.size()))];
    };

    for (int i = 0; i < 70; ++i) {
        const Id parent = random_id();
        const Id id = tree.add_child(parent, random_config(), rng.below(800));
        CHECK_TRUE(id != kNoId);
        ids.push_back(id);
    }
    tree.compute_effective_protection();

    for (int step = 0; step < 400; ++step) {
        const std::uint64_t op = rng.below(10);
        if (op == 0) {
            CHECK_TRUE(tree.set_current(random_id(), rng.below(1200)));
        } else if (op == 1) {
            CHECK_TRUE(tree.set_min(random_id(), rng.below(4000)));
        } else if (op == 2) {
            CHECK_TRUE(tree.set_low(random_id(), rng.below(4000)));
        } else if (op == 3) {
            if (ids.size() < 120) {
                const Id id = tree.add_child(random_id(), random_config(),
                                             rng.below(500));
                CHECK_TRUE(id != kNoId);
                ids.push_back(id);
            }
        } else if (op == 4) {
            const Id node = random_id();
            const Id target = random_id();
            if (node != root && target != node &&
                !is_descendant(tree, node, target)) {
                CHECK_TRUE(tree.move_subtree(node, target));
            }
        } else if (op == 5) {
            const Id node = random_id();
            if (node != root && tree.size() > 8) {
                const std::vector<Id> removed = tree.subtree_nodes(node);
                CHECK_TRUE(tree.remove_subtree(node));
                for (const Id gone : removed) {
                    ids.erase(std::remove(ids.begin(), ids.end(), gone),
                              ids.end());
                }
            }
        } else if (op == 6) {
            const Id node = random_id();
            if (rng.below(2) == 0) {
                CHECK_TRUE(tree.set_recursive_prot(node, true));
            } else {
                CHECK_TRUE(tree.clear_recursive_prot(node));
            }
        } else if (op == 7) {
            CHECK_TRUE(tree.set_oom_group(random_id(), rng.below(3) == 0));
        } else if (op == 8) {
            CHECK_TRUE(tree.set_oom_score_adj(
                random_id(), static_cast<std::int32_t>(rng.below(2001)) - 1000));
        } else {
            const Id node = random_id();
            if (rng.below(2) == 0) {
                CHECK_TRUE(tree.charge(node, rng.below(100)));
            } else {
                const Pages amount = rng.below(tree.self_current(node) + 1);
                CHECK_TRUE(tree.uncharge(node, amount));
            }
        }

        CHECK_TRUE(tree.validate());
        tree.recompute_dirty();
        const std::vector<Id> snapshot_ids = tree.nodes();
        std::vector<Protection> incremental;
        incremental.reserve(snapshot_ids.size());
        for (const Id id : snapshot_ids) {
            incremental.push_back(tree.protection(id));
        }
        tree.compute_effective_protection();
        CHECK_EQ(tree.nodes().size(), snapshot_ids.size());
        for (std::size_t i = 0; i < snapshot_ids.size(); ++i) {
            const Protection p = tree.protection(snapshot_ids[i]);
            CHECK_EQ(p.emin, incremental[i].emin);
            CHECK_EQ(p.elow, incremental[i].elow);
            CHECK_TRUE(p.elow >= p.emin);
        }

        if (step % 9 == 0 && !ids.empty()) {
            const Id from = random_id();
            const Pages total = tree.current(from);
            const Pages target = rng.below(total + 200);
            auto plan = tree.plan_reclaim(from, target);
            check_plan_invariants(tree, from, target, plan);
            auto again = tree.plan_reclaim(from, target);
            CHECK_EQ(again.reclaimed_total, plan.reclaimed_total);
            if (rng.below(2) == 0 && !plan.allocations.empty()) {
                const Pages before = tree.current(from);
                CHECK_TRUE(tree.apply(plan));
                CHECK_EQ(tree.current(from), before - plan.reclaimed_total);
                CHECK_TRUE(tree.validate());
                tree.compute_effective_protection();
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Runner
// ---------------------------------------------------------------------------

struct TestCase {
    const char* name;
    void (*fn)();
};

}  // namespace

int main()
{
    const TestCase tests[] = {
        {"tree_basics", test_tree_basics},
        {"first_level_raw_settings", test_first_level_raw_settings},
        {"top_down_requirement", test_top_down_requirement},
        {"recursive_prot_switch", test_recursive_prot_switch},
        {"overcommit_scaling", test_overcommit_scaling},
        {"unused_protection_redistribution",
         test_unused_protection_redistribution},
        {"overcommit_128bit", test_overcommit_128bit},
        {"elow_at_least_emin", test_elow_at_least_emin},
        {"recursive_floating_distribution",
         test_recursive_floating_distribution},
        {"recursive_through_unconfigured_levels",
         test_recursive_through_unconfigured_levels},
        {"two_phase_reclaim", test_two_phase_reclaim},
        {"reclaim_phase_boundaries", test_reclaim_phase_boundaries},
        {"reclaim_exact_remainders", test_reclaim_exact_remainders},
        {"oom_leaf_and_group", test_oom_leaf_and_group},
        {"oom_only_when_emin_saturated", test_oom_only_when_emin_saturated},
        {"memory_high_and_max", test_memory_high_and_max},
        {"move_subtree", test_move_subtree},
        {"incremental_matches_full", test_incremental_matches_full},
        {"apply_generation_guard", test_apply_generation_guard},
        {"deep_tree", test_deep_tree},
        {"wide_tree", test_wide_tree},
        {"fuzz_differential", test_fuzz_differential},
    };

    for (const TestCase& test : tests) {
        g_current_test = test.name;
        const int before = g_failures;
        test.fn();
        const bool ok = g_failures == before;
        std::cout << (ok ? "[ OK ] " : "[FAIL] ") << test.name << "\n";
    }

    std::cout << "\n" << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
