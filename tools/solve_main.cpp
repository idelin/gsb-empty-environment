#include "symra/solver.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct Input {
    uint32_t rows = 0;
    uint32_t cols = 0;
    std::vector<symra::Triplet> entries;
    std::vector<symra::VectorEntry> rhs;
};

bool is_ignorable(const std::string& line) {
    const std::size_t first = line.find_first_not_of(" \t\r\n");
    return first == std::string::npos || line[first] == '#';
}

std::string trim(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string next_data_line(std::istream& input, std::size_t& line_number) {
    std::string line;
    while (std::getline(input, line)) {
        ++line_number;
        if (!is_ignorable(line)) {
            return trim(line);
        }
    }
    throw std::runtime_error("unexpected end of input");
}

Input read_input(std::istream& input, bool one_based) {
    std::size_t line_number = 0;
    Input result;
    {
        const std::string line = next_data_line(input, line_number);
        std::istringstream stream(line);
        uint64_t rows = 0;
        uint64_t cols = 0;
        if (!(stream >> rows >> cols) || rows > UINT32_MAX ||
            cols > UINT32_MAX) {
            throw std::runtime_error("invalid matrix dimensions at line " +
                                     std::to_string(line_number));
        }
        result.rows = static_cast<uint32_t>(rows);
        result.cols = static_cast<uint32_t>(cols);
    }
    uint64_t nnz = 0;
    {
        const std::string line = next_data_line(input, line_number);
        std::istringstream stream(line);
        if (!(stream >> nnz) || nnz > UINT32_MAX) {
            throw std::runtime_error("invalid nnz at line " +
                                     std::to_string(line_number));
        }
    }
    result.entries.reserve(static_cast<std::size_t>(nnz));
    for (uint64_t i = 0; i < nnz; ++i) {
        const std::string line = next_data_line(input, line_number);
        std::istringstream stream(line);
        uint64_t row = 0;
        uint64_t col = 0;
        std::string value;
        if (!(stream >> row >> col >> value)) {
            throw std::runtime_error("invalid triplet at line " +
                                     std::to_string(line_number));
        }
        if (one_based) {
            if (row == 0 || col == 0) {
                throw std::out_of_range("one-based indices start at 1");
            }
            --row;
            --col;
        }
        if (row >= result.rows || col >= result.cols) {
            throw std::out_of_range("matrix index out of range at line " +
                                    std::to_string(line_number));
        }
        result.entries.push_back(
            symra::Triplet{static_cast<uint32_t>(row),
                           static_cast<uint32_t>(col),
                           symra::Rational::parse(value)});
    }
    uint64_t rhs_nnz = 0;
    {
        const std::string line = next_data_line(input, line_number);
        std::istringstream stream(line);
        if (!(stream >> rhs_nnz) || rhs_nnz > UINT32_MAX) {
            throw std::runtime_error("invalid rhs nnz at line " +
                                     std::to_string(line_number));
        }
    }
    result.rhs.reserve(static_cast<std::size_t>(rhs_nnz));
    for (uint64_t i = 0; i < rhs_nnz; ++i) {
        const std::string line = next_data_line(input, line_number);
        std::istringstream stream(line);
        uint64_t row = 0;
        std::string value;
        if (!(stream >> row >> value)) {
            throw std::runtime_error("invalid rhs entry at line " +
                                     std::to_string(line_number));
        }
        if (one_based) {
            if (row == 0) {
                throw std::out_of_range("one-based indices start at 1");
            }
            --row;
        }
        if (row >= result.rows) {
            throw std::out_of_range("rhs index out of range at line " +
                                    std::to_string(line_number));
        }
        result.rhs.push_back(symra::VectorEntry{
            static_cast<uint32_t>(row), symra::Rational::parse(value)});
    }
    return result;
}

void print_vector(const char* name, const symra::SparseVector& vector) {
    std::cout << name << "_nnz " << vector.nnz() << "\n";
    for (const symra::VectorEntry& entry : vector.entries()) {
        std::cout << entry.index << ' ' << entry.value.to_string() << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    bool one_based = false;
    bool verify = true;
    std::string path;
    symra::SolveOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--one-based") {
            one_based = true;
        } else if (argument == "--no-verify") {
            verify = false;
        } else if (argument == "--max-primes" && i + 1 < argc) {
            options.max_primes =
                static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "--help" || argument == "-h") {
            std::cout
                << "usage: symra_solve [--one-based] [--no-verify] "
                   "[--max-primes N] [file]\n\n"
                   "Input format:\n"
                   "  rows cols\n"
                   "  nnz\n"
                   "  row col numerator/denominator   (nnz lines)\n"
                   "  rhs_nnz\n"
                   "  row numerator/denominator       (rhs_nnz lines)\n";
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "unknown option: " << argument << "\n";
            return 2;
        } else {
            path = argument;
        }
    }

    try {
        std::ifstream file;
        std::istream* input = &std::cin;
        if (!path.empty() && path != "-") {
            file.open(path);
            if (!file) {
                throw std::runtime_error("cannot open " + path);
            }
            input = &file;
        }
        Input data = read_input(*input, one_based);
        symra::SparseMatrix matrix(data.rows, data.cols, data.entries);
        symra::SparseVector rhs(data.rows, data.rhs);
        options.verify = verify;
        symra::SolveResult result = symra::solve(matrix, rhs, options);
        std::cout << "consistent " << (result.consistent() ? 1 : 0) << "\n";
        std::cout << "rank " << result.rank << "\n";
        std::cout << "rows " << result.rows << "\n";
        std::cout << "cols " << result.cols << "\n";
        if (result.consistent()) {
            print_vector("x", result.particular_solution);
        }
        std::cout << "kernel_dim " << result.kernel_basis.size() << "\n";
        for (const symra::SparseVector& vector : result.kernel_basis) {
            print_vector("v", vector);
        }
        if (!result.consistent()) {
            print_vector("y", result.dual_certificate);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "symra_solve: " << error.what() << "\n";
        return 1;
    }
}
