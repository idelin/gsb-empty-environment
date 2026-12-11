#include "gsb/smith.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

using namespace gsb;

namespace {

struct Config {
    std::string kind = "blocks";
    std::string mode = "solve";
    int n = 10000;
    int blockSize = 100;
    int degree = 4;
    int seed = 20261212;
    bool monolithic = false;
    bool kernel = true;
};

std::int64_t randomCoefficient(std::mt19937_64& rng, int range) {
    std::uniform_int_distribution<int> distribution(-range, range);
    int value = distribution(rng);
    if (value == 0) value = 1;
    return value;
}

TripletMatrix generateMatrix(const Config& config, std::mt19937_64& rng) {
    const int n = config.n;
    std::vector<Triplet> triplets;
    triplets.reserve(static_cast<std::size_t>(n) * (config.degree + 2));

    if (config.kind == "blocks") {
        const int blockSize = std::max(1, config.blockSize);
        for (int begin = 0; begin < n; begin += blockSize) {
            const int size = std::min(blockSize, n - begin);
            for (int localRow = 0; localRow < size; ++localRow) {
                const int row = begin + localRow;
                triplets.emplace_back(row, begin + localRow,
                                      BigInt(randomCoefficient(rng, 9)));
                for (int degree = 0; degree < config.degree; ++degree) {
                    const int localColumn = static_cast<int>(rng() % static_cast<std::uint64_t>(size));
                    const int column = begin + localColumn;
                    triplets.emplace_back(row, column,
                                          BigInt(randomCoefficient(rng, 25)));
                }
            }
        }
    } else if (config.kind == "chain") {
        for (int row = 0; row < n; ++row) {
            triplets.emplace_back(row, row,
                                  BigInt(1 + static_cast<int>(rng() % 7)));
            if (row + 1 < n) {
                triplets.emplace_back(row, row + 1,
                                      BigInt(randomCoefficient(rng, 6)));
            }
        }
    } else if (config.kind == "random") {
        for (int row = 0; row < n; ++row) {
            triplets.emplace_back(row, row, BigInt(randomCoefficient(rng, 20)));
            for (int degree = 0; degree < config.degree; ++degree) {
                const int column =
                    static_cast<int>(rng() % static_cast<std::uint64_t>(n));
                triplets.emplace_back(row, column,
                                      BigInt(randomCoefficient(rng, 30)));
            }
        }
    } else {
        throw std::invalid_argument("unknown benchmark kind: " + config.kind);
    }
    return TripletMatrix(n, n, std::move(triplets));
}

std::vector<BigInt> generateParticular(const TripletMatrix& matrix,
                                      std::mt19937_64& rng) {
    std::vector<BigInt> x(static_cast<std::size_t>(matrix.columns()));
    std::uniform_int_distribution<int> distribution(-5, 5);
    for (BigInt& value : x) value = BigInt{distribution(rng)};

    std::vector<BigInt> rhs(static_cast<std::size_t>(matrix.rows()), BigInt{0});
    for (const Triplet& triplet : matrix.triplets()) {
        rhs[static_cast<std::size_t>(triplet.row)] +=
            triplet.value * x[static_cast<std::size_t>(triplet.column)];
    }
    return rhs;
}

std::uint64_t hashBigInt(const BigInt& value, std::uint64_t hash) {
    const std::string text = value.toString();
    for (char character : text) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(character));
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

std::uint64_t hashVector(const std::vector<BigInt>& values) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const BigInt& value : values) hash = hashBigInt(value, hash);
    return hash;
}

double maximumResidentSetMiB() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1.0;
#ifdef __APPLE__
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

double cpuTimeMilliseconds() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1.0;
    return static_cast<double>(usage.ru_utime.tv_sec) * 1000.0 +
           static_cast<double>(usage.ru_utime.tv_usec) / 1000.0 +
           static_cast<double>(usage.ru_stime.tv_sec) * 1000.0 +
           static_cast<double>(usage.ru_stime.tv_usec) / 1000.0;
}

Config parseConfig(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto requireValue = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + name);
            return argv[++i];
        };
        if (argument == "--kind") config.kind = requireValue(argument);
        else if (argument == "--mode") config.mode = requireValue(argument);
        else if (argument == "--n") config.n = std::stoi(requireValue(argument));
        else if (argument == "--block") config.blockSize = std::stoi(requireValue(argument));
        else if (argument == "--degree") config.degree = std::stoi(requireValue(argument));
        else if (argument == "--seed") config.seed = std::stoi(requireValue(argument));
        else if (argument == "--monolithic") config.monolithic = true;
        else if (argument == "--no-kernel") config.kernel = false;
        else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: gsb_bench [--kind blocks|chain|random] "
                         "[--mode smith|solve] [--n N] [--block B] "
                         "[--degree D] [--seed S] [--monolithic] [--no-kernel]\n";
            std::exit(0);
        } else {
            throw std::invalid_argument("unknown argument: " + argument);
        }
    }
    if (config.n <= 0 || config.blockSize <= 0 || config.degree < 0) {
        throw std::invalid_argument("invalid benchmark dimensions");
    }
    return config;
}

} // namespace

int main(int argc, char** argv) {
    try {
        Config config = parseConfig(argc, argv);
        std::mt19937_64 rng(static_cast<std::uint64_t>(config.seed));
        TripletMatrix matrix = generateMatrix(config, rng);
        std::vector<BigInt> rhs;
        if (config.mode == "solve") rhs = generateParticular(matrix, rng);

        AlgebraOptions options;
        options.componentDecomposition = !config.monolithic;
        options.computeKernelBasis = config.kernel;

        const auto start = std::chrono::steady_clock::now();
        SmithForm form;
        Solution solution;
        bool solved = true;
        bool verified = true;
        std::uint64_t checksum = 0;

        if (config.mode == "smith") {
            form = computeSmithForm(matrix, options);
            checksum = hashVector(form.invariantFactors);
            for (std::size_t i = 1; i < form.invariantFactors.size(); ++i) {
                if (!form.invariantFactors[i - 1].divides(form.invariantFactors[i])) {
                    verified = false;
                }
            }
        } else if (config.mode == "solve") {
            solution = solveLinearSystem(matrix, rhs, options);
            solved = solution.solvable;
            checksum = hashVector(solution.particular);
            std::vector<BigInt> residual(static_cast<std::size_t>(matrix.rows()), BigInt{0});
            for (const Triplet& triplet : matrix.triplets()) {
                residual[static_cast<std::size_t>(triplet.row)] +=
                    triplet.value *
                    solution.particular[static_cast<std::size_t>(triplet.column)];
            }
            for (int i = 0; i < matrix.rows(); ++i) {
                if (residual[static_cast<std::size_t>(i)] !=
                    rhs[static_cast<std::size_t>(i)]) {
                    verified = false;
                }
            }
        } else {
            throw std::invalid_argument("mode must be smith or solve");
        }

        const auto finish = std::chrono::steady_clock::now();
        const double elapsedMilliseconds =
            std::chrono::duration<double, std::milli>(finish - start).count();
        const double rssMiB = maximumResidentSetMiB();
        const double cpuMilliseconds = cpuTimeMilliseconds();

        std::cout << "BENCH_RESULT"
                  << " kind=" << config.kind
                  << " mode=" << config.mode
                  << " n=" << config.n
                  << " nnz=" << matrix.triplets().size()
                  << " elapsed_ms=" << elapsedMilliseconds
                  << " cpu_ms=" << cpuMilliseconds
                  << " max_rss_mib=" << rssMiB
                  << " rank=" << (config.mode == "smith" ? form.rank : -1)
                  << " factors=" << (config.mode == "smith"
                                         ? form.invariantFactors.size()
                                         : 0)
                  << " kernel_rows=" << solution.kernelBasis.rows()
                  << " solvable=" << (solved ? 1 : 0)
                  << " verified=" << (verified ? 1 : 0)
                  << " checksum=" << checksum << '\n';
        return (verified && solved) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "gsb_bench: error: " << error.what() << '\n';
        return 2;
    }
}
