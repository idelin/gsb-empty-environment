#include "raid5/raid5_array.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace raid5;

namespace {

int g_passed = 0;
int g_failed = 0;

struct TestFailure : std::runtime_error {
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

#define REQUIRE(condition)                                                         \
    do {                                                                            \
        if (!(condition)) {                                                        \
            throw TestFailure(std::string("REQUIRE failed: ") + #condition +      \
                              " at " + __FILE__ + ":" + std::to_string(__LINE__)); \
        }                                                                           \
    } while (false)

void run_test(const char* name, void (*function)()) {
    try {
        function();
        std::cout << "[PASS] " << name << "\n";
        ++g_passed;
    } catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << ": " << error.what() << "\n";
        ++g_failed;
    }
}

Bytes pattern_block(uint64_t seed, std::size_t size) {
    std::mt19937_64 rng(seed);
    Bytes block(size);
    for (std::size_t offset = 0; offset < size; offset += 8) {
        const uint64_t value = rng();
        const std::size_t chunk = std::min<std::size_t>(8, size - offset);
        std::memcpy(block.data() + offset, &value, chunk);
    }
    return block;
}

struct Harness {
    RaidConfig cfg;
    std::vector<std::shared_ptr<MemoryBlockDevice>> memory_disks;
    std::vector<std::shared_ptr<BlockDevice>> disks;
    MemoryJournal journal;
    CrashInjector crash;
    std::unique_ptr<Raid5Array> array;
    Bytes golden;

    Harness(uint64_t seed = 1, RaidConfig config = RaidConfig{})
        : cfg(config) {
        cfg.validate();
        for (uint32_t i = 0; i < cfg.member_count(); ++i) {
            auto device =
                std::make_shared<MemoryBlockDevice>(cfg.member_block_count(),
                                                    cfg.block_size);
            device->set_crash_injector(&crash);
            memory_disks.push_back(device);
            disks.push_back(device);
        }
        array = std::make_unique<Raid5Array>(cfg, disks, journal, &crash);

        golden.assign(static_cast<std::size_t>(cfg.logical_block_count()) *
                          cfg.block_size,
                      0);
        for (uint64_t lba = 0; lba < cfg.logical_block_count(); ++lba) {
            Bytes block = pattern_block(seed * 1000003ULL + lba * 97ULL + 11ULL,
                                         cfg.block_size);
            array->writeBlock(lba, block);
            std::memcpy(golden.data() + lba * cfg.block_size, block.data(),
                        cfg.block_size);
        }
    }

    void arm(const CrashPlan& plan) { crash.arm(plan); }
    void clear_crash() { crash.clear(); }
};

void require_volume_matches(const Raid5Array& array, const Bytes& expected) {
    const std::size_t expected_size =
        static_cast<std::size_t>(array.logical_block_count()) *
        array.config().block_size;
    REQUIRE(expected.size() == expected_size);
    const Bytes actual = array.readBlocks(0, array.logical_block_count());
    if (actual != expected) {
        for (std::size_t i = 0; i < expected_size; ++i) {
            if (actual[i] != expected[i]) {
                throw TestFailure("logical volume mismatch at byte " +
                                  std::to_string(i) + " (block " +
                                  std::to_string(i / array.config().block_size) +
                                  ")");
            }
        }
        throw TestFailure("logical volume mismatch");
    }
}

void verify_raid_parity(const Harness& harness) {
    const RaidGeometry geometry(harness.cfg);
    const std::size_t block_size = harness.cfg.block_size;
    for (uint64_t stripe = 0; stripe < harness.cfg.stripe_count; ++stripe) {
        const uint32_t parity_member = geometry.parity_member(stripe);
        for (uint32_t q = 0; q < harness.cfg.blocks_per_chunk; ++q) {
            const uint64_t lba = geometry.member_lba(stripe, q);
            const Bytes actual_parity =
                harness.memory_disks[parity_member]->snapshot_block(lba);
            Bytes expected_parity(block_size, 0);
            for (uint32_t data_index = 0;
                 data_index < harness.cfg.data_members; ++data_index) {
                const uint32_t member = geometry.data_member(data_index, stripe);
                const Bytes chunk = harness.memory_disks[member]->snapshot_block(lba);
                for (std::size_t i = 0; i < block_size; ++i) {
                    expected_parity[i] =
                        static_cast<uint8_t>(expected_parity[i] ^ chunk[i]);
                }
            }
            REQUIRE(actual_parity == expected_parity);
        }
    }
}

void overwrite_golden_block(Bytes& golden, const RaidConfig& cfg, uint64_t lba,
                           const Bytes& block) {
    REQUIRE(block.size() == cfg.block_size);
    std::memcpy(golden.data() + lba * cfg.block_size, block.data(),
                cfg.block_size);
}

void test_strategy_and_cache_coalescing() {
    const RaidConfig cfg;
    const auto single = select_stripe_strategy(1, cfg.data_members, 1,
                                               cfg.data_members);
    REQUIRE(single.strategy == WriteStrategy::ReadModifyWrite);

    const auto half = select_stripe_strategy(2, cfg.data_members, 1,
                                             cfg.data_members);
    REQUIRE(half.strategy == WriteStrategy::ReconstructWrite);

    const auto full = select_stripe_strategy(4, cfg.data_members, 1,
                                            cfg.data_members);
    REQUIRE(full.strategy == WriteStrategy::ReconstructWrite);

    const auto spread = select_stripe_strategy(2, cfg.data_members * 4, 2,
                                               cfg.data_members);
    REQUIRE(spread.strategy == WriteStrategy::ReadModifyWrite);

    Harness harness(77);
    Bytes four_blocks;
    four_blocks.reserve(4 * cfg.block_size);
    for (uint32_t i = 0; i < 4; ++i) {
        Bytes block = pattern_block(4000 + i, cfg.block_size);
        four_blocks.insert(four_blocks.end(), block.begin(), block.end());
    }

    harness.array->writeBlocks(0, four_blocks, false);
    auto entry = harness.array->stripe_cache().acquire(0);
    REQUIRE(entry->state() == StripeState::Dirty);
    const Raid5Array::FlushStats stats = harness.array->flushStripe(0);
    REQUIRE(stats.dirty_blocks == 4);
    REQUIRE(stats.parity_rows == 1);
    REQUIRE(stats.strategy == WriteStrategy::ReconstructWrite);
    REQUIRE(stats.member_writes == 5);
    REQUIRE(entry->state() == StripeState::Clean);
    verify_raid_parity(harness);

    Bytes merged;
    merged.reserve(2 * cfg.block_size);
    Bytes first = pattern_block(9001, cfg.block_size);
    Bytes second = pattern_block(9002, cfg.block_size);
    merged.insert(merged.end(), first.begin(), first.end());
    merged.insert(merged.end(), second.begin(), second.end());
    harness.array->writeBlocks(4, merged, false);
    const Raid5Array::FlushStats rmw_stats = harness.array->flushStripe(1);
    REQUIRE(rmw_stats.dirty_blocks == 2);
    REQUIRE(rmw_stats.strategy == WriteStrategy::ReconstructWrite);
    verify_raid_parity(harness);
}

void test_concurrent_same_stripe_cache() {
    RaidConfig cfg;
    cfg.stripe_count = 24;
    Harness harness(4242, cfg);

    constexpr uint64_t hot_stripe = 5;
    const uint64_t hot_base_lba = hot_stripe * cfg.data_members;
    std::vector<Bytes> expected_final(cfg.data_members);
    std::vector<std::thread> threads;

    for (uint32_t thread_id = 0; thread_id < cfg.data_members; ++thread_id) {
        threads.emplace_back([&, thread_id]() {
            for (int iteration = 0; iteration < 200; ++iteration) {
                Bytes block = pattern_block(
                    0xC000ULL + static_cast<uint64_t>(thread_id) * 1000003ULL +
                        static_cast<uint64_t>(iteration) * 97ULL,
                    cfg.block_size);
                harness.array->writeBlock(hot_base_lba + thread_id, block);
            }
            expected_final[thread_id] = pattern_block(
                0xC000ULL + static_cast<uint64_t>(thread_id) * 1000003ULL +
                    199ULL * 97ULL,
                cfg.block_size);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    for (uint32_t thread_id = 0; thread_id < cfg.data_members; ++thread_id) {
        overwrite_golden_block(harness.golden, cfg, hot_base_lba + thread_id,
                               expected_final[thread_id]);
    }
    require_volume_matches(*harness.array, harness.golden);
    verify_raid_parity(harness);
}

struct CrashTarget {
    const char* name;
    uint64_t base_lba;
    bool full_stripe;
};

CrashPlan boundary_plan(CrashPoint point, uint64_t detail) {
    CrashPlan plan;
    plan.point = point;
    plan.detail = detail;
    return plan;
}

CrashPlan partial_plan(CrashPoint point, uint64_t occurrence, uint64_t seed) {
    CrashPlan plan;
    plan.point = point;
    plan.random_byte = true;
    plan.occurrence = occurrence;
    plan.seed = seed;
    return plan;
}

void run_crash_case(const std::string& case_name, const CrashTarget& target,
                    const CrashPlan& plan, uint64_t case_seed) {
    try {
        RaidConfig cfg;
        cfg.stripe_count = 8;
        Harness harness(case_seed, cfg);
        Bytes expected = harness.golden;

        Bytes payload;
        if (target.full_stripe) {
            payload.resize(static_cast<std::size_t>(cfg.data_members) *
                           cfg.block_size);
            for (uint32_t i = 0; i < cfg.data_members; ++i) {
                Bytes block = pattern_block(case_seed + 777ULL + i,
                                            cfg.block_size);
                std::memcpy(payload.data() + i * cfg.block_size, block.data(),
                            cfg.block_size);
            }
        } else {
            payload = pattern_block(case_seed + 999ULL, cfg.block_size);
        }

        harness.arm(plan);
        bool crashed = false;
        CrashPoint observed = CrashPoint::None;
        try {
            if (target.full_stripe) {
                harness.array->writeBlocks(target.base_lba, payload, true);
            } else {
                harness.array->writeBlock(target.base_lba, payload);
            }
        } catch (const PowerLoss& loss) {
            crashed = true;
            observed = loss.point;
        }
        REQUIRE(crashed);
        harness.clear_crash();

        const bool journal_committed =
            CrashInjector::journal_record_is_durable(plan.point);
        if (journal_committed) {
            if (target.full_stripe) {
                std::memcpy(expected.data() + target.base_lba * cfg.block_size,
                            payload.data(), payload.size());
            } else {
                overwrite_golden_block(expected, cfg, target.base_lba, payload);
            }
        }

        harness.array.reset();
        Raid5Array recovered(harness.cfg, harness.disks, harness.journal, nullptr);
        require_volume_matches(recovered, expected);

        Raid5Array reopened(harness.cfg, harness.disks, harness.journal, nullptr);
        require_volume_matches(reopened, expected);

        verify_raid_parity(harness);
        const JournalRecovery pending = harness.journal.scan();
        REQUIRE(pending.records.empty());
        (void)observed;
    } catch (const TestFailure& error) {
        throw TestFailure(case_name + ": " + error.what());
    } catch (const std::exception& error) {
        throw TestFailure(case_name + ": " + error.what());
    }
}

void test_power_loss_matrix() {
    const RaidConfig cfg;
    const CrashTarget targets[] = {
        {"rmw-stripe0-lba0", 0, false},
        {"rmw-stripe1-lba5", 5, false},
        {"rcw-stripe0-full", 0, true},
        {"rcw-stripe2-full", 8, true},
    };

    int case_count = 0;
    uint64_t seed_counter = 10000;
    auto next_seed = [&]() { return seed_counter++; };
    auto run_case = [&](const std::string& case_name, const CrashTarget& target,
                        const CrashPlan& plan) {
        const uint64_t seed = next_seed();
        run_crash_case(case_name, target, plan, seed);
        ++case_count;
    };

    for (const CrashTarget& target : targets) {
        const std::size_t write_count =
            target.full_stripe ? cfg.data_members + 1 : 2;

        run_case(std::string(target.name) + "/before-journal", target,
                 boundary_plan(CrashPoint::BeforeJournalAppend,
                               CrashPlan{}.detail));

        const uint64_t journal_partial_seed = next_seed() * 131ULL;
        run_case(std::string(target.name) + "/journal-partial", target,
                 partial_plan(CrashPoint::JournalAppendPartial, 1,
                              journal_partial_seed));

        run_case(std::string(target.name) + "/journal-committed", target,
                 boundary_plan(CrashPoint::JournalAppendCommitted,
                               CrashPlan{}.detail));

        for (std::size_t index = 0; index < write_count; ++index) {
            run_case(
                std::string(target.name) + "/before-write-" +
                    std::to_string(index),
                target,
                boundary_plan(CrashPoint::BeforeMemberWrite,
                              static_cast<uint64_t>(index)));

            const uint64_t partial_seed = next_seed() * 977ULL + index;
            run_case(
                std::string(target.name) + "/partial-write-" +
                    std::to_string(index),
                target,
                partial_plan(CrashPoint::MemberBlockPartial, index + 1,
                             partial_seed));

            run_case(
                std::string(target.name) + "/after-write-" +
                    std::to_string(index),
                target,
                boundary_plan(CrashPoint::AfterMemberWrite,
                              static_cast<uint64_t>(index)));
        }

        run_case(std::string(target.name) + "/all-written", target,
                 boundary_plan(CrashPoint::AllMembersWritten,
                               CrashPlan{}.detail));

        run_case(std::string(target.name) + "/before-checkpoint", target,
                 boundary_plan(CrashPoint::BeforeCheckpoint,
                               CrashPlan{}.detail));

        const uint64_t checkpoint_partial_seed = next_seed() * 7919ULL;
        run_case(std::string(target.name) + "/checkpoint-partial", target,
                 partial_plan(CrashPoint::CheckpointPartial, 1,
                              checkpoint_partial_seed));

        run_case(std::string(target.name) + "/checkpoint-committed", target,
                 boundary_plan(CrashPoint::CheckpointCommitted,
                               CrashPlan{}.detail));
    }
    std::cout << "  crash matrix executed " << case_count << " cases\n";
    REQUIRE(case_count >= 60);
}

void test_degraded_write_read_and_full_rebuild() {
    RaidConfig cfg;
    cfg.stripe_count = 10;
    const RaidGeometry geometry(cfg);

    for (uint32_t failed_member = 0; failed_member < cfg.member_count();
         ++failed_member) {
        Harness harness(5000 + failed_member * 131, cfg);
        harness.memory_disks[failed_member]->set_online(false);

        Bytes expected = harness.golden;
        for (uint64_t lba = 0; lba < cfg.logical_block_count(); ++lba) {
            Bytes block = pattern_block(
                700000ULL + failed_member * 100000ULL + lba * 17ULL,
                cfg.block_size);
            harness.array->writeBlock(lba, block);
            overwrite_golden_block(expected, cfg, lba, block);
        }
        require_volume_matches(*harness.array, expected);

        auto replacement =
            std::make_shared<MemoryBlockDevice>(cfg.member_block_count(),
                                                cfg.block_size);
        harness.array->replaceMember(failed_member, replacement);
        const Raid5Array::RebuildStats rebuild =
            harness.array->rebuildMember(failed_member);
        REQUIRE(rebuild.member == failed_member);
        REQUIRE(rebuild.blocks == cfg.member_block_count());
        REQUIRE(rebuild.bytes == cfg.member_block_count() * cfg.block_size);

        require_volume_matches(*harness.array, expected);

        for (uint64_t physical_lba = 0;
             physical_lba < cfg.member_block_count(); ++physical_lba) {
            const uint64_t stripe = physical_lba / cfg.blocks_per_chunk;
            const uint32_t q =
                static_cast<uint32_t>(physical_lba % cfg.blocks_per_chunk);
            const uint32_t parity_member = geometry.parity_member(stripe);
            const Bytes actual = replacement->snapshot_block(physical_lba);
            Bytes wanted(cfg.block_size, 0);

            if (failed_member == parity_member) {
                for (uint32_t data_index = 0;
                     data_index < cfg.data_members; ++data_index) {
                    const uint64_t logical_lba =
                        geometry.logical_lba(stripe, data_index, q);
                    for (std::size_t i = 0; i < cfg.block_size; ++i) {
                        wanted[i] = static_cast<uint8_t>(
                            wanted[i] ^
                                expected[logical_lba * cfg.block_size + i]);
                    }
                }
            } else {
                int missing_data_index = -1;
                for (uint32_t data_index = 0;
                     data_index < cfg.data_members; ++data_index) {
                    if (geometry.data_member(data_index, stripe) ==
                        failed_member) {
                        missing_data_index = static_cast<int>(data_index);
                        break;
                    }
                }
                REQUIRE(missing_data_index >= 0);
                const uint64_t logical_lba =
                    geometry.logical_lba(stripe,
                                         static_cast<uint32_t>(missing_data_index),
                                         q);
                std::memcpy(wanted.data(),
                            expected.data() + logical_lba * cfg.block_size,
                            cfg.block_size);
            }
            REQUIRE(actual == wanted);
        }

        const uint64_t post_lba = (failed_member * 7 + 3) % cfg.logical_block_count();
        Bytes post_block = pattern_block(880000 + failed_member, cfg.block_size);
        harness.array->writeBlock(post_lba, post_block);
        overwrite_golden_block(expected, cfg, post_lba, post_block);
        require_volume_matches(*harness.array, expected);
    }
}

void test_crash_during_degraded_write_then_rebuild() {
    RaidConfig cfg;
    cfg.stripe_count = 8;
    const RaidGeometry geometry(cfg);

    for (uint32_t failed_member = 0; failed_member < cfg.member_count();
         ++failed_member) {
        Harness harness(9000 + failed_member * 137, cfg);
        harness.memory_disks[failed_member]->set_online(false);

        uint64_t target_lba = 0;
        bool found = false;
        for (uint64_t lba = 0; lba < cfg.logical_block_count(); ++lba) {
            if (geometry.locate(lba).data_member == failed_member) {
                target_lba = lba;
                found = true;
                break;
            }
        }
        REQUIRE(found);

        Bytes payload = pattern_block(1234567ULL + failed_member,
                                      cfg.block_size);
        CrashPlan plan = partial_plan(CrashPoint::MemberBlockPartial, 1,
                                       0xABCDEF00ULL + failed_member);
        harness.arm(plan);

        bool crashed = false;
        try {
            harness.array->writeBlock(target_lba, payload);
        } catch (const PowerLoss&) {
            crashed = true;
        }
        REQUIRE(crashed);
        harness.clear_crash();

        Bytes expected = harness.golden;
        overwrite_golden_block(expected, cfg, target_lba, payload);

        harness.array.reset();
        Raid5Array recovered(harness.cfg, harness.disks, harness.journal,
                             nullptr);
        require_volume_matches(recovered, expected);

        auto replacement =
            std::make_shared<MemoryBlockDevice>(cfg.member_block_count(),
                                                cfg.block_size);
        recovered.replaceMember(failed_member, replacement);
        recovered.rebuildMember(failed_member);
        require_volume_matches(recovered, expected);

        const Bytes rebuilt_target = recovered.readBlock(target_lba);
        REQUIRE(rebuilt_target == payload);
    }
}

void test_multi_block_chunks() {
    RaidConfig cfg;
    cfg.block_size = 512;
    cfg.blocks_per_chunk = 4;
    cfg.stripe_count = 3;
    const std::size_t block_size = cfg.block_size;
    const RaidGeometry geometry(cfg);

    Harness harness(123456, cfg);
    Bytes expected = harness.golden;

    const uint64_t stripe0_blocks =
        static_cast<uint64_t>(cfg.data_members) * cfg.blocks_per_chunk;
    Bytes full_stripe;
    full_stripe.reserve(static_cast<std::size_t>(stripe0_blocks) * block_size);
    for (uint64_t lba = 0; lba < stripe0_blocks; ++lba) {
        Bytes block = pattern_block(5000 + lba, block_size);
        full_stripe.insert(full_stripe.end(), block.begin(), block.end());
        std::memcpy(expected.data() + lba * block_size, block.data(), block_size);
    }
    harness.array->writeBlocks(0, full_stripe);
    require_volume_matches(*harness.array, expected);
    verify_raid_parity(harness);

    Bytes partial_block = pattern_block(999001, block_size);
    harness.array->writeBlock(5, partial_block);
    overwrite_golden_block(expected, cfg, 5, partial_block);
    require_volume_matches(*harness.array, expected);
    verify_raid_parity(harness);

    const uint32_t failed_member = 2;
    harness.memory_disks[failed_member]->set_online(false);
    uint64_t degraded_lba = 0;
    for (uint64_t lba = 0; lba < cfg.logical_block_count(); ++lba) {
        if (geometry.locate(lba).data_member == failed_member) {
            degraded_lba = lba;
            break;
        }
    }
    Bytes degraded_block = pattern_block(777001, block_size);
    harness.array->writeBlock(degraded_lba, degraded_block);
    overwrite_golden_block(expected, cfg, degraded_lba, degraded_block);
    require_volume_matches(*harness.array, expected);

    auto replacement =
        std::make_shared<MemoryBlockDevice>(cfg.member_block_count(), block_size);
    harness.array->replaceMember(failed_member, replacement);
    harness.array->rebuildMember(failed_member);
    require_volume_matches(*harness.array, expected);

    for (uint64_t physical_lba = 0;
         physical_lba < cfg.member_block_count(); ++physical_lba) {
        const uint64_t stripe = physical_lba / cfg.blocks_per_chunk;
        const uint32_t q =
            static_cast<uint32_t>(physical_lba % cfg.blocks_per_chunk);
        const uint32_t parity_member = geometry.parity_member(stripe);
        const Bytes actual = replacement->snapshot_block(physical_lba);
        Bytes wanted(block_size, 0);

        if (failed_member == parity_member) {
            for (uint32_t data_index = 0;
                 data_index < cfg.data_members; ++data_index) {
                const uint64_t logical_lba =
                    geometry.logical_lba(stripe, data_index, q);
                for (std::size_t i = 0; i < block_size; ++i) {
                    wanted[i] = static_cast<uint8_t>(
                        wanted[i] ^ expected[logical_lba * block_size + i]);
                }
            }
        } else {
            int missing_data_index = -1;
            for (uint32_t data_index = 0;
                 data_index < cfg.data_members; ++data_index) {
                if (geometry.data_member(data_index, stripe) == failed_member) {
                    missing_data_index = static_cast<int>(data_index);
                    break;
                }
            }
            REQUIRE(missing_data_index >= 0);
            const uint64_t logical_lba = geometry.logical_lba(
                stripe, static_cast<uint32_t>(missing_data_index), q);
            std::memcpy(wanted.data(),
                        expected.data() + logical_lba * block_size, block_size);
        }
        REQUIRE(actual == wanted);
    }

    Bytes post_rebuild = pattern_block(424242, block_size);
    const uint64_t post_lba = cfg.logical_block_count() - 1;
    harness.array->writeBlock(post_lba, post_rebuild);
    overwrite_golden_block(expected, cfg, post_lba, post_rebuild);
    require_volume_matches(*harness.array, expected);
}

void test_random_crash_sequences() {
    RaidConfig cfg;
    cfg.stripe_count = 6;
    std::mt19937_64 rng(0xC0FFEE1234ULL);
    constexpr int sequence_count = 80;
    constexpr int writes_per_sequence = 6;

    for (int sequence = 0; sequence < sequence_count; ++sequence) {
        Harness harness(30000 + static_cast<uint64_t>(sequence) * 101, cfg);
        Bytes expected = harness.golden;

        auto reopen = [&]() {
            harness.array.reset();
            harness.array = std::make_unique<Raid5Array>(
                harness.cfg, harness.disks, harness.journal, &harness.crash);
        };

        for (int write_index = 0; write_index < writes_per_sequence; ++write_index) {
            const bool full_stripe = (rng() % 4 == 0);
            uint64_t base_lba = 0;
            Bytes payload;
            std::size_t planned_writes = 2;

            if (full_stripe) {
                const uint64_t stripe = rng() % cfg.stripe_count;
                base_lba = stripe * cfg.data_members;
                payload.resize(static_cast<std::size_t>(cfg.data_members) *
                               cfg.block_size);
                for (uint32_t i = 0; i < cfg.data_members; ++i) {
                    Bytes block = pattern_block(rng(), cfg.block_size);
                    std::memcpy(payload.data() + i * cfg.block_size,
                                block.data(), cfg.block_size);
                }
                planned_writes = cfg.data_members + 1;
            } else {
                base_lba = rng() % cfg.logical_block_count();
                payload = pattern_block(rng(), cfg.block_size);
            }

            const int stage = static_cast<int>(rng() % 10);
            const uint64_t member_index = rng() % planned_writes;
            CrashPlan plan;
            bool journal_committed = true;

            switch (stage) {
                case 0:
                    plan = boundary_plan(CrashPoint::BeforeJournalAppend,
                                         CrashPlan{}.detail);
                    journal_committed = false;
                    break;
                case 1:
                    plan = partial_plan(CrashPoint::JournalAppendPartial, 1, rng());
                    journal_committed = false;
                    break;
                case 2:
                    plan = boundary_plan(CrashPoint::JournalAppendCommitted,
                                         CrashPlan{}.detail);
                    break;
                case 3:
                    plan = boundary_plan(CrashPoint::BeforeMemberWrite,
                                         member_index);
                    break;
                case 4:
                    plan = partial_plan(CrashPoint::MemberBlockPartial,
                                        member_index + 1, rng());
                    break;
                case 5:
                    plan = boundary_plan(CrashPoint::AfterMemberWrite,
                                         member_index);
                    break;
                case 6:
                    plan = boundary_plan(CrashPoint::AllMembersWritten,
                                         CrashPlan{}.detail);
                    break;
                case 7:
                    plan = boundary_plan(CrashPoint::BeforeCheckpoint,
                                         CrashPlan{}.detail);
                    break;
                case 8:
                    plan = partial_plan(CrashPoint::CheckpointPartial, 1, rng());
                    break;
                default:
                    plan = boundary_plan(CrashPoint::CheckpointCommitted,
                                         CrashPlan{}.detail);
                    break;
            }

            harness.arm(plan);
            bool crashed = false;
            try {
                if (full_stripe) {
                    harness.array->writeBlocks(base_lba, payload, true);
                } else {
                    harness.array->writeBlock(base_lba, payload);
                }
            } catch (const PowerLoss&) {
                crashed = true;
            }
            REQUIRE(crashed);
            harness.clear_crash();

            if (journal_committed) {
                if (full_stripe) {
                    std::memcpy(expected.data() +
                                    base_lba * cfg.block_size,
                                payload.data(), payload.size());
                } else {
                    overwrite_golden_block(expected, cfg, base_lba, payload);
                }
            }

            reopen();
            require_volume_matches(*harness.array, expected);
            verify_raid_parity(harness);
        }

        require_volume_matches(*harness.array, expected);
        verify_raid_parity(harness);
    }
    std::cout << "  random sequence fuzz executed " << sequence_count
              << " sequences / " << sequence_count * writes_per_sequence
              << " injected crashes\n";
}

void test_journal_frame_rejects_truncated_tail() {
    MemoryJournal journal;
    JournalRecord record;
    record.stripe = 3;
    record.strategy = static_cast<uint32_t>(WriteStrategy::ReadModifyWrite);
    record.block_size = 512;
    record.data_members = 3;
    record.member_count = 4;
    record.parity_digest = 0x12345678U;
    JournalWrite write;
    write.member = 1;
    write.lba = 9;
    write.kind = JournalWriteKind::Data;
    write.old_image.assign(512, 0x11);
    write.new_image.assign(512, 0x22);
    record.writes.push_back(write);

    const uint64_t sequence = journal.append_record(record);
    REQUIRE(sequence == 1);
    JournalRecovery recovery = journal.scan();
    REQUIRE(recovery.records.size() == 1);
    REQUIRE(recovery.records[0].writes[0].new_image[0] == 0x22);

    std::vector<uint8_t> raw = journal.raw_log();
    REQUIRE(raw.size() > 32);
    raw.resize(raw.size() - 37);
    JournalRecovery truncated = journal_codec::decode_log(raw);
    REQUIRE(truncated.records.empty());
    REQUIRE(truncated.ignored_tail_bytes > 0);
}

}  // namespace

int main() {
    run_test("strategy selection and stripe coalescing",
             test_strategy_and_cache_coalescing);
    run_test("multi-block chunk geometry rebuild", test_multi_block_chunks);
    run_test("concurrent same-stripe cache state machine",
             test_concurrent_same_stripe_cache);
    run_test("arbitrary power-loss crash matrix", test_power_loss_matrix);
    run_test("random multi-write crash sequence fuzz",
             test_random_crash_sequences);
    run_test("degraded writes, reads, and full rebuild byte compare",
             test_degraded_write_read_and_full_rebuild);
    run_test("crash during degraded write followed by rebuild",
             test_crash_during_degraded_write_then_rebuild);
    run_test("journal truncation and codec recovery",
             test_journal_frame_rejects_truncated_tail);

    std::cout << "\n" << g_passed << " test groups passed, " << g_failed
              << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
