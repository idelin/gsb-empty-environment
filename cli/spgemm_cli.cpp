// Command-line interface for end-to-end black-box use of the library.
//
// COO text format (all values are float64; NaN/inf tokens are accepted):
//   line 1: <rows> <cols>
//   line 2: <nnz>
//   next nnz lines: <row> <col> <value>
//
// Subcommands:
//   spgemm_cli multiply <a.coo> <b.coo> <c.coo> [--csc] [--keep-zeros]
//   spgemm_cli transpose <in.coo> <out.coo> [--format csr|csc]
//   spgemm_cli info <matrix.coo>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <spgemm/spgemm.hpp>

using namespace spgemm;

namespace {

struct CooData {
    dim_t rows = 0;
    dim_t cols = 0;
    std::vector<Triplet<double>> trips;
};

CooData read_coo(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw SparseError("cannot open input file: " + path);
    }
    CooData data;
    long long rows = 0, cols = 0, nnz = 0;
    if (!(input >> rows >> cols)) {
        throw SparseError("missing '<rows> <cols>' header in " + path);
    }
    if (!(input >> nnz)) {
        throw SparseError("missing '<nnz>' header in " + path);
    }
    data.rows = static_cast<dim_t>(rows);
    data.cols = static_cast<dim_t>(cols);
    data.trips.reserve(static_cast<size_t>(nnz));
    for (long long k = 0; k < nnz; ++k) {
        long long row = 0, col = 0;
        std::string value_token;
        if (!(input >> row >> col >> value_token)) {
            throw SparseError("truncated triplet at line " + std::to_string(k + 3) +
                              " in " + path);
        }
        data.trips.push_back(Triplet<double>{static_cast<index_t>(row),
                                              static_cast<index_t>(col),
                                              std::stod(value_token)});
    }
    return data;
}

void write_coo(const std::string& path, dim_t rows, dim_t cols,
               const std::vector<Triplet<double>>& trips) {
    std::ofstream output(path);
    if (!output) {
        throw SparseError("cannot open output file: " + path);
    }
    output << rows << ' ' << cols << '\n';
    output << trips.size() << '\n';
    output.setf(std::ios::scientific, std::ios::floatfield);
    output.precision(17);
    for (const auto& t : trips) {
        output << static_cast<long long>(t.row) << ' '
               << static_cast<long long>(t.col) << ' ' << t.value << '\n';
    }
    if (!output) {
        throw SparseError("failed writing output file: " + path);
    }
}

void print_usage() {
    std::cerr <<
        "Usage:\n"
        "  spgemm_cli multiply <a.coo> <b.coo> <c.coo> [--csc] [--keep-zeros]\n"
        "  spgemm_cli transpose <in.coo> <out.coo> [--format csr|csc]\n"
        "  spgemm_cli info <matrix.coo>\n";
}

int cmd_multiply(int argc, char** argv) {
    if (argc < 5) {
        print_usage();
        return 2;
    }
    const std::string path_a = argv[2];
    const std::string path_b = argv[3];
    const std::string path_c = argv[4];
    bool as_csc = false;
    SpGemmOptions options;
    for (int i = 5; i < argc; ++i) {
        if (std::strcmp(argv[i], "--csc") == 0) as_csc = true;
        if (std::strcmp(argv[i], "--keep-zeros") == 0)
            options.prune_exact_zeros = false;
    }
    const CooData a = read_coo(path_a);
    const CooData b = read_coo(path_b);

    std::vector<Triplet<double>> output_trips;
    SpGemmStats stats;
    dim_t out_rows = 0;
    dim_t out_cols = 0;
    if (!as_csc) {
        auto am = csr_from_triplets<double>(a.rows, a.cols, a.trips);
        auto bm = csr_from_triplets<double>(b.rows, b.cols, b.trips);
        auto result = spgemm_csr(am, bm, options);
        output_trips = to_triplets(result.matrix);
        stats = result.stats;
        out_rows = result.matrix.rows;
        out_cols = result.matrix.cols;
    } else {
        auto am = csc_from_triplets<double>(a.rows, a.cols, a.trips);
        auto bm = csc_from_triplets<double>(b.rows, b.cols, b.trips);
        auto result = spgemm_csc(am, bm, options);
        output_trips = to_triplets(result.matrix);
        stats = result.stats;
        out_rows = result.matrix.rows;
        out_cols = result.matrix.cols;
    }
    write_coo(path_c, out_rows, out_cols, output_trips);
    std::printf("multiply ok: %lldx%lld -> nnz=%lld (candidates=%lld, zeros_removed=%lld, "
                "nan=%lld, %.3f ms, aux/output=%.4f)\n",
                static_cast<long long>(out_rows), static_cast<long long>(out_cols),
                static_cast<long long>(stats.output_nnz),
                static_cast<long long>(stats.symbolic_candidates),
                static_cast<long long>(stats.exact_zeros_removed),
                static_cast<long long>(stats.nan_outputs), stats.total_ms,
                stats.aux_ratio);
    return 0;
}

int cmd_transpose(int argc, char** argv) {
    if (argc < 4) {
        print_usage();
        return 2;
    }
    const std::string path_in = argv[2];
    const std::string path_out = argv[3];
    bool output_csc = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            output_csc = std::string(argv[i + 1]) == "csc";
        }
    }
    const CooData input = read_coo(path_in);
    if (output_csc) {
        auto csr = csr_from_triplets<double>(input.rows, input.cols, input.trips);
        auto t = transpose(csr);  // CSC(A^T)
        write_coo(path_out, t.rows, t.cols, to_triplets(t));
        std::printf("transpose ok (CSC): %lldx%lld -> %lldx%lld nnz=%lld\n",
                    static_cast<long long>(input.rows),
                    static_cast<long long>(input.cols),
                    static_cast<long long>(t.rows), static_cast<long long>(t.cols),
                    static_cast<long long>(t.nnz()));
    } else {
        auto csr = csr_from_triplets<double>(input.rows, input.cols, input.trips);
        auto t = transpose_to_csr(csr);  // CSR(A^T) counting transpose
        write_coo(path_out, t.rows, t.cols, to_triplets(t));
        std::printf("transpose ok (CSR): %lldx%lld -> %lldx%lld nnz=%lld\n",
                    static_cast<long long>(input.rows),
                    static_cast<long long>(input.cols),
                    static_cast<long long>(t.rows), static_cast<long long>(t.cols),
                    static_cast<long long>(t.nnz()));
    }
    return 0;
}

int cmd_info(int argc, char** argv) {
    if (argc < 3) {
        print_usage();
        return 2;
    }
    const CooData data = read_coo(argv[2]);
    auto csr = csr_from_triplets<double>(data.rows, data.cols, data.trips);
    const DegreeStats ds = degree_statistics(csr);
    std::printf("matrix %s: shape=%lldx%lld nnz=%lld empty_rows=%lld "
                "nonempty_rows=%lld max_row_degree=%lld\n",
                argv[2], static_cast<long long>(data.rows),
                static_cast<long long>(data.cols), static_cast<long long>(csr.nnz()),
                static_cast<long long>(ds.empty_rows),
                static_cast<long long>(ds.nonempty_rows),
                static_cast<long long>(ds.max_row_degree));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    try {
        const std::string command = argv[1];
        if (command == "multiply") return cmd_multiply(argc, argv);
        if (command == "transpose") return cmd_transpose(argc, argv);
        if (command == "info") return cmd_info(argc, argv);
        std::cerr << "unknown subcommand: " << command << "\n";
        print_usage();
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << "\n";
        return 1;
    }
}
