#include "gsb/smith.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gsb;

namespace {

std::vector<std::string> readTokens(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open input file: " + path);
    std::vector<std::string> tokens;
    std::string token;
    while (input >> token) tokens.push_back(token);
    if (tokens.empty()) throw std::runtime_error("empty input file: " + path);
    return tokens;
}

TripletMatrix parseMatrix(const std::vector<std::string>& tokens) {
    std::size_t pos = 0;
    if (tokens.size() < 3) throw std::runtime_error("expected m n nnz header");
    const int rows = std::stoi(tokens[pos++]);
    const int columns = std::stoi(tokens[pos++]);
    const int nonzeroCount = std::stoi(tokens[pos++]);
    if (rows < 0 || columns < 0 || nonzeroCount < 0) {
        throw std::runtime_error("negative matrix dimension or nonzero count");
    }
    std::vector<Triplet> triplets;
    triplets.reserve(static_cast<std::size_t>(nonzeroCount));
    for (int k = 0; k < nonzeroCount; ++k) {
        if (pos + 3 > tokens.size()) throw std::runtime_error("truncated triplet");
        const int row = std::stoi(tokens[pos++]);
        const int column = std::stoi(tokens[pos++]);
        const BigInt value = BigInt::parseDecimal(tokens[pos++]);
        if (row < 0 || row >= rows || column < 0 || column >= columns) {
            throw std::runtime_error("triplet coordinate out of range");
        }
        if (!value.isZero()) triplets.emplace_back(row, column, value);
    }
    return TripletMatrix(rows, columns, std::move(triplets));
}

std::vector<BigInt> parseRhs(const std::vector<std::string>& tokens, int expected) {
    std::vector<BigInt> rhs;
    rhs.reserve(static_cast<std::size_t>(expected));
    for (const std::string& token : tokens) {
        rhs.push_back(BigInt::parseDecimal(token));
    }
    if (static_cast<int>(rhs.size()) != expected) {
        throw std::runtime_error("rhs length does not match matrix rows");
    }
    return rhs;
}

void printVector(const std::vector<BigInt>& values) {
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) std::cout << ' ';
        std::cout << values[i].toString();
    }
    std::cout << '\n';
}

void printMatrix(const BigDenseMatrix& matrix, const std::string& name) {
    std::cout << name << ' ' << matrix.rows() << 'x' << matrix.columns() << '\n';
    for (int i = 0; i < matrix.rows(); ++i) {
        for (int j = 0; j < matrix.columns(); ++j) {
            if (j) std::cout << ' ';
            std::cout << matrix(i, j).toString();
        }
        std::cout << '\n';
    }
}

std::string jsonVector(const std::vector<BigInt>& values) {
    std::string result = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) result += ',';
        result += '"' + values[i].toString() + '"';
    }
    result += ']';
    return result;
}

std::string jsonMatrix(const BigDenseMatrix& matrix) {
    std::string result = "[";
    for (int i = 0; i < matrix.rows(); ++i) {
        if (i) result += ',';
        result += '[';
        for (int j = 0; j < matrix.columns(); ++j) {
            if (j) result += ',';
            result += '"' + matrix(i, j).toString() + '"';
        }
        result += ']';
    }
    result += ']';
    return result;
}

void printSmithJson(const SmithForm& form) {
    std::cout << "{\"rows\":" << form.rows << ",\"columns\":" << form.columns
              << ",\"rank\":" << form.rank
              << ",\"invariantFactors\":" << jsonVector(form.invariantFactors);
    if (form.hasLeftTransform) std::cout << ",\"U\":" << jsonMatrix(form.leftTransform);
    if (form.hasRightTransform) std::cout << ",\"V\":" << jsonMatrix(form.rightTransform);
    std::cout << "}\n";
}

void printSolutionJson(const Solution& solution, int columns) {
    std::cout << "{\"solvable\":" << (solution.solvable ? "true" : "false")
              << ",\"columns\":" << columns
              << ",\"particular\":" << jsonVector(solution.particular)
              << ",\"kernelDimension\":" << solution.kernelBasis.rows()
              << ",\"kernelBasis\":" << jsonMatrix(solution.kernelBasis) << "}\n";
}

void usage(const char* program) {
    std::cerr << "Usage:\n"
              << "  " << program << " smith <matrix.txt> [--u] [--v] [--monolithic] [--json]\n"
              << "  " << program << " solve <matrix.txt> <rhs.txt> [--u] [--v] "
                 "[--no-kernel] [--monolithic] [--json]\n"
              << "\nMatrix format: m n nnz\\n then nnz 'row column value' triples.\n"
              << "RHS format: m whitespace-separated arbitrary-precision integers.\n";
}

AlgebraOptions parseOptions(int argc, char** argv, int& index) {
    AlgebraOptions options;
    for (; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--u" || argument == "--left") {
            options.computeLeftTransform = true;
        } else if (argument == "--v" || argument == "--right") {
            options.computeRightTransform = true;
        } else if (argument == "--monolithic") {
            options.componentDecomposition = false;
        } else if (argument == "--no-kernel") {
            options.computeKernelBasis = false;
        } else if (argument == "--json") {
            // JSON is handled by the caller through a simple flag check.
        } else {
            throw std::runtime_error("unknown option: " + argument);
        }
    }
    return options;
}

bool hasJsonFlag(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--json") return true;
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            usage(argv[0]);
            return 2;
        }
        const std::string command = argv[1];
        const bool json = hasJsonFlag(argc, argv);

        if (command == "smith") {
            if (argc < 3) {
                usage(argv[0]);
                return 2;
            }
            const std::string matrixPath = argv[2];
            int optionIndex = 3;
            AlgebraOptions options = parseOptions(argc, argv, optionIndex);
            TripletMatrix matrix = parseMatrix(readTokens(matrixPath));
            SmithForm form = computeSmithForm(matrix, options);
            if (json) {
                printSmithJson(form);
            } else {
                std::cout << "rows=" << form.rows << " columns=" << form.columns
                          << " rank=" << form.rank << '\n';
                std::cout << "invariant_factors:";
                printVector(form.invariantFactors);
                if (form.hasLeftTransform) printMatrix(form.leftTransform, "U");
                if (form.hasRightTransform) printMatrix(form.rightTransform, "V");
            }
            return 0;
        }

        if (command == "solve") {
            if (argc < 4) {
                usage(argv[0]);
                return 2;
            }
            const std::string matrixPath = argv[2];
            const std::string rhsPath = argv[3];
            int optionIndex = 4;
            AlgebraOptions options = parseOptions(argc, argv, optionIndex);
            TripletMatrix matrix = parseMatrix(readTokens(matrixPath));
            std::vector<BigInt> rhs = parseRhs(readTokens(rhsPath), matrix.rows());
            Solution solution = solveLinearSystem(matrix, rhs, options);
            if (json) {
                printSolutionJson(solution, matrix.columns());
            } else {
                std::cout << "solvable=" << (solution.solvable ? "true" : "false") << '\n';
                std::cout << "particular:";
                printVector(solution.particular);
                std::cout << "kernel_dim=" << solution.kernelBasis.rows() << '\n';
                for (int i = 0; i < solution.kernelBasis.rows(); ++i) {
                    std::cout << "kernel[" << i << "]:";
                    std::vector<BigInt> row(
                        static_cast<std::size_t>(solution.kernelBasis.columns()));
                    for (int j = 0; j < solution.kernelBasis.columns(); ++j) {
                        row[static_cast<std::size_t>(j)] = solution.kernelBasis(i, j);
                    }
                    printVector(row);
                }
            }
            return solution.solvable ? 0 : 1;
        }

        usage(argv[0]);
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "gsb_smith: error: " << error.what() << '\n';
        return 2;
    }
}
