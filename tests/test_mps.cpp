#include "sparse_presolve/mps.hpp"

#include <sstream>
#include <string>

using namespace sparse_presolve;

int main()
{
    const std::string text =
        "NAME TEST\n"
        "OBJSENSE\n"
        " MIN\n"
        "ROWS\n"
        " N OBJ\n"
        " G R1\n"
        " E R2\n"
        " L R3\n"
        "COLUMNS\n"
        " X0 OBJ 1 R1 1\n"
        " X0 R2 2 R3 0.5\n"
        " X1 OBJ 3 R1 1\n"
        " X1 R2 1 R3 1\n"
        "RHS\n"
        " RHS1 R1 5 R2 4\n"
        " RHS1 R3 10\n"
        "RANGES\n"
        " RNG1 R3 2\n"
        "BOUNDS\n"
        " UP BND1 X0 8\n"
        " FR BND1 X1\n"
        "ENDATA\n";
    std::istringstream input(text);
    MpsReadResult read = read_mps(input);
    if (!read.ok || read.model.A.rows != 3 || read.model.A.cols != 2 ||
        read.model.A.nnz() != 6) {
        return 1;
    }
    if (read.model.objective[0] != 1.0 || read.model.objective[1] != 3.0 ||
        read.model.row_lower[0] != 5.0 || read.model.row_lower[2] != 8.0 ||
        read.model.row_upper[2] != 10.0) {
        return 2;
    }
    if (read.model.col_lower[0] != 0.0 || read.model.col_upper[0] != 8.0 ||
        read.model.col_lower[1] != -kInf || read.model.col_upper[1] != kInf) {
        return 3;
    }

    std::ostringstream output;
    std::string error;
    if (!write_mps(read.model, output, &read.row_names, &read.column_names,
                   &error)) {
        return 4;
    }
    std::istringstream roundtrip_input(output.str());
    MpsReadResult roundtrip = read_mps(roundtrip_input);
    if (!roundtrip.ok || roundtrip.model.A.rows != read.model.A.rows ||
        roundtrip.model.A.cols != read.model.A.cols ||
        roundtrip.model.A.nnz() != read.model.A.nnz()) {
        return 5;
    }
    for (Index i = 0; i < read.model.A.rows; ++i) {
        if (roundtrip.model.row_lower[i] != read.model.row_lower[i] ||
            roundtrip.model.row_upper[i] != read.model.row_upper[i]) {
            return 6;
        }
    }
    return 0;
}
