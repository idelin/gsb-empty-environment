#include "ipsec_replay/esn.hpp"
#include "ipsec_replay/replay_window.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

int g_test_failures = 0;

#define CHECK(condition)                                                         \
    do {                                                                         \
        if (!(condition)) {                                                      \
            ++g_test_failures;                                                   \
            std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ':'    \
                      << __LINE__ << '\n';                                        \
        }                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                \
    do {                                                                         \
        const auto check_actual = (actual);                                      \
        const auto check_expected = (expected);                                  \
        if (!(check_actual == check_expected)) {                               \
            ++g_test_failures;                                                   \
            std::cerr << "CHECK_EQ failed: " #actual " == " #expected " ("        \
                      << check_actual << " != " << check_expected << ") at "       \
                      << __FILE__ << ':' << __LINE__ << '\n';                     \
        }                                                                        \
    } while (0)

uint64_t splitmix64(uint64_t value) {
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

constexpr uint64_t kAuthKey = UINT64_C(0x517cc1b727220a95);

uint64_t mock_authenticator_tag(uint64_t full_sequence) {
    return splitmix64(full_sequence ^ kAuthKey);
}

bool mock_authenticate(uint64_t full_sequence, uint64_t tag) {
    return tag == mock_authenticator_tag(full_sequence);
}

void test_basic_two_phase_and_replay() {
    ipsec_replay::ReplayWindow window(64);

    ipsec_replay::CheckResult first = window.Check(1);
    CHECK(first.accepted());
    CHECK_EQ(first.sequence, 1ULL);

    ipsec_replay::CommitResult first_commit = window.Commit(first);
    CHECK(first_commit.committed);
    CHECK(first_commit.advanced);
    CHECK_EQ(window.highest(), 1ULL);

    ipsec_replay::CheckResult first_replay = window.Check(1);
    CHECK(first_replay.status == ipsec_replay::ReplayStatus::Replay);
    ipsec_replay::CommitResult replay_commit = window.Commit(first_replay);
    CHECK(!replay_commit.committed);
    CHECK(replay_commit.status == ipsec_replay::ReplayStatus::Replay);

    CHECK(window.Check(3).accepted());
    ipsec_replay::CommitResult high_commit = window.Commit(3);
    CHECK(high_commit.committed);
    CHECK(high_commit.advanced);
    CHECK_EQ(window.highest(), 3ULL);

    ipsec_replay::CheckResult reordered = window.Check(2);
    CHECK(reordered.accepted());
    ipsec_replay::CommitResult late_commit = window.Commit(reordered);
    CHECK(late_commit.committed);
    CHECK(!late_commit.advanced);

    CHECK(window.Check(2).status == ipsec_replay::ReplayStatus::Replay);
    CHECK(window.Check(1).status == ipsec_replay::ReplayStatus::Replay);
    CHECK(window.Check(0).accepted());

    ipsec_replay::CheckResult stale_ticket;
    stale_ticket.status = ipsec_replay::ReplayStatus::TooOld;
    stale_ticket.sequence = 999;
    ipsec_replay::CommitResult rejected_ticket = window.Commit(stale_ticket);
    CHECK(!rejected_ticket.committed);
    CHECK(rejected_ticket.status == ipsec_replay::ReplayStatus::TooOld);

    bool threw_invalid_width = false;
    try {
        ipsec_replay::ReplayBitmap invalid(32);
        (void)invalid;
    } catch (const std::invalid_argument&) {
        threw_invalid_width = true;
    }
    CHECK(threw_invalid_width);

    threw_invalid_width = false;
    try {
        ipsec_replay::EsnReplayWindow invalid_esn(100000);
        (void)invalid_esn;
    } catch (const std::invalid_argument&) {
        threw_invalid_width = true;
    }
    CHECK(threw_invalid_width);
}

void test_configurable_widths_and_sequential_wrapping() {
    const uint32_t widths[] = {64U, 65U, 127U, 128U, 129U,
                               1024U, 4096U, 65536U};

    for (uint32_t width : widths) {
        ipsec_replay::ReplayBitmap window(width);
        const uint64_t head = static_cast<uint64_t>(width) * 3U + 17U;

        for (uint64_t sequence = 1; sequence <= head; ++sequence) {
            ipsec_replay::CheckResult check = window.check(sequence);
            if (!check.accepted()) {
                std::cerr << "width=" << width << " sequence=" << sequence
                          << " unexpected status "
                          << static_cast<unsigned>(check.status) << '\n';
            }
            CHECK(check.accepted());

            ipsec_replay::CommitResult commit = window.commit(sequence);
            if (!commit.committed) {
                std::cerr << "width=" << width << " sequence=" << sequence
                          << " commit failed status "
                          << static_cast<unsigned>(commit.status) << '\n';
            }
            CHECK(commit.committed);
        }

        const uint64_t first_in_window =
            head - static_cast<uint64_t>(width) + 1U;
        for (uint64_t sequence = first_in_window; sequence <= head;
             ++sequence) {
            CHECK(window.check(sequence).status ==
                  ipsec_replay::ReplayStatus::Replay);
        }

        CHECK(window.check(head - static_cast<uint64_t>(width)).status ==
              ipsec_replay::ReplayStatus::TooOld);
        CHECK(window.check(0).status ==
              ipsec_replay::ReplayStatus::TooOld);
    }
}

void test_large_jump_and_word_block_clear() {
    ipsec_replay::ReplayBitmap window(64);
    for (uint64_t sequence = 1; sequence <= 64; ++sequence) {
        CHECK(window.commit(sequence).committed);
    }

    const uint64_t large_jump = UINT64_C(1) << 40;
    CHECK(window.check(large_jump).accepted());
    ipsec_replay::CommitResult jumped = window.commit(large_jump);
    CHECK(jumped.committed);
    CHECK(jumped.advanced);

    const size_t target_word =
        static_cast<size_t>((large_jump >> 6) % window.word_count());
    const uint64_t target_mask =
        UINT64_C(1) << (large_jump & UINT64_C(63));
    const std::vector<uint64_t>& words = window.words();

    CHECK_EQ(words.size(), window.word_count());
    for (size_t index = 0; index < words.size(); ++index) {
        if (index == target_word) {
            CHECK_EQ(words[index], target_mask);
        } else {
            CHECK_EQ(words[index], 0ULL);
        }
    }

    CHECK(window.check(64).status == ipsec_replay::ReplayStatus::TooOld);
    CHECK(window.check(1).status == ipsec_replay::ReplayStatus::TooOld);
    CHECK(window.check(large_jump).status ==
          ipsec_replay::ReplayStatus::Replay);

    ipsec_replay::ReplayWindow block_window(1024);
    CHECK(block_window.Commit(0).committed);
    ipsec_replay::CommitResult crossed_blocks =
        block_window.Commit(900);
    CHECK(crossed_blocks.committed);
    CHECK(crossed_blocks.advanced);

    const std::vector<uint64_t> snapshot =
        block_window.bitmap_snapshot();
    CHECK_EQ(snapshot.size(), 17ULL);
    CHECK_EQ(snapshot[0], 1ULL);
    CHECK_EQ(snapshot[1], 0ULL);
    CHECK_EQ(snapshot[13], 0ULL);
    CHECK_EQ(snapshot[14], UINT64_C(16));
    CHECK_EQ(snapshot[15], 0ULL);
    CHECK_EQ(snapshot[16], 0ULL);
}

void test_esn_appendix_a_boundary_estimation() {
    ipsec_replay::EsnInference near_max_same_high =
        ipsec_replay::InferEsn(0xFFFFFFF5U, 0U, 0xFFFFFFF0U, 64U);
    CHECK(!near_max_same_high.case_b);
    CHECK_EQ(near_max_same_high.lower_low, 0xFFFFFFB1U);
    CHECK_EQ(near_max_same_high.high, 0U);
    CHECK_EQ(near_max_same_high.high_shift, 0);
    CHECK_EQ(near_max_same_high.sequence, 0x00000000FFFFFFF5ULL);

    ipsec_replay::EsnInference wrapped_to_next_high =
        ipsec_replay::InferEsn(0x00000002U, 0U, 0xFFFFFFF0U, 64U);
    CHECK(!wrapped_to_next_high.case_b);
    CHECK_EQ(wrapped_to_next_high.high, 1U);
    CHECK_EQ(wrapped_to_next_high.high_shift, 1);
    CHECK_EQ(wrapped_to_next_high.sequence, 0x0000000100000002ULL);

    ipsec_replay::EsnInference post_wrap_old_subspace =
        ipsec_replay::InferEsn(0xFFFFFFF5U, 1U, 2U, 64U);
    CHECK(post_wrap_old_subspace.case_b);
    CHECK_EQ(post_wrap_old_subspace.lower_low, 0xFFFFFFC3U);
    CHECK_EQ(post_wrap_old_subspace.high, 0U);
    CHECK_EQ(post_wrap_old_subspace.high_shift, -1);
    CHECK_EQ(post_wrap_old_subspace.sequence, 0x00000000FFFFFFF5ULL);

    ipsec_replay::EsnInference post_wrap_current_subspace =
        ipsec_replay::InferEsn(0x00000002U, 1U, 2U, 64U);
    CHECK(post_wrap_current_subspace.case_b);
    CHECK_EQ(post_wrap_current_subspace.high, 1U);
    CHECK_EQ(post_wrap_current_subspace.high_shift, 0);
    CHECK_EQ(post_wrap_current_subspace.sequence, 0x0000000100000002ULL);

    ipsec_replay::EsnInference exact_lower_boundary =
        ipsec_replay::InferEsn(0xFFFFFFC1U, 1U, 0U, 64U);
    CHECK(exact_lower_boundary.case_b);
    CHECK_EQ(exact_lower_boundary.lower_low, 0xFFFFFFC1U);
    CHECK_EQ(exact_lower_boundary.high, 0U);
    CHECK_EQ(exact_lower_boundary.sequence, 0x00000000FFFFFFC1ULL);

    ipsec_replay::EsnInference low_zero_in_new_high =
        ipsec_replay::InferEsn(0x00000000U, 1U, 0U, 64U);
    CHECK_EQ(low_zero_in_new_high.sequence, 0x0000000100000000ULL);

    ipsec_replay::EsnInference zero_sequence =
        ipsec_replay::InferEsn(0U, 0U, 0U, 64U);
    CHECK_EQ(zero_sequence.sequence, 0ULL);

    ipsec_replay::EsnInference max_sequence =
        ipsec_replay::InferEsn(0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFEU, 64U);
    CHECK_EQ(max_sequence.sequence, UINT64_MAX);

    ipsec_replay::EsnInference wide_case_a =
        ipsec_replay::InferEsn(0xFFFE0001U, 7U, 0xFFFF0000U, 65536U);
    CHECK(!wide_case_a.case_b);
    CHECK_EQ(wide_case_a.lower_low, 0xFFFE0001U);
    CHECK_EQ(wide_case_a.high, 7U);
    CHECK_EQ(wide_case_a.sequence, 0x00000007FFFE0001ULL);

    ipsec_replay::EsnInference wide_case_b =
        ipsec_replay::InferEsn(0xFFFF0100U, 9U, 100U, 65536U);
    CHECK(wide_case_b.case_b);
    CHECK_EQ(wide_case_b.lower_low, 0xFFFF0065U);
    CHECK_EQ(wide_case_b.high, 8U);
    CHECK_EQ(wide_case_b.sequence, 0x00000008FFFF0100ULL);

    ipsec_replay::EsnReplayWindow esn(64);
    esn.reset(0x0000000100000000ULL);

    ipsec_replay::EsnCheckResult boundary_zero = esn.CheckLow(0x00000000U);
    CHECK(boundary_zero.accepted());
    CHECK_EQ(boundary_zero.inference.sequence, 0x0000000100000000ULL);
    CHECK(esn.Commit(boundary_zero).committed);

    ipsec_replay::EsnCheckResult old_subspace_packet =
        esn.CheckLow(0xFFFFFFF5U);
    CHECK(old_subspace_packet.accepted());
    CHECK_EQ(old_subspace_packet.inference.sequence,
             0x00000000FFFFFFF5ULL);
    CHECK(esn.Commit(old_subspace_packet).committed);

    ipsec_replay::EsnCheckResult new_subspace_packet =
        esn.CheckLow(0x00000002U);
    CHECK(new_subspace_packet.accepted());
    CHECK_EQ(new_subspace_packet.inference.sequence,
             0x0000000100000002ULL);
    ipsec_replay::CommitResult new_subspace_commit =
        esn.Commit(new_subspace_packet);
    CHECK(new_subspace_commit.committed);
    CHECK(new_subspace_commit.advanced);

    ipsec_replay::EsnCheckResult late_old_boundary =
        esn.CheckLow(0xFFFFFFF0U);
    CHECK(late_old_boundary.accepted());
    CHECK_EQ(late_old_boundary.inference.sequence,
             0x00000000FFFFFFF0ULL);
    CHECK(esn.Commit(late_old_boundary).committed);

    CHECK(esn.CheckLow(0xFFFFFFF5U).status ==
          ipsec_replay::EsnStatus::Replay);
    CHECK(esn.CheckLow(0x00000002U).status ==
          ipsec_replay::EsnStatus::Replay);
    CHECK(esn.CheckLow(0x00000000U).status ==
          ipsec_replay::EsnStatus::Replay);
    CHECK(esn.CheckLow(0xFFFFFFF0U).status ==
          ipsec_replay::EsnStatus::Replay);

    ipsec_replay::EsnReplayWindow fresh(64);
    ipsec_replay::EsnCheckResult zero_packet = fresh.CheckLow(0U);
    CHECK(zero_packet.status == ipsec_replay::EsnStatus::InvalidSequence);
    CHECK(!zero_packet.accepted());
    CHECK_EQ(fresh.highest(), 0ULL);
    CHECK(fresh.Commit(0).status ==
          ipsec_replay::ReplayStatus::InvalidSequence);

    ipsec_replay::EsnReplayWindow overflow_window(64);
    overflow_window.reset(UINT64_MAX - 1U);
    ipsec_replay::EsnCheckResult max_packet =
        overflow_window.CheckLow(0xFFFFFFFFU);
    CHECK(max_packet.status == ipsec_replay::EsnStatus::InvalidSequence);
    CHECK_EQ(max_packet.inference.sequence, UINT64_MAX);
    CHECK_EQ(overflow_window.highest(), UINT64_MAX - 1U);
    CHECK(overflow_window.Commit(UINT64_MAX).status ==
          ipsec_replay::ReplayStatus::InvalidSequence);
}

void test_authentication_failure_does_not_pollute_window() {
    ipsec_replay::EsnReplayWindow esn(1024);
    esn.reset(4096);

    const std::vector<uint64_t> before = esn.bitmap_snapshot();
    const uint32_t forged_low = 0x00000001U;
    ipsec_replay::EsnCheckResult forged = esn.CheckLow(forged_low);
    CHECK(forged.accepted());
    CHECK_EQ(forged.inference.sequence, 0x0000000100000001ULL);

    const uint64_t forged_tag = 0U;
    CHECK(!mock_authenticate(forged.inference.sequence, forged_tag));

    const std::vector<uint64_t> after_failed_auth =
        esn.bitmap_snapshot();
    CHECK(before == after_failed_auth);
    CHECK_EQ(esn.highest(), 4096ULL);

    ipsec_replay::EsnCheckResult forged_again = esn.CheckLow(forged_low);
    CHECK(forged_again.accepted());
    CHECK_EQ(esn.highest(), 4096ULL);

    const uint32_t legitimate_low = 4100U;
    ipsec_replay::EsnCheckResult legitimate =
        esn.CheckLow(legitimate_low);
    CHECK(legitimate.accepted());
    CHECK_EQ(legitimate.inference.sequence, 4100ULL);

    const uint64_t valid_tag =
        mock_authenticator_tag(legitimate.inference.sequence);
    CHECK(mock_authenticate(legitimate.inference.sequence, valid_tag));

    ipsec_replay::CommitResult commit = esn.Commit(legitimate);
    CHECK(commit.committed);
    CHECK(commit.advanced);
    CHECK_EQ(esn.highest(), 4100ULL);

    const std::vector<uint64_t> after_commit = esn.bitmap_snapshot();
    CHECK(after_commit != before);
    CHECK(esn.CheckLow(legitimate_low).status ==
          ipsec_replay::EsnStatus::Replay);
}

void test_concurrent_unique_check_and_commit() {
    constexpr uint32_t window_bits = 4096U;
    ipsec_replay::ReplayWindow window(window_bits);
    constexpr int thread_count = 8;
    constexpr uint64_t per_thread = 512U;
    std::atomic<uint64_t> committed_count{0};
    std::vector<std::thread> workers;

    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&, thread]() {
            for (uint64_t index = 0; index < per_thread; ++index) {
                const uint64_t sequence =
                    static_cast<uint64_t>(thread) * per_thread + index + 1U;
                ipsec_replay::CheckResult check = window.Check(sequence);
                if (!check.accepted()) {
                    std::cerr << "concurrent check rejected unique seq "
                              << sequence << " status "
                              << static_cast<unsigned>(check.status) << '\n';
                }
                CHECK(check.accepted());

                ipsec_replay::CommitResult commit = window.Commit(sequence);
                if (commit.committed) {
                    committed_count.fetch_add(1U,
                                              std::memory_order_relaxed);
                }
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    CHECK_EQ(committed_count.load(std::memory_order_relaxed), 4096ULL);
    for (uint64_t sequence = 1; sequence <= 4096; ++sequence) {
        CHECK(window.Check(sequence).status ==
              ipsec_replay::ReplayStatus::Replay);
    }
    CHECK(window.Check(0).status == ipsec_replay::ReplayStatus::TooOld);
}

void test_concurrent_duplicate_commits_have_one_winner() {
    constexpr uint32_t window_bits = 256U;
    constexpr int thread_count = 16;
    constexpr uint64_t sequence_count = 256U;
    ipsec_replay::ReplayWindow window(window_bits);
    std::atomic<bool> start{false};
    std::atomic<uint64_t> successful_commits{0};
    std::vector<std::thread> workers;

    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&]() {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            for (uint64_t sequence = 1; sequence <= sequence_count;
                 ++sequence) {
                ipsec_replay::CheckResult check = window.Check(sequence);
                if (!check.accepted()) {
                    continue;
                }
                ipsec_replay::CommitResult commit = window.Commit(sequence);
                if (commit.committed) {
                    successful_commits.fetch_add(
                        1U, std::memory_order_relaxed);
                }
            }
        });
    }

    start.store(true, std::memory_order_release);
    for (std::thread& worker : workers) {
        worker.join();
    }

    CHECK_EQ(successful_commits.load(std::memory_order_relaxed),
             sequence_count);
    for (uint64_t sequence = 1; sequence <= sequence_count; ++sequence) {
        CHECK(window.Check(sequence).status ==
              ipsec_replay::ReplayStatus::Replay);
    }
}

void test_concurrent_readers_and_writers() {
    ipsec_replay::ReplayWindow window(1024);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> read_count{0};
    std::vector<std::thread> readers;

    for (int reader = 0; reader < 4; ++reader) {
        readers.emplace_back([&, reader]() {
            std::mt19937_64 rng(
                UINT64_C(0x123456789abcdef0) +
                static_cast<uint64_t>(reader) * UINT64_C(0x9e3779b9));
            while (!stop.load(std::memory_order_relaxed)) {
                const uint64_t sequence = 1U + (rng() % 4096U);
                (void)window.Check(sequence);
                read_count.fetch_add(1U, std::memory_order_relaxed);
                std::this_thread::yield();
            }
        });
    }

    std::vector<std::thread> writers;
    for (int writer = 0; writer < 4; ++writer) {
        writers.emplace_back([&, writer]() {
            for (uint64_t index = 0; index < 1024U; ++index) {
                const uint64_t sequence =
                    static_cast<uint64_t>(writer) * 1024U + index + 1U;
                (void)window.Commit(sequence);
            }
        });
    }

    for (std::thread& writer : writers) {
        writer.join();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    stop.store(true, std::memory_order_release);
    for (std::thread& reader : readers) {
        reader.join();
    }

    CHECK(read_count.load(std::memory_order_relaxed) > 0U);
}

void test_concurrent_esn_boundary_workers() {
    constexpr uint32_t window_bits = 1024U;
    constexpr int thread_count = 8;
    constexpr uint64_t per_thread = 128U;
    constexpr uint64_t sequence_count =
        static_cast<uint64_t>(thread_count) * per_thread;
    const uint64_t base = UINT64_C(0x00000001000003e8); // High=1, Low=1000

    ipsec_replay::EsnReplayWindow esn(window_bits);
    esn.reset(base);

    std::atomic<uint64_t> committed_count{0};
    std::vector<std::thread> workers;

    for (int thread = 0; thread < thread_count; ++thread) {
        workers.emplace_back([&, thread]() {
            for (uint64_t index = 0; index < per_thread; ++index) {
                const uint64_t full_sequence =
                    base + static_cast<uint64_t>(thread) * per_thread +
                    index;
                const uint32_t low =
                    static_cast<uint32_t>(full_sequence &
                                           UINT64_C(0xFFFFFFFF));

                ipsec_replay::EsnCheckResult check = esn.CheckLow(low);
                CHECK(check.accepted());
                CHECK_EQ(check.inference.sequence, full_sequence);

                ipsec_replay::CommitResult commit = esn.Commit(check);
                if (commit.committed) {
                    committed_count.fetch_add(1U,
                                              std::memory_order_relaxed);
                }
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    CHECK_EQ(committed_count.load(std::memory_order_relaxed),
             sequence_count);
    CHECK_EQ(esn.highest(), base + sequence_count - 1U);

    for (uint64_t offset = 0; offset < sequence_count; ++offset) {
        const uint64_t full_sequence = base + offset;
        const uint32_t low =
            static_cast<uint32_t>(full_sequence & UINT64_C(0xFFFFFFFF));
        CHECK(esn.CheckLow(low).status ==
              ipsec_replay::EsnStatus::Replay);
    }
}

void test_randomized_bitmap_against_reference_model() {
    const uint32_t widths[] = {64U, 65U, 127U, 128U, 129U, 1024U};
    std::mt19937_64 rng(UINT64_C(0x7a11c0de5eed1234));

    for (uint32_t width : widths) {
        ipsec_replay::ReplayBitmap window(width);
        std::unordered_set<uint64_t> committed;
        uint64_t model_highest = 0;
        constexpr uint64_t iterations = 30000U;

        for (uint64_t iteration = 0; iteration < iterations; ++iteration) {
            uint64_t sequence;
            const uint64_t choice = rng() % 10U;
            if (choice < 4U || model_highest == 0) {
                const uint64_t jump = rng() % (static_cast<uint64_t>(width) * 4U + 1U);
                sequence = model_highest + jump;
            } else if (choice < 8U) {
                const uint64_t back = rng() % (static_cast<uint64_t>(width) + 16U);
                sequence = model_highest > back ? model_highest - back : 0;
            } else if (!committed.empty()) {
                sequence = *committed.begin();
            } else {
                sequence = rng() % (static_cast<uint64_t>(width) + 1U);
            }

            ipsec_replay::ReplayStatus expected_check;
            if (sequence > model_highest) {
                expected_check = ipsec_replay::ReplayStatus::Accept;
            } else if (model_highest - sequence >= width) {
                expected_check = ipsec_replay::ReplayStatus::TooOld;
            } else if (committed.find(sequence) != committed.end()) {
                expected_check = ipsec_replay::ReplayStatus::Replay;
            } else {
                expected_check = ipsec_replay::ReplayStatus::Accept;
            }

            ipsec_replay::CheckResult actual_check = window.check(sequence);
            if (actual_check.status != expected_check) {
                std::cerr << "model mismatch width=" << width
                          << " iteration=" << iteration
                          << " sequence=" << sequence
                          << " highest=" << model_highest
                          << " expected=" << static_cast<unsigned>(expected_check)
                          << " actual=" << static_cast<unsigned>(actual_check.status)
                          << '\n';
            }
            CHECK(actual_check.status == expected_check);

            ipsec_replay::CommitResult actual_commit = window.commit(sequence);
            const bool expected_committed =
                expected_check == ipsec_replay::ReplayStatus::Accept;
            CHECK_EQ(actual_commit.committed, expected_committed);

            if (expected_committed) {
                const bool expected_advanced = sequence > model_highest;
                CHECK_EQ(actual_commit.advanced, expected_advanced);
                committed.insert(sequence);
                if (expected_advanced) {
                    model_highest = sequence;
                }
            } else {
                CHECK(!actual_commit.advanced);
            }
        }
    }
}

void run_test(const char* name, void (*test)()) {
    std::cout << "[ RUN      ] " << name << '\n';
    const int before = g_test_failures;
    test();
    if (g_test_failures == before) {
        std::cout << "[       OK ] " << name << '\n';
    } else {
        std::cout << "[  FAILED  ] " << name << '\n';
    }
}

} // namespace

int main() {
    run_test("basic_two_phase_and_replay", test_basic_two_phase_and_replay);
    run_test("configurable_widths_and_sequential_wrapping",
             test_configurable_widths_and_sequential_wrapping);
    run_test("large_jump_and_word_block_clear",
             test_large_jump_and_word_block_clear);
    run_test("esn_appendix_a_boundary_estimation",
             test_esn_appendix_a_boundary_estimation);
    run_test("authentication_failure_does_not_pollute_window",
             test_authentication_failure_does_not_pollute_window);
    run_test("concurrent_unique_check_and_commit",
             test_concurrent_unique_check_and_commit);
    run_test("concurrent_duplicate_commits_have_one_winner",
             test_concurrent_duplicate_commits_have_one_winner);
    run_test("concurrent_readers_and_writers",
             test_concurrent_readers_and_writers);
    run_test("concurrent_esn_boundary_workers",
             test_concurrent_esn_boundary_workers);
    run_test("randomized_bitmap_reference_model",
             test_randomized_bitmap_against_reference_model);

    if (g_test_failures != 0) {
        std::cerr << g_test_failures << " assertion(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
