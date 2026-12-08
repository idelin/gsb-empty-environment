#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "suffix_array/native/saca_core.hpp"

namespace {

void run(
    const char* label,
    const std::vector<std::uint32_t>& text) {
    const std::size_t n = text.size();
    std::vector<std::uint32_t> sa(n);
    std::vector<std::uint32_t> work_a(n);
    std::vector<std::uint32_t> work_b(n);
    auto get = [&](std::uint32_t i) { return text[i]; };

    const auto start = std::chrono::steady_clock::now();
    auto result = token_suffix_array::build_suffix_array(
        n, get, sa.data(), work_a.data(), work_b.data());
    if (!result.lcp_ready) {
        token_suffix_array::compute_lcp(
            n, get, sa.data(), result.rank, result.lcp_buffer);
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    const std::size_t bytes = n * sizeof(std::uint32_t) * 3;
    std::cout << label << ": n=" << n
              << " seconds=" << seconds
              << " temp_bytes=" << bytes
              << " bytes_per_token=" << (n ? bytes / n : 0)
              << " first_sa=" << (n ? sa[0] : 0)
              << "\n";
}

}  // namespace

int main() {
    constexpr std::size_t n = 5000000;
    std::mt19937_64 random(1234567);

    std::vector<std::uint32_t> mixed(n);
    for (std::size_t i = 0; i < n; ++i) {
        if ((i & 15u) == 0) {
            mixed[i] = static_cast<std::uint32_t>(random() % 4);
        } else {
            mixed[i] = static_cast<std::uint32_t>(random() % 100000);
        }
    }
    run("mixed", mixed);

    std::vector<std::uint32_t> repeated(n);
    for (std::size_t i = 0; i < n; ++i) {
        repeated[i] = static_cast<std::uint32_t>((i + (i >> 7)) % 4);
    }
    run("high-repeat", repeated);

    std::vector<std::uint32_t> equal(10000000, 42);
    run("all-equal-10m", equal);
    return 0;
}
