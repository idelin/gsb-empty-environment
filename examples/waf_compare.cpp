// NVMe 2.0 FDP hot/cold mixed-write vs isolated-write WAF evaluation demo.
//
// Runs the same host write sequence against two simulated devices with the
// same RU geometry:
//   1. Legacy mixed placement: every write (hot and cold) uses one PID/RUH,
//      so hot invalidations and cold valid blocks co-reside in the same RUs.
//   2. FDP isolated placement: cold data uses PID 20 -> Persistently Isolated
//      RUH 0 and hot data uses PID 10 -> Persistently Isolated RUH 1, both
//      in the same Reclaim Group; GC never crosses the RUH isolation target.
//
// The exact counters are independently verified by tests/test_fdp.cpp and a
// Python reference model. Standard library only.

#include "fdp/fdp.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace fdp;

namespace {

constexpr std::uint32_t kRuCapacityBlocks = 4U;
constexpr std::uint16_t kRusPerGroup = 4U;
constexpr Lba kHotLbaA = 8U;
constexpr Lba kHotLbaB = 9U;
constexpr std::uint32_t kColdBlocks = 8U;
constexpr std::uint32_t kRounds = 24U;

// Deterministic lifecycle-mixed workload: K=8 write-once cold LBAs are
// sprinkled across the sequence and interleaved with 2 hot LBAs churned for
// 24 rounds. Total host blocks = 58 in both modes.
void run_workload(FdpDevice& device, PlacementId cold_pid, PlacementId hot_pid) {
    device.write(0U, cold_pid);
    device.write(1U, cold_pid);
    device.write(kHotLbaA, hot_pid);
    device.write(kHotLbaB, hot_pid);

    std::uint32_t cold_index = 2U;
    for (std::uint32_t round = 0; round < kRounds; ++round) {
        for (std::uint32_t batch = 0; batch < 2U; ++batch) {
            if (cold_index < kColdBlocks) {
                device.write(static_cast<Lba>(cold_index), cold_pid);
                ++cold_index;
            }
        }
        device.write(kHotLbaA, hot_pid);
        device.write(kHotLbaB, hot_pid);
    }
}

void print_waf_line(const char* label, const WafReport& waf) {
    std::printf("  %-28s host=%5llu dev=%5llu gc=%4llu cycles=%3llu "
                "WAF=%8.4f (exact %llu/%llu, gc overhead %.2f%%)\n",
                label,
                static_cast<unsigned long long>(waf.host_blocks),
                static_cast<unsigned long long>(waf.device_blocks),
                static_cast<unsigned long long>(waf.gc_relocated_blocks),
                static_cast<unsigned long long>(waf.gc_cycles), waf.waf,
                static_cast<unsigned long long>(waf.waf_numerator),
                static_cast<unsigned long long>(waf.waf_denominator),
                100.0 * waf.gc_overhead_ratio);
}

int verify_isolation(const FdpDevice& fdp) {
    int problems = 0;
    for (Lba cold = 0U; cold < kColdBlocks; ++cold) {
        auto location = fdp.locate(cold);
        if (!location || fdp.ru_status(location->ru_id).owner_ruh != 0U) {
            std::printf("  isolation violation: cold LBA %llu\n",
                        static_cast<unsigned long long>(cold));
            ++problems;
        }
    }
    for (Lba hot : {kHotLbaA, kHotLbaB}) {
        auto location = fdp.locate(hot);
        if (!location || fdp.ru_status(location->ru_id).owner_ruh != 1U) {
            std::printf("  isolation violation: hot LBA %llu\n",
                        static_cast<unsigned long long>(hot));
            ++problems;
        }
    }
    AuditReport audit = fdp.audit();
    if (!audit.ok) {
        ++problems;
        for (const std::string& violation : audit.violations) {
            std::printf("  audit: %s\n", violation.c_str());
        }
    }
    return problems;
}

}  // namespace

int main() {
    std::printf("=== NVMe 2.0 FDP write-isolation WAF evaluation ===\n");
    std::printf("geometry: RU capacity=%u blocks (%u KiB), RUs/RG=%u, "
                "block=%u bytes\n\n",
                kRuCapacityBlocks, kRuCapacityBlocks * 4U, kRusPerGroup,
                kDefaultBlockSizeBytes);

    FdpConfig mixed_config;
    mixed_config.ru_capacity_blocks = kRuCapacityBlocks;
    mixed_config.rus_per_group = kRusPerGroup;
    mixed_config.group_count = 1U;
    mixed_config.ruhs.push_back(
        {0U, 1U, 0U, Isolation::PersistentlyIsolated, "legacy-hot-cold"});
    FdpDevice mixed(mixed_config);
    run_workload(mixed, 1U, 1U);

    FdpConfig fdp_config;
    fdp_config.ru_capacity_blocks = kRuCapacityBlocks;
    fdp_config.rus_per_group = kRusPerGroup;
    fdp_config.group_count = 1U;
    fdp_config.ruhs.push_back(
        {0U, 20U, 0U, Isolation::PersistentlyIsolated, "cold-stream"});
    fdp_config.ruhs.push_back(
        {1U, 10U, 0U, Isolation::PersistentlyIsolated, "hot-stream"});
    FdpDevice fdp(fdp_config);
    run_workload(fdp, 20U, 10U);

    std::printf("WAF comparison (same 58-block host workload):\n");
    print_waf_line("legacy hot/cold mixed (PID 1)", mixed.waf_report());
    print_waf_line("FDP isolated cold PID20/hot PID10", fdp.waf_report());

    const WafReport mixed_waf = mixed.waf_report();
    const WafReport fdp_waf = fdp.waf_report();
    const double reduction =
        (mixed_waf.waf - fdp_waf.waf) / mixed_waf.waf * 100.0;
    std::printf("\nResult: mixed WAF=%.4f vs FDP WAF=%.4f "
                "(%.1f%% lower WAF, %.2fx amplification ratio)\n",
                mixed_waf.waf, fdp_waf.waf, reduction,
                mixed_waf.waf / fdp_waf.waf);
    std::printf("GC relocations: mixed=%llu blocks across %llu cycles; "
                "FDP=%llu blocks across %llu cycles (dead hot RUs only)\n",
                static_cast<unsigned long long>(mixed_waf.gc_relocated_blocks),
                static_cast<unsigned long long>(mixed_waf.gc_cycles),
                static_cast<unsigned long long>(fdp_waf.gc_relocated_blocks),
                static_cast<unsigned long long>(fdp_waf.gc_cycles));

    int problems = verify_isolation(fdp);

    // Illegal PID rejection demonstration.
    WriteResult rejected = fdp.write(0U, 0x1234U);
    std::printf("\nIllegal PID write (PID=0x1234): status=%s, "
                "rejected total=%llu\n",
                status_text(rejected.status),
                static_cast<unsigned long long>(fdp.rejected_writes()));
    if (rejected.status != Status::InvalidPlacementId) {
        ++problems;
    }

    const bool exact_mixed =
        mixed_waf.host_blocks == 58U && mixed_waf.device_blocks == 100U &&
        mixed_waf.gc_relocated_blocks == 42U && mixed_waf.gc_cycles == 21U;
    const bool exact_fdp =
        fdp_waf.host_blocks == 58U && fdp_waf.device_blocks == 58U &&
        fdp_waf.gc_relocated_blocks == 0U && fdp_waf.gc_cycles == 11U;
    if (!exact_mixed || !exact_fdp || mixed_waf.waf <= fdp_waf.waf ||
        problems != 0) {
        std::printf("\nDEMO SELF-CHECK FAILED "
                    "(exact_mixed=%d exact_fdp=%d problems=%d)\n",
                    exact_mixed, exact_fdp, problems);
        return 1;
    }
    std::printf("\nSelf-check passed: exact counters match the verified "
                "reference and FDP isolation invariants hold.\n");
    return 0;
}
