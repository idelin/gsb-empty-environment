#include "gsb/lexical_state_machine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace gsb::lex;

namespace {

double seconds_since(std::chrono::steady_clock::time_point start,
                     std::chrono::steady_clock::time_point stop) {
    return std::chrono::duration<double>(stop - start).count();
}

std::string build_workload_source() {
    std::string source;
    source.reserve(128 * 256);
    for (int iteration = 0; iteration < 128; ++iteration) {
        source += R"GSB(// line comment with café and 😀
/* block comment with é and ☃ */
int identifier_é = 42;
double pi = 3.14159e-2;
auto hex = 0xDEADBEEF;
auto binary = 0b1010;
auto text = "escaped \"quote\" \u00e9 \x41 \n";
)GSB";
        source += "int suffix_" + std::to_string(iteration) + " = " +
                  std::to_string(iteration * 7) + ";\n";
    }
    return source;
}

std::vector<std::string_view> split_into_fragments(const std::string& source) {
    std::vector<std::string_view> fragments;
    fragments.reserve(source.size() / 7 + 1);
    std::size_t position = 0;
    std::size_t fragment_index = 0;
    while (position < source.size()) {
        const std::size_t desired = 1 + (fragment_index * 37U % 13U);
        const std::size_t length = std::min(desired, source.size() - position);
        fragments.emplace_back(source.data() + position, length);
        position += length;
        ++fragment_index;
    }
    return fragments;
}

std::uint64_t checksum_pool(const StatePool<>& pool) {
    std::uint64_t checksum = 0x9E3779B97F4A7C15ULL;
    for (std::uint8_t id = 0; id < kDefaultBranchCount; ++id) {
        const LexerState& state = pool.state(id);
        checksum ^= state.byte_count + static_cast<std::uint64_t>(state.mode) * 0x9E3779B1U;
        checksum ^= static_cast<std::uint64_t>(state.utf8_value) +
                    static_cast<std::uint64_t>(state.number_phase) * 0xBF58476D1ULL;
        checksum *= 0x94D049BB133111EBULL;
    }
    return checksum;
}

}  // namespace

int main() {
    static StatePool<> pool;
    for (std::uint8_t id = 0; id < kDefaultBranchCount; ++id) {
        if (pool.acquire() != id) {
            std::cerr << "Failed to acquire branch " << static_cast<unsigned>(id) << '\n';
            return 2;
        }
    }

    static_assert(StatePool<>::pool_bytes <= kStatePoolByteLimit);
    std::cout << "StatePool<64,64> bytes: " << StatePool<>::pool_bytes
              << " / " << kStatePoolByteLimit << " bytes\n";

    const std::string source = build_workload_source();
    const std::vector<std::string_view> fragments = split_into_fragments(source);
    const std::size_t calls_per_round = fragments.size() * kDefaultBranchCount;
    const std::size_t target_fragment_calls = 16'000'000;
    const std::size_t rounds = std::max<std::size_t>(1, target_fragment_calls / calls_per_round);

    std::cout << "source_bytes=" << source.size()
              << " fragments_per_branch=" << fragments.size()
              << " rounds=" << rounds << '\n';

    std::size_t fragment_calls = 0;
    std::size_t byte_transitions = 0;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t round = 0; round < rounds; ++round) {
        if (round != 0) {
            for (std::uint8_t id = 0; id < kDefaultBranchCount; ++id) {
                pool.state(id) = LexerState{};
            }
        }
        for (std::string_view fragment : fragments) {
            for (std::uint8_t id = 0; id < kDefaultBranchCount; ++id) {
                advance(pool.state(id), fragment);
                ++fragment_calls;
                byte_transitions += fragment.size();
            }
        }
    }
    const auto stop = std::chrono::steady_clock::now();
    const double elapsed = seconds_since(start, stop);
    const double fragment_rate = static_cast<double>(fragment_calls) / elapsed;
    const double byte_rate = static_cast<double>(byte_transitions) / elapsed;
    const std::uint64_t checksum = checksum_pool(pool);

    std::cout << "fragment_transitions=" << fragment_calls << '\n';
    std::cout << "byte_transitions=" << byte_transitions << '\n';
    std::cout << "elapsed_seconds=" << elapsed << '\n';
    std::cout << "fragment_transitions_per_second=" << fragment_rate << '\n';
    std::cout << "byte_transitions_per_second=" << byte_rate << '\n';
    std::cout << "final_checksum=" << checksum << '\n';

    if (fragment_rate < 500'000.0) {
        std::cerr << "Throughput requirement failed: " << fragment_rate
                  << " fragment transitions/s < 500000\n";
        return 1;
    }
    std::cout << "Throughput requirement passed (>= 500000 fragment transitions/s).\n";
    return 0;
}
