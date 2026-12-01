#include "paged_kv/paged_kv_cache.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pkv = paged_kv;

namespace {

constexpr std::int32_t BLOCK_SIZE = 8;
constexpr std::int32_t NUM_BLOCKS = 64;
constexpr std::size_t MAX_ACTOR_TOKENS = 56;
constexpr std::size_t MAX_ACTORS = 36;
constexpr std::size_t MAX_RUNNING_ACTORS = 12;

void check_true(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "Stress check failed: " << expression << " at line " << line << '\n';
        std::abort();
    }
}

#define STRESS_CHECK(condition) check_true(static_cast<bool>(condition), #condition, __LINE__)

void check_audit(const pkv::PagedKVCache& cache) {
    const pkv::AccountingReport report = cache.audit();
    if (!report.balanced) {
        std::cerr << "Stress accounting audit failed with " << report.errors.size()
                  << " errors:\n";
        for (const std::string& error : report.errors) {
            std::cerr << "  - " << error << '\n';
        }
        std::abort();
    }
}

pkv::Config stress_config() {
    pkv::Config config;
    config.block_size = BLOCK_SIZE;
    config.num_blocks = NUM_BLOCKS;
    config.preemption_strategy = pkv::PreemptionStrategy::SwapOut;
    config.enable_prefix_cache = true;
    return config;
}

void run_deterministic_cow_check() {
    pkv::PagedKVCache cache(stress_config());
    const std::vector<pkv::Token> base = {1, 2, 3, 4, 5, 6, 7, 8, 42};

    STRESS_CHECK(cache.create_sequence(1, base, 0).ok());
    STRESS_CHECK(cache.fork_sequence(1, 2).ok());
    STRESS_CHECK(cache.fork_sequence(1, 3).ok());
    STRESS_CHECK(cache.fork_sequence(1, 4).ok());

    const std::vector<pkv::Token> parent_writes = {101, 102, 103};
    const std::vector<pkv::Token> child_two_writes = {201, 202, 203};
    const std::vector<pkv::Token> child_three_writes = {301, 302, 303};
    const std::vector<pkv::Token> child_four_writes = {401, 402, 403};

    for (pkv::Token token : parent_writes) {
        STRESS_CHECK(cache.append_token(1, token).ok());
    }
    for (pkv::Token token : child_two_writes) {
        STRESS_CHECK(cache.append_token(2, token).ok());
    }
    for (pkv::Token token : child_three_writes) {
        STRESS_CHECK(cache.append_token(3, token).ok());
    }
    for (pkv::Token token : child_four_writes) {
        STRESS_CHECK(cache.append_token(4, token).ok());
    }

    STRESS_CHECK(cache.sequence_tokens(1).value() ==
                 (std::vector<pkv::Token>{1, 2, 3, 4, 5, 6, 7, 8, 42, 101, 102, 103}));
    STRESS_CHECK(cache.sequence_tokens(2).value() ==
                 (std::vector<pkv::Token>{1, 2, 3, 4, 5, 6, 7, 8, 42, 201, 202, 203}));
    STRESS_CHECK(cache.sequence_tokens(3).value() ==
                 (std::vector<pkv::Token>{1, 2, 3, 4, 5, 6, 7, 8, 42, 301, 302, 303}));
    STRESS_CHECK(cache.sequence_tokens(4).value() ==
                 (std::vector<pkv::Token>{1, 2, 3, 4, 5, 6, 7, 8, 42, 401, 402, 403}));
    check_audit(cache);
}

struct Actor {
    pkv::SequenceId id = pkv::INVALID_SEQUENCE_ID;
    std::int32_t priority = 0;
    std::vector<pkv::Token> tokens;
    bool suspended = false;
};

class StressRunner {
public:
    StressRunner(std::uint64_t seed, int iterations)
        : cache_(stress_config()),
          rng_(seed),
          rng_seed_(seed),
          iterations_(iterations),
          next_sequence_id_(1000) {
        for (int template_index = 0; template_index < 5; ++template_index) {
            std::vector<pkv::Token> prefix;
            for (int block_index = 0; block_index < 3; ++block_index) {
                for (int offset = 0; offset < BLOCK_SIZE; ++offset) {
                    prefix.push_back(static_cast<pkv::Token>(
                        1000 + template_index * 100 + block_index * 10 + offset));
                }
            }
            shared_templates_.push_back(std::move(prefix));
        }
    }

    int run() {
        run_deterministic_cow_check();

        for (int iteration = 0; iteration < iterations_; ++iteration) {
            synchronize_states();
            operate();
            check_audit(cache_);
        }

        synchronize_states();
        check_audit(cache_);

        const pkv::Stats stats = cache_.stats();
        const pkv::AccountingReport report = cache_.audit();
        const std::uint64_t hit_rate_permille =
            stats.prefix_lookups == 0
                ? 0
                : stats.prefix_hits * 1000ULL / stats.prefix_lookups;

        std::cout << "stress seed=" << rng_seed_ << " iterations=" << iterations_ << '\n';
        std::cout << "actors created=" << created_actors_
                  << " appends=" << appended_tokens_
                  << " forks=" << forked_actors_
                  << " explicit_preemptions=" << explicit_preemptions_
                  << " swaps=" << swap_ins_
                  << " aborts=" << aborted_actors_
                  << " explicit_evictions=" << explicit_evictions_ << '\n';
        std::cout << "prefix lookups=" << stats.prefix_lookups
                  << " hits=" << stats.prefix_hits
                  << " hit_rate_permille=" << hit_rate_permille << '\n';
        std::cout << "cache evictions=" << stats.cache_evictions
                  << " preemptions=" << stats.preemptions
                  << " swap-ins=" << stats.swap_ins
                  << " recomputations=" << stats.recomputations
                  << " CoW copies=" << stats.cow_copies << '\n';
        std::cout << "accounting total=" << report.total_blocks
                  << " free=" << report.free_blocks
                  << " active=" << report.active_blocks
                  << " cached=" << report.cached_blocks
                  << " logical_refs=" << report.logical_reference_sum
                  << " physical_refs=" << report.physical_reference_sum << '\n';
        std::cout << "operation failures=" << operation_failures_ << '\n';

        if (!report.balanced) {
            return 1;
        }
        if (stats.prefix_hits < 100) {
            std::cerr << "prefix hit count below stress threshold\n";
            return 1;
        }
        if (hit_rate_permille < 100) {
            std::cerr << "prefix hit rate below 10 percent\n";
            return 1;
        }
        if (stats.cache_evictions == 0 || stats.preemptions == 0) {
            std::cerr << "pressure paths were not exercised\n";
            return 1;
        }
        if (stats.cow_copies == 0) {
            std::cerr << "CoW copy path was not exercised\n";
            return 1;
        }

        std::cout << "randomized PagedAttention stress passed\n";
        return 0;
    }

private:
    std::int32_t random_int(std::int32_t low, std::int32_t high) {
        const std::uint64_t range =
            static_cast<std::uint64_t>(high - low + 1);
        return low + static_cast<std::int32_t>(rng_() % range);
    }

    pkv::Token random_token() {
        return static_cast<pkv::Token>(rng_() % 16U);
    }

    std::vector<pkv::SequenceId> running_ids() const {
        std::vector<pkv::SequenceId> ids;
        ids.reserve(actors_.size());
        for (const auto& entry : actors_) {
            if (!entry.second.suspended) {
                ids.push_back(entry.first);
            }
        }
        return ids;
    }

    std::vector<pkv::SequenceId> suspended_ids() const {
        std::vector<pkv::SequenceId> ids;
        ids.reserve(actors_.size());
        for (const auto& entry : actors_) {
            if (entry.second.suspended) {
                ids.push_back(entry.first);
            }
        }
        return ids;
    }

    void synchronize_states() {
        const std::vector<pkv::SequenceId> running = cache_.running_sequence_ids();
        const std::vector<pkv::SequenceId> suspended = cache_.suspended_sequence_ids();
        std::unordered_set<pkv::SequenceId> running_set(running.begin(), running.end());
        std::unordered_set<pkv::SequenceId> suspended_set(suspended.begin(), suspended.end());

        for (auto& entry : actors_) {
            Actor& actor = entry.second;
            if (running_set.find(actor.id) != running_set.end()) {
                actor.suspended = false;
            } else if (suspended_set.find(actor.id) != suspended_set.end()) {
                actor.suspended = true;
            } else {
                std::cerr << "tracked actor " << actor.id << " disappeared\n";
                std::abort();
            }
        }
    }

    void operate() {
        const std::vector<pkv::SequenceId> running = running_ids();
        const std::vector<pkv::SequenceId> suspended = suspended_ids();
        const std::uint64_t choice = rng_() % 100U;

        if (choice < 42U) {
            if (!append_operation(running)) {
                create_operation();
            }
        } else if (choice < 58U) {
            if (!create_operation()) {
                append_operation(running);
            }
        } else if (choice < 70U) {
            if (!fork_operation(running)) {
                append_operation(running);
            }
        } else if (choice < 80U) {
            if (!preempt_operation(running)) {
                create_operation();
            }
        } else if (choice < 90U) {
            if (!swap_operation(suspended)) {
                preempt_operation(running);
            }
        } else if (choice < 97U) {
            abort_operation();
        } else {
            maintenance_operation();
        }
    }

    bool create_operation() {
        if (actors_.size() >= MAX_ACTORS || running_ids().size() >= MAX_RUNNING_ACTORS) {
            return false;
        }

        const pkv::SequenceId id = next_sequence_id_++;
        const std::int32_t priority = random_int(-2, 2);
        std::vector<pkv::Token> prompt =
            shared_templates_[static_cast<std::size_t>(rng_() % shared_templates_.size())];
        const int tail_length = random_int(0, 15);
        for (int index = 0; index < tail_length; ++index) {
            prompt.push_back(random_token());
        }

        const pkv::Status status = cache_.create_sequence(id, prompt, priority);
        if (!status.ok()) {
            ++operation_failures_;
            std::cerr << "create_sequence failed: " << status.message << '\n';
            return false;
        }

        actors_.emplace(id, Actor{id, priority, std::move(prompt), false});
        ++created_actors_;
        return true;
    }

    bool append_operation(const std::vector<pkv::SequenceId>& candidates) {
        std::vector<pkv::SequenceId> eligible;
        eligible.reserve(candidates.size());
        for (pkv::SequenceId id : candidates) {
            const auto actor_iterator = actors_.find(id);
            if (actor_iterator != actors_.end() &&
                actor_iterator->second.tokens.size() < MAX_ACTOR_TOKENS) {
                eligible.push_back(id);
            }
        }
        if (eligible.empty()) {
            return false;
        }

        const pkv::SequenceId id =
            eligible[static_cast<std::size_t>(rng_() % eligible.size())];
        const int write_count = random_int(1, 4);
        for (int write_index = 0; write_index < write_count; ++write_index) {
            Actor& actor = actors_.at(id);
            if (actor.tokens.size() >= MAX_ACTOR_TOKENS) {
                break;
            }

            const pkv::Token token = random_token();
            const pkv::Status status = cache_.append_token(id, token);
            if (!status.ok()) {
                ++operation_failures_;
                std::cerr << "append_token failed for " << id << ": "
                          << status.message << '\n';
                break;
            }
            actor.tokens.push_back(token);
            ++appended_tokens_;
            check_audit(cache_);
        }
        return true;
    }

    bool fork_operation(const std::vector<pkv::SequenceId>& candidates) {
        if (candidates.empty() || actors_.size() >= MAX_ACTORS) {
            return false;
        }

        const pkv::SequenceId parent_id =
            candidates[static_cast<std::size_t>(rng_() % candidates.size())];
        const Actor& parent = actors_.at(parent_id);
        const std::vector<pkv::Token> parent_tokens = parent.tokens;
        const pkv::SequenceId child_id = next_sequence_id_++;
        const std::int32_t child_priority = random_int(-2, 2);

        const pkv::Status status =
            cache_.fork_sequence(parent_id, child_id, child_priority);
        if (!status.ok()) {
            ++operation_failures_;
            std::cerr << "fork_sequence failed: " << status.message << '\n';
            return false;
        }

        actors_.emplace(child_id, Actor{child_id, child_priority, parent_tokens, false});
        ++forked_actors_;

        const int divergent_writes = random_int(1, 3);
        for (int index = 0; index < divergent_writes; ++index) {
            Actor& child = actors_.at(child_id);
            if (child.tokens.size() >= MAX_ACTOR_TOKENS) {
                break;
            }
            const pkv::Token marker = static_cast<pkv::Token>(
                20000 + (child_id % 1000) * 37 + index);
            const pkv::Status write_status = cache_.append_token(child_id, marker);
            if (!write_status.ok()) {
                ++operation_failures_;
                break;
            }
            child.tokens.push_back(marker);
            ++appended_tokens_;
            check_audit(cache_);
        }
        return true;
    }

    bool preempt_operation(const std::vector<pkv::SequenceId>& candidates) {
        if (candidates.empty()) {
            return false;
        }

        const pkv::SequenceId id =
            candidates[static_cast<std::size_t>(rng_() % candidates.size())];
        const pkv::PreemptionStrategy strategy =
            (rng_() & 1U) == 0U ? pkv::PreemptionStrategy::SwapOut
                                : pkv::PreemptionStrategy::Recompute;
        const pkv::Status status = cache_.preempt_sequence(id, strategy);
        if (!status.ok()) {
            ++operation_failures_;
            return false;
        }

        actors_.at(id).suspended = true;
        ++explicit_preemptions_;
        return true;
    }

    bool swap_operation(const std::vector<pkv::SequenceId>& candidates) {
        if (candidates.empty()) {
            return false;
        }

        const pkv::SequenceId id =
            candidates[static_cast<std::size_t>(rng_() % candidates.size())];
        const pkv::Status status = cache_.swap_in_sequence(id);
        if (!status.ok()) {
            ++operation_failures_;
            std::cerr << "swap_in failed for " << id << ": " << status.message << '\n';
            return false;
        }

        actors_.at(id).suspended = false;
        ++swap_ins_;
        return true;
    }

    void abort_operation() {
        if (actors_.empty()) {
            create_operation();
            return;
        }

        const auto entry = actors_.begin();
        const pkv::SequenceId id = entry->first;
        const pkv::Status status = cache_.abort_sequence(id);
        if (!status.ok()) {
            ++operation_failures_;
        }
        actors_.erase(entry);
        ++aborted_actors_;
    }

    void maintenance_operation() {
        if ((rng_() & 1U) == 0U) {
            explicit_evictions_ += static_cast<std::uint64_t>(
                cache_.evict_cached_blocks(random_int(1, 12)));
        } else if (!actors_.empty()) {
            const auto entry = actors_.begin();
            const std::int32_t priority = random_int(-5, 5);
            if (cache_.set_priority(entry->first, priority).ok()) {
                entry->second.priority = priority;
            }
        } else {
            cache_.evict_cached_blocks(-1);
        }
    }

    pkv::PagedKVCache cache_;
    std::mt19937_64 rng_;
    std::uint64_t rng_seed_ = 0;
    int iterations_;
    pkv::SequenceId next_sequence_id_;
    std::vector<std::vector<pkv::Token>> shared_templates_;
    std::unordered_map<pkv::SequenceId, Actor> actors_;

    std::uint64_t created_actors_ = 0;
    std::uint64_t appended_tokens_ = 0;
    std::uint64_t forked_actors_ = 0;
    std::uint64_t explicit_preemptions_ = 0;
    std::uint64_t swap_ins_ = 0;
    std::uint64_t aborted_actors_ = 0;
    std::uint64_t explicit_evictions_ = 0;
    std::uint64_t operation_failures_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t seed = 20261202ULL;
    int iterations = 3000;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--seed" && index + 1 < argc) {
            seed = std::stoull(argv[++index]);
        } else if (argument == "--iterations" && index + 1 < argc) {
            iterations = std::stoi(argv[++index]);
        } else if (argument == "--help") {
            std::cout << "usage: paged_kv_stress [--seed N] [--iterations N]\n";
            return EXIT_SUCCESS;
        } else {
            std::cerr << "unknown argument: " << argument << '\n';
            return EXIT_FAILURE;
        }
    }

    try {
        StressRunner runner(seed, iterations);
        return runner.run();
    } catch (const std::exception& exception) {
        std::cerr << "stress terminated by exception: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
