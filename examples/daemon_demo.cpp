// A small, self-contained walkthrough for a node resource-management daemon.
//
// It shows:
//   1. default (hierarchical) vs memory_recursiveprot protection;
//   2. overcommit scaling and unused-protection redistribution;
//   3. a two-phase reclaim plan with exact page allocation;
//   4. OOM victim selection with oom.group=1;
//   5. memory.high throttling.

#include "cgmem/cgroup_mem.hpp"

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using cgmem::Config;
using cgmem::Id;
using cgmem::MemoryTree;
using cgmem::Pages;
using cgmem::ReclaimPhase;
using cgmem::ReclaimPlan;
using cgmem::kUnlimited;

constexpr Pages kPageSize = 4096;
constexpr Pages kMiB = (1024ULL * 1024ULL) / kPageSize;
constexpr Pages kGiB = 1024ULL * kMiB;

Pages mib(Pages value)
{
    return value * kMiB;
}

Pages gib(Pages value)
{
    return value * kGiB;
}

std::string human(Pages pages)
{
    if (pages == kUnlimited) {
        return "max";
    }
    std::ostringstream os;
    if (pages >= kGiB) {
        os << std::fixed << std::setprecision(1)
           << (static_cast<double>(pages) / static_cast<double>(kGiB)) << "G";
        return os.str();
    }
    if (pages >= kMiB) {
        os << std::fixed << std::setprecision(0)
           << (static_cast<double>(pages) / static_cast<double>(kMiB)) << "M";
        return os.str();
    }
    os << pages << "p";
    return os.str();
}

struct Named {
    Id id;
    std::string name;
};

void print_protections(const MemoryTree& tree,
                       const std::vector<Named>& named,
                       const char* title)
{
    std::cout << "\n" << title << "\n";
    std::cout << std::left << std::setw(14) << "cgroup" << std::right
              << std::setw(10) << "usage" << std::setw(12) << "emin"
              << std::setw(12) << "elow" << std::setw(10) << "min"
              << std::setw(10) << "low" << "\n";
    for (const Named& entry : named) {
        const auto info = tree.info(entry.id);
        std::cout << std::left << std::setw(14) << entry.name << std::right
                  << std::setw(10) << human(info.current) << std::setw(12)
                  << human(info.protection.emin) << std::setw(12)
                  << human(info.protection.elow) << std::setw(10)
                  << human(info.config.min) << std::setw(10)
                  << human(info.config.low) << "\n";
    }
}

void print_plan(const ReclaimPlan& plan, const std::vector<Named>& named)
{
    auto name_of = [&named](Id id) -> std::string {
        for (const Named& entry : named) {
            if (entry.id == id) {
                return entry.name;
            }
        }
        return "?";
    };
    std::cout << "\nreclaim target=" << human(plan.target)
              << " phase1=" << human(plan.phase1_reclaimed)
              << " phase2=" << human(plan.phase2_reclaimed)
              << " total=" << human(plan.reclaimed_total)
              << " unmet=" << human(plan.unmet) << "\n";
    std::cout << std::left << std::setw(14) << "donor" << std::setw(10)
              << "phase" << std::right << std::setw(10) << "pages" << "\n";
    for (const auto& alloc : plan.allocations) {
        std::cout << std::left << std::setw(14) << name_of(alloc.node)
                  << std::setw(10)
                  << (alloc.phase == ReclaimPhase::Low ? "elow" : "emin")
                  << std::right << std::setw(10)
                  << human(alloc.self_pages) << "\n";
    }
    if (plan.oom_required) {
        std::cout << "OOM required; ranked candidates:\n";
        for (const auto& candidate : plan.oom_candidates) {
            std::cout << "  " << std::left << std::setw(14)
                      << name_of(candidate.unit) << (candidate.group ? "group"
                                                                    : "unit")
                      << " killable=" << human(candidate.killable)
                      << " score_adj=" << candidate.oom_score_adj << "\n";
        }
        std::cout << "  selected victim: " << name_of(plan.oom_victim) << "\n";
    }
}

}  // namespace

int main()
{
    MemoryTree tree(false);
    const Id root = tree.create_root();

    Config workload_cfg;
    workload_cfg.min = gib(4);
    workload_cfg.low = gib(6);
    workload_cfg.high = gib(8);
    workload_cfg.max = gib(12);
    const Id workload = tree.add_child(root, workload_cfg, 0);

    Config critical_cfg;
    critical_cfg.min = gib(3);
    critical_cfg.low = gib(4);
    const Id critical =
        tree.add_child(workload, critical_cfg, gib(2) + mib(512));

    Config batch_cfg;
    batch_cfg.min = gib(2);
    batch_cfg.low = gib(2);
    const Id batch = tree.add_child(workload, batch_cfg, gib(5));
    tree.set_oom_group(batch, true);
    tree.set_oom_score_adj(batch, 200);

    Config cache_cfg;
    cache_cfg.max = gib(2);
    const Id cache = tree.add_child(workload, cache_cfg, gib(3));

    const Id analytics = tree.add_child(workload, Config{}, gib(1));
    const Id noisy = tree.add_child(root, Config{}, gib(4));

    const std::vector<Named> named{
        {root, "root"},
        {workload, "workload"},
        {critical, "critical"},
        {batch, "batch"},
        {cache, "cache"},
        {analytics, "analytics"},
        {noisy, "noisy"},
    };

    tree.compute_effective_protection();
    std::cout << "page size: 4096 bytes; all values in pages or G/M units\n";
    print_protections(tree, named,
                      "default mode (no memory_recursiveprot)");

    // Undercommit the parent so the floating budget becomes visible to
    // unconfigured descendants.
    tree.set_min(workload, gib(8));
    tree.set_low(workload, gib(8));
    tree.set_mount_recursive_prot(true);
    tree.compute_effective_protection();
    print_protections(tree, named,
                      "same tree, memory_recursiveprot=on, parent min/low=8G");

    // Return to the original workload budget and show reclaim.
    tree.set_min(workload, gib(4));
    tree.set_low(workload, gib(6));
    tree.set_mount_recursive_prot(false);
    tree.compute_effective_protection();

    const auto generation = tree.generation();
    const ReclaimPlan plan = tree.plan_reclaim(root, gib(5));
    print_plan(plan, named);

    if (!plan.allocations.empty()) {
        const Pages before = tree.current(root);
        const bool applied = tree.apply(plan);
        std::cout << "\napply=" << std::boolalpha << applied
                  << " generation_unchanged="
                  << (tree.generation() != generation)
                  << " usage " << human(before) << " -> "
                  << human(tree.current(root)) << "\n";
        if (!tree.validate()) {
            std::cerr << "tree validation failed after apply\n";
            return 1;
        }
    }

    // OOM pressure far beyond what emin allows.
    const ReclaimPlan oom = tree.plan_reclaim(root, gib(64));
    std::cout << "\noom.group=1 OOM demo:\n";
    print_plan(oom, named);

    const auto throttle = tree.throttle(workload);
    std::cout << "\nmemory.high: usage=" << human(throttle.usage)
              << " high=" << human(throttle.high)
              << " over=" << human(throttle.over_high)
              << " ratio=" << std::fixed << std::setprecision(2)
              << (static_cast<double>(throttle.throttle_ppm) / 10000.0)
              << "%\n";
    std::cout << "memory.max: " << (throttle.max_exceeded ? "exceeded" : "ok")
              << " (over=" << human(throttle.over_max) << ")\n";
    return 0;
}
