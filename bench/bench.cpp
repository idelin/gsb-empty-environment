#include "symra/solver.hpp"

#include "exact_dense.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

using symra::BigInt;
using symra::Rational;
using symra::SparseMatrix;
using symra::SparseVector;
using symra::Triplet;
using symra::VectorEntry;

BigInt random_big(std::mt19937_64& generator, int limbs) {
    BigInt value(0);
    for (int i = 0; i < limbs; ++i) {
        value <<= 32;
        value = value.add_u64(generator());
    }
    if (value.is_zero()) {
        value = BigInt(1);
    }
    return value;
}

Rational random_rational(std::mt19937_64& generator, int limbs) {
    BigInt numerator = random_big(generator, limbs);
    if ((generator() & 1) != 0) {
        numerator = -numerator;
    }
    BigInt denominator = random_big(generator, limbs);
    return Rational(numerator, denominator);
}

struct System {
    SparseMatrix matrix;
    SparseVector rhs;
};

System make_system(uint32_t n, int bits_per_value) {
    std::mt19937_64 generator(0x5EED1234ULL + n);
    const int limbs = std::max(1, (bits_per_value + 31) / 32);
    std::vector<Rational> expected(n);
    for (uint32_t i = 0; i < n; ++i) {
        expected[i] = random_rational(generator, limbs);
    }
    std::vector<Triplet> entries;
    entries.reserve(static_cast<std::size_t>(n) * 10);
    const int offsets[] = {-1, 1, -5, 5, -10, 10, -25, 25, -50};
    for (uint32_t row = 0; row < n; ++row) {
        entries.push_back(Triplet{row, row,
                                  random_rational(generator, limbs)});
        for (int offset : offsets) {
            const int64_t col = static_cast<int64_t>(row) + offset;
            if (col >= 0 && col < static_cast<int64_t>(n)) {
                entries.push_back(Triplet{row, static_cast<uint32_t>(col),
                                          random_rational(generator, 1)});
            }
        }
    }
    SparseMatrix matrix(n, n, entries);
    std::vector<Rational> rhs_values(n);
    for (uint32_t row = 0; row < n; ++row) {
        Rational sum(0);
        for (const symra::MatrixEntry& entry : matrix.row_entries(row)) {
            sum += entry.value * expected[entry.col];
        }
        rhs_values[row] = std::move(sum);
    }
    std::vector<VectorEntry> rhs_entries;
    for (uint32_t row = 0; row < n; ++row) {
        if (!rhs_values[row].is_zero()) {
            rhs_entries.push_back(VectorEntry{row, rhs_values[row]});
        }
    }
    return System{matrix, SparseVector(n, rhs_entries)};
}

double peak_memory_mb() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

void print_usage() {
    std::cout
        << "usage: symra_bench [--n N] [--bits B] [--naive N]\n"
           "  --n N       system order (default 5000)\n"
           "  --bits B    approximate bit length of solution entries "
           "(default 128)\n"
           "  --naive N   also run the dense exact reference on order N\n";
}

} // namespace

int main(int argc, char** argv) {
    uint32_t n = 5000;
    int bits = 128;
    uint32_t naive_n = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--n" && i + 1 < argc) {
            n = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (argument == "--bits" && i + 1 < argc) {
            bits = std::stoi(argv[++i]);
        } else if (argument == "--naive" && i + 1 < argc) {
            naive_n = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (argument == "--help" || argument == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << "\n";
            return 2;
        }
    }

    System system = make_system(n, bits);
    std::cout << "sparse n=" << n << " nnz=" << system.matrix.nnz()
              << " bits=" << bits << "\n";
    const auto start = std::chrono::steady_clock::now();
    symra::SolveResult result = symra::solve(system.matrix, system.rhs);
    const auto finish = std::chrono::steady_clock::now();
    const double sparse_ms =
        std::chrono::duration<double, std::milli>(finish - start).count();
    if (!symra::verify_result(system.matrix, system.rhs, result)) {
        std::cerr << "verification failed\n";
        return 1;
    }
    std::cout << "sparse_ms " << sparse_ms << "\n";
    std::cout << "rank " << result.rank
              << " memory_mb " << peak_memory_mb() << "\n";

    if (naive_n != 0) {
        System naive_system = make_system(naive_n, bits);
        const auto naive_start = std::chrono::steady_clock::now();
        symra::SolveResult naive =
            symra::detail::solve_dense_exact(naive_system.matrix,
                                             naive_system.rhs);
        const auto naive_finish = std::chrono::steady_clock::now();
        const double naive_ms =
            std::chrono::duration<double, std::milli>(naive_finish -
                                                      naive_start)
                .count();
        const auto sparse_naive_start = std::chrono::steady_clock::now();
        symra::SolveResult sparse_naive =
            symra::solve(naive_system.matrix, naive_system.rhs);
        const auto sparse_naive_finish = std::chrono::steady_clock::now();
        const double sparse_naive_ms =
            std::chrono::duration<double, std::milli>(sparse_naive_finish -
                                                      sparse_naive_start)
                .count();
        if (!symra::verify_result(naive_system.matrix, naive_system.rhs,
                                  sparse_naive)) {
            std::cerr << "naive-size verification failed\n";
            return 1;
        }
        std::cout << "naive_n " << naive_n << " naive_ms " << naive_ms
                  << " sparse_ms " << sparse_naive_ms << " speedup "
                  << (naive_ms / sparse_naive_ms) << "\n";
        (void)naive;
    }
    return 0;
}
