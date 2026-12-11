#include "sparse_presolve/mps.hpp"

#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace sparse_presolve;

namespace {

void usage()
{
    std::cout
        << "Usage: sparse_presolve_cli INPUT.mps [options]\n"
        << "  -o FILE            write the reduced model as MPS\n"
        << "  --solution FILE    read a reduced solution (one value per column)\n"
        << "  --x-out FILE       write the postsolved original x vector\n"
        << "  --tol VALUE        feasibility tolerance (default 1e-12)\n"
        << "  --no-scaling       disable exact power-of-two row scaling\n";
}

bool read_values(const std::string& path, std::vector<double>& values)
{
    std::ifstream input(path);
    if (!input) {
        return false;
    }
    double value = 0.0;
    while (input >> value) {
        values.push_back(value);
    }
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    std::string input_path;
    std::string output_path;
    std::string solution_path;
    std::string x_output_path;
    Options options;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage();
            return EXIT_SUCCESS;
        }
        if (arg == "-o" && i + 1 < argc) {
            output_path = argv[++i];
        } else if (arg == "--solution" && i + 1 < argc) {
            solution_path = argv[++i];
        } else if (arg == "--x-out" && i + 1 < argc) {
            x_output_path = argv[++i];
        } else if (arg == "--tol" && i + 1 < argc) {
            options.feasibility_tolerance = std::strtod(argv[++i], nullptr);
        } else if (arg == "--no-scaling") {
            options.row_scaling = false;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "unknown option: " << arg << '\n';
            return EXIT_FAILURE;
        } else if (input_path.empty()) {
            input_path = arg;
        } else {
            std::cerr << "unexpected argument: " << arg << '\n';
            return EXIT_FAILURE;
        }
    }
    if (input_path.empty()) {
        usage();
        return EXIT_FAILURE;
    }

    MpsReadResult read = read_mps_file(input_path);
    if (!read.ok) {
        std::cerr << read.error << '\n';
        return 4;
    }
    Result result = presolve(read.model, options);
    std::cout << "status " << to_string(result.status) << '\n';
    std::cout << "input_rows " << result.stats.input_rows << '\n';
    std::cout << "input_cols " << result.stats.input_cols << '\n';
    std::cout << "input_nnz " << result.stats.input_nnz << '\n';
    std::cout << "output_rows " << result.stats.output_rows << '\n';
    std::cout << "output_cols " << result.stats.output_cols << '\n';
    std::cout << "output_nnz " << result.stats.output_nnz << '\n';
    std::cout << "fixed_columns " << result.stats.fixed_columns << '\n';
    std::cout << "empty_columns " << result.stats.empty_columns << '\n';
    std::cout << "free_columns " << result.stats.free_columns << '\n';
    std::cout << "singleton_rows " << result.stats.singleton_rows << '\n';
    std::cout << "redundant_rows " << result.stats.redundant_rows << '\n';
    std::cout << "bound_tightenings " << result.stats.bound_tightenings << '\n';
    std::cout << "objective_offset " << std::setprecision(17)
              << result.objective_offset << '\n';
    if (!result.message.empty()) {
        std::cout << "message " << result.message << '\n';
    }

    if (!output_path.empty() && result.has_reduced_model()) {
        std::vector<std::string> rows;
        rows.reserve(result.row_map.size());
        for (Index i : result.row_map) {
            rows.push_back(i < read.row_names.size() ? read.row_names[i]
                                                     : "R" + std::to_string(i));
        }
        std::vector<std::string> cols;
        cols.reserve(result.col_map.size());
        for (Index j : result.col_map) {
            cols.push_back(j < read.column_names.size()
                               ? read.column_names[j]
                               : "C" + std::to_string(j));
        }
        std::ofstream output(output_path);
        std::string error;
        if (!output ||
            !write_mps(result.reduced, output, &rows, &cols, &error)) {
            std::cerr << "failed to write reduced MPS: "
                      << (error.empty() ? output_path : error) << '\n';
            return EXIT_FAILURE;
        }
        std::cout << "reduced_mps " << output_path << '\n';
    }

    if (!solution_path.empty()) {
        std::vector<double> reduced_x;
        if (!read_values(solution_path, reduced_x)) {
            std::cerr << "cannot read solution file: " << solution_path << '\n';
            return EXIT_FAILURE;
        }
        PostsolveResult post = result.postsolve(reduced_x);
        if (!post.valid_input) {
            std::cerr << "solution size or status does not match reduced model\n";
            return EXIT_FAILURE;
        }
        std::ostream* output = &std::cout;
        std::ofstream file;
        if (!x_output_path.empty()) {
            file.open(x_output_path);
            if (!file) {
                std::cerr << "cannot write x output: " << x_output_path << '\n';
                return EXIT_FAILURE;
            }
            output = &file;
        }
        *output << std::setprecision(17);
        for (double value : post.x) {
            *output << value << '\n';
        }
        std::cerr << "objective " << post.objective << '\n'
                  << "max_row_violation " << post.max_absolute_row_violation
                  << '\n'
                  << "max_bound_violation " << post.max_bound_violation << '\n';
        if (!post.feasible(1e-9)) {
            return EXIT_FAILURE;
        }
    }

    if (result.status == Status::Infeasible) {
        return 2;
    }
    if (result.status == Status::Unbounded) {
        return 3;
    }
    if (result.status == Status::InvalidInput) {
        return 4;
    }
    return EXIT_SUCCESS;
}
