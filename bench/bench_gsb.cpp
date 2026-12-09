#include "gsb/solver.hpp"

#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace gsb;

using Clock = std::chrono::steady_clock;

static double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

static BigInt random_coefficient(std::mt19937_64& rng, int bits, bool alternate_sign, int index) {
    const std::size_t limbs_needed = static_cast<std::size_t>((bits + 63) / 64);
    BigInt value;
    value.limbs.resize(limbs_needed);
    for (BigInt::limb& limb : value.limbs) limb = rng();
    const unsigned top_bits = static_cast<unsigned>(bits % 64);
    if (top_bits != 0) value.limbs.back() &= (BigInt::limb{1} << top_bits) - 1;
    value.normalize();
    if (alternate_sign && (index & 1)) value.negate();
    return value;
}

static Poly make_max_mixed() {
    const BigInt ten30("1000000000000000000000000000000");
    Poly cluster = poly_multiply(Poly{-BigInt(1), ten30}, Poly{-BigInt(2), ten30});
    Poly plus_one_30 = poly_power(Poly{BigInt(1), BigInt(1)}, 30);
    Poly minus_one_32 = poly_power(Poly{BigInt(-1), BigInt(1)}, 32);
    Poly high = poly_multiply(plus_one_30, minus_one_32);
    Poly nonzero = poly_multiply(cluster, high);
    Poly p(static_cast<std::size_t>(2049), BigInt(0));
    const int shift = 1984;
    for (std::size_t i = 0; i < nonzero.size(); ++i)
        p[static_cast<std::size_t>(shift) + i] = nonzero[i];
    return p;
}

static Poly make_alternating_dense(std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    Poly p(2049);
    for (int i = 0; i <= 2048; ++i) {
        int bits = 256;
        if (i == 0 || i == 2048) bits = 255;
        p[static_cast<std::size_t>(i)] = random_coefficient(rng, bits, true, i);
    }
    if (p.back().negative) p.back().negate();
    return p;
}

static Poly make_sparse_alternating() {
    // High-degree shifted stress: x^1984 times a degree-64 sparse alternating
    // factor with 256-bit coefficients. The full polynomial has degree 2048
    // and coefficient amplitudes spanning hundreds of bits.
    Poly p(2049, BigInt(0));
    std::mt19937_64 rng(0x123456789abcdefULL);
    const int shift = 1984;
    const int offsets[] = {0, 17, 34, 51};
    for (int offset : offsets) {
        const int exponent = shift + offset;
        BigInt coefficient = random_coefficient(rng, 256, true, exponent);
        p[static_cast<std::size_t>(exponent)] = coefficient;
    }
    p.back() = BigInt(1);
    return p;
}

static void run_case(const std::string& name, const Poly& polynomial, int repeats, int bits) {
    std::cout << "[bench] start " << name << " repeats=" << repeats << "\n";
    Solver solver(SolveLimits{2048, 256, bits});
    Solution warmup = solver.solve(polynomial);
    std::string report;
    bool verified = verify_solution(polynomial, warmup, &report);
    std::cout << "case " << name << ": status=" << status_name(warmup.status)
              << " verified=" << (verified ? "yes" : "no")
              << " factors=" << warmup.factors.size()
              << " roots=" << warmup.roots.size();
    if (!report.empty()) std::cout << " report=" << report;
    std::cout << "\n";
    if (!warmup.successful() || !verified) {
        std::cerr << "benchmark case failed\n";
        std::exit(2);
    }
    const SolveProfile& profile = warmup.profile;
    std::cout << "  warmup profile ms: validation=" << profile.validation_ns / 1000000.0
              << " yun=" << profile.yun_ns / 1000000.0
              << " rational=" << profile.rational_root_ns / 1000000.0
              << " isolation=" << profile.isolation_ns / 1000000.0
              << " refinement=" << profile.refinement_ns / 1000000.0
              << " disjoint=" << profile.disjoint_ns / 1000000.0 << "\n";

    double total = 0.0;
    double best = 1e100;
    double worst = 0.0;
    const bool verbose = std::getenv("GSB_BENCH_VERBOSE") != nullptr;
    const bool verify_each = std::getenv("GSB_BENCH_VERIFY_EACH") != nullptr;
    Solution reused;
    for (int i = 0; i < repeats; ++i) {
        auto start = Clock::now();
        solver.solve_into(reused, polynomial);
        double elapsed = ms_since(start);
        total += elapsed;
        best = std::min(best, elapsed);
        worst = std::max(worst, elapsed);
        if (verbose) std::cout << i << '=' << elapsed << "ms ";
        if (verify_each && !verify_solution(polynomial, reused)) {
            std::cerr << "repeated verification failed at " << i << "\n";
            std::exit(3);
        }
    }
    if (verbose) std::cout << "\n";
    if (!verify_solution(polynomial, reused)) {
        std::cerr << "final verification failed\n";
        std::exit(3);
    }
    std::cout << "  repeats=" << repeats << " total_ms=" << total
              << " avg_ms=" << total / repeats << " best_ms=" << best
              << " worst_ms=" << worst << " target_ms=360\n";
}

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::string selected = argc > 1 ? argv[1] : "all";
    int repeats = argc > 2 ? std::atoi(argv[2]) : 20;
    if (repeats <= 0) repeats = 1;

    if (selected == "all" || selected == "mixed")
        run_case("max_mixed_2048", make_max_mixed(), repeats, 64);
    if (selected == "all" || selected == "sparse")
        run_case("sparse_alternating_2048", make_sparse_alternating(), repeats, 64);
    if (selected == "dense")
        run_case("alternating_dense_2048", make_alternating_dense(0xc0ffee), 1, 64);
    return 0;
}
