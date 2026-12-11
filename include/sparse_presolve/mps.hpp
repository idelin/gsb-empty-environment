#ifndef SPARSE_PRESOLVE_MPS_HPP
#define SPARSE_PRESOLVE_MPS_HPP

#include "sparse_presolve/presolve.hpp"

#include <iosfwd>
#include <string>
#include <vector>

namespace sparse_presolve {

struct MpsReadResult {
    bool ok = false;
    std::string error;
    Model model;
    std::vector<std::string> row_names;
    std::vector<std::string> column_names;
};

[[nodiscard]] MpsReadResult read_mps(std::istream& input);
[[nodiscard]] MpsReadResult read_mps_file(const std::string& path);

// Writes a free-format MPS file.  Names are generated when not supplied.
[[nodiscard]] bool write_mps(
    const Model& model, std::ostream& output,
    const std::vector<std::string>* row_names = nullptr,
    const std::vector<std::string>* column_names = nullptr,
    std::string* error = nullptr);

}  // namespace sparse_presolve

#endif
