#include "sparse_presolve/mps.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <istream>
#include <limits>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sparse_presolve {
namespace {

std::string upper(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string dequote(std::string text)
{
    if (text.size() >= 2 &&
        ((text.front() == '\'' && text.back() == '\'') ||
         (text.front() == '"' && text.back() == '"'))) {
        return text.substr(1, text.size() - 2);
    }
    return text;
}

std::vector<std::string> tokenize(const std::string& line)
{
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() &&
               std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        if (i >= line.size()) {
            break;
        }
        if (line[i] == '*') {
            break;
        }
        std::string token;
        if (line[i] == '\'' || line[i] == '"') {
            const char quote = line[i++];
            while (i < line.size() && line[i] != quote) {
                token.push_back(line[i++]);
            }
            if (i < line.size()) {
                ++i;
            }
        } else {
            while (i < line.size() &&
                   !std::isspace(static_cast<unsigned char>(line[i]))) {
                token.push_back(line[i++]);
            }
        }
        tokens.push_back(std::move(token));
    }
    return tokens;
}

bool parse_double(std::string text, double& value)
{
    for (char& c : text) {
        if (c == 'd' || c == 'D') {
            c = 'e';
        }
    }
    char* end = nullptr;
    errno = 0;
    value = std::strtod(text.c_str(), &end);
    return end != text.c_str() && *end == '\0' && errno != ERANGE &&
           std::isfinite(value);
}

std::string make_name(const std::string& prefix, std::size_t index)
{
    return prefix + std::to_string(index);
}

struct MpsRow {
    std::string name;
    char type = 'N';
    double rhs = 0.0;
    double range = 0.0;
    bool has_rhs = false;
    bool has_range = false;
};

}  // namespace

MpsReadResult read_mps(std::istream& input)
{
    enum class Section { None, Rows, Columns, Rhs, Ranges, Bounds, ObjSense };
    MpsReadResult result;
    Section section = Section::None;

    std::vector<MpsRow> rows;
    std::unordered_map<std::string, std::size_t> row_lookup;
    std::vector<std::string> columns;
    std::unordered_map<std::string, std::size_t> col_lookup;
    std::vector<Index> trip_row;
    std::vector<Index> trip_col;
    std::vector<double> trip_value;
    std::vector<double> col_lower;
    std::vector<double> col_upper;

    std::string rhs_set;
    bool have_rhs_set = false;
    std::string range_set;
    bool have_range_set = false;
    std::string bound_set;
    bool have_bound_set = false;
    bool maximize = false;
    std::string line;
    std::size_t line_number = 0;

    auto fail = [&](const std::string& text) {
        result.ok = false;
        result.error = "MPS line " + std::to_string(line_number) + ": " + text;
        return result;
    };
    auto ensure_column = [&](const std::string& name) -> std::size_t {
        auto it = col_lookup.find(name);
        if (it != col_lookup.end()) {
            return it->second;
        }
        const std::size_t index = columns.size();
        columns.push_back(name);
        col_lookup.emplace(name, index);
        col_lower.push_back(0.0);
        col_upper.push_back(kInf);
        return index;
    };

    while (std::getline(input, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (line.front() == '*') {
            continue;
        }
        std::vector<std::string> tokens = tokenize(line);
        if (tokens.empty()) {
            continue;
        }
        const std::string key = upper(tokens[0]);
        if (key == "NAME") {
            section = Section::None;
            continue;
        }
        if (key == "ROWS") {
            section = Section::Rows;
            continue;
        }
        if (key == "COLUMNS") {
            section = Section::Columns;
            continue;
        }
        if (key == "RHS") {
            section = Section::Rhs;
            continue;
        }
        if (key == "RANGES") {
            section = Section::Ranges;
            continue;
        }
        if (key == "BOUNDS") {
            section = Section::Bounds;
            continue;
        }
        if (key == "OBJSENSE") {
            section = Section::ObjSense;
            if (tokens.size() > 1) {
                const std::string sense = upper(tokens[1]);
                if (sense == "MAX" || sense == "MAXIMIZE") {
                    maximize = true;
                } else if (sense == "MIN" || sense == "MINIMIZE") {
                    maximize = false;
                }
            }
            continue;
        }
        if (key == "ENDATA") {
            break;
        }

        switch (section) {
        case Section::Rows: {
            if (tokens.size() < 2 || tokens[0].size() != 1) {
                return fail("malformed ROWS entry");
            }
            MpsRow row;
            row.type = static_cast<char>(
                std::toupper(static_cast<unsigned char>(tokens[0][0])));
            row.name = dequote(tokens[1]);
            if (row.type != 'N' && row.type != 'L' && row.type != 'G' &&
                row.type != 'E') {
                return fail("unknown row type");
            }
            if (row_lookup.count(row.name) != 0) {
                return fail("duplicate row name " + row.name);
            }
            row_lookup.emplace(row.name, rows.size());
            rows.push_back(std::move(row));
            break;
        }
        case Section::Columns: {
            if (std::any_of(tokens.begin(), tokens.end(), [](const std::string& t) {
                    const std::string u = upper(t);
                    return u.find("MARKER") != std::string::npos ||
                           u == "INTORG" || u == "INTEND";
                })) {
                break;
            }
            const std::string col_name = dequote(tokens[0]);
            const std::size_t col = ensure_column(col_name);
            for (std::size_t k = 1; k + 1 < tokens.size(); k += 2) {
                const std::string row_name = dequote(tokens[k]);
                auto row_it = row_lookup.find(row_name);
                if (row_it == row_lookup.end()) {
                    return fail("unknown row " + row_name);
                }
                double value = 0.0;
                if (!parse_double(tokens[k + 1], value)) {
                    return fail("invalid coefficient");
                }
                trip_row.push_back(static_cast<Index>(row_it->second));
                trip_col.push_back(static_cast<Index>(col));
                trip_value.push_back(value);
            }
            break;
        }
        case Section::Rhs: {
            if (tokens.size() < 3) {
                return fail("malformed RHS entry");
            }
            std::size_t start = 1;
            if (!have_rhs_set) {
                rhs_set = tokens[0];
                have_rhs_set = true;
            }
            if (tokens[0] == rhs_set) {
                start = 1;
            } else if (tokens.size() == 2) {
                start = 0;
            } else {
                break;
            }
            for (std::size_t k = start; k + 1 < tokens.size(); k += 2) {
                auto row_it = row_lookup.find(dequote(tokens[k]));
                if (row_it == row_lookup.end()) {
                    return fail("unknown RHS row " + tokens[k]);
                }
                double value = 0.0;
                if (!parse_double(tokens[k + 1], value)) {
                    return fail("invalid RHS value");
                }
                rows[row_it->second].rhs = value;
                rows[row_it->second].has_rhs = true;
            }
            break;
        }
        case Section::Ranges: {
            if (tokens.size() < 3) {
                return fail("malformed RANGES entry");
            }
            if (!have_range_set) {
                range_set = tokens[0];
                have_range_set = true;
            }
            std::size_t start = 1;
            if (tokens[0] != range_set) {
                if (tokens.size() == 2) {
                    start = 0;
                } else {
                    break;
                }
            }
            for (std::size_t k = start; k + 1 < tokens.size(); k += 2) {
                auto row_it = row_lookup.find(dequote(tokens[k]));
                if (row_it == row_lookup.end()) {
                    return fail("unknown range row " + tokens[k]);
                }
                double value = 0.0;
                if (!parse_double(tokens[k + 1], value)) {
                    return fail("invalid range value");
                }
                rows[row_it->second].range = value;
                rows[row_it->second].has_range = true;
            }
            break;
        }
        case Section::Bounds: {
            if (tokens.size() < 3) {
                return fail("malformed BOUNDS entry");
            }
            const std::string type = upper(tokens[0]);
            if (!have_bound_set) {
                bound_set = tokens[1];
                have_bound_set = true;
            }
            if (tokens[1] != bound_set) {
                break;
            }
            const std::size_t col = ensure_column(dequote(tokens[2]));
            double value = 0.0;
            if (tokens.size() > 3 && !parse_double(tokens[3], value)) {
                return fail("invalid bound value");
            }
            double& lo = col_lower[col];
            double& hi = col_upper[col];
            if (type == "LO" || type == "LI") {
                lo = value;
            } else if (type == "UP" || type == "UI") {
                hi = value;
            } else if (type == "FX") {
                lo = value;
                hi = value;
            } else if (type == "FR") {
                lo = -kInf;
                hi = kInf;
            } else if (type == "MI") {
                lo = -kInf;
            } else if (type == "PL") {
                hi = kInf;
            } else if (type == "BV") {
                lo = 0.0;
                hi = 1.0;
            } else {
                return fail("unsupported bound type " + type);
            }
            break;
        }
        case Section::ObjSense: {
            if (!tokens.empty()) {
                const std::string sense = upper(tokens[0]);
                if (sense == "MAX" || sense == "MAXIMIZE") {
                    maximize = true;
                } else if (sense == "MIN" || sense == "MINIMIZE") {
                    maximize = false;
                }
            }
            break;
        }
        case Section::None:
            break;
        }
    }

    if (rows.empty()) {
        result.error = "MPS has no ROWS section or no rows";
        return result;
    }
    if (columns.empty()) {
        columns.push_back("X0");
        col_lower.push_back(0.0);
        col_upper.push_back(kInf);
    }

    std::size_t objective_row = std::numeric_limits<std::size_t>::max();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].type == 'N') {
            objective_row = i;
            break;
        }
    }
    if (objective_row == std::numeric_limits<std::size_t>::max()) {
        result.error = "MPS has no objective (N) row";
        return result;
    }

    std::vector<Index> mps_to_model_row(rows.size(),
                                        std::numeric_limits<Index>::max());
    std::vector<const MpsRow*> model_rows;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i == objective_row) {
            continue;
        }
        mps_to_model_row[i] = static_cast<Index>(model_rows.size());
        model_rows.push_back(&rows[i]);
    }

    std::vector<Index> coo_row;
    std::vector<Index> coo_col;
    std::vector<double> coo_value;
    std::vector<double> objective(columns.size(), 0.0);
    coo_row.reserve(trip_row.size());
    coo_col.reserve(trip_col.size());
    coo_value.reserve(trip_value.size());
    for (std::size_t k = 0; k < trip_row.size(); ++k) {
        if (trip_row[k] == objective_row) {
            objective[trip_col[k]] += trip_value[k];
        } else if (mps_to_model_row[trip_row[k]] !=
                   std::numeric_limits<Index>::max()) {
            coo_row.push_back(mps_to_model_row[trip_row[k]]);
            coo_col.push_back(trip_col[k]);
            coo_value.push_back(trip_value[k]);
        }
    }

    Model model;
    model.A = Matrix::from_triplets(
        static_cast<Index>(model_rows.size()),
        static_cast<Index>(columns.size()), coo_row, coo_col, coo_value);
    model.row_lower.resize(model_rows.size());
    model.row_upper.resize(model_rows.size());
    for (std::size_t i = 0; i < model_rows.size(); ++i) {
        const MpsRow& row = *model_rows[i];
        const double rhs = row.has_rhs ? row.rhs : 0.0;
        double lo = -kInf;
        double hi = kInf;
        if (row.type == 'L') {
            lo = -kInf;
            hi = rhs;
        } else if (row.type == 'G') {
            lo = rhs;
            hi = kInf;
        } else if (row.type == 'E') {
            lo = rhs;
            hi = rhs;
        }
        if (row.has_range) {
            const double magnitude = std::fabs(row.range);
            if (row.type == 'L') {
                lo = rhs - magnitude;
            } else if (row.type == 'G') {
                hi = rhs + magnitude;
            } else if (row.type == 'E') {
                if (row.range >= 0.0) {
                    lo = rhs;
                    hi = rhs + magnitude;
                } else {
                    lo = rhs - magnitude;
                    hi = rhs;
                }
            }
        }
        model.row_lower[i] = lo;
        model.row_upper[i] = hi;
    }
    model.col_lower = std::move(col_lower);
    model.col_upper = std::move(col_upper);
    model.objective = std::move(objective);
    model.minimize = !maximize;
    if (rows[objective_row].has_rhs) {
        model.objective_offset = -rows[objective_row].rhs;
    }
    result.ok = true;
    result.model = std::move(model);
    result.row_names.reserve(model_rows.size());
    for (const MpsRow* row : model_rows) {
        result.row_names.push_back(row->name);
    }
    result.column_names = columns;
    return result;
}

MpsReadResult read_mps_file(const std::string& path)
{
    std::ifstream input(path);
    if (!input) {
        MpsReadResult result;
        result.error = "cannot open MPS file: " + path;
        return result;
    }
    return read_mps(input);
}

bool write_mps(const Model& model, std::ostream& output,
               const std::vector<std::string>* row_names,
               const std::vector<std::string>* column_names,
               std::string* error)
{
    if (model.row_lower.size() != model.A.rows ||
        model.row_upper.size() != model.A.rows ||
        model.col_lower.size() != model.A.cols ||
        model.col_upper.size() != model.A.cols ||
        model.objective.size() != model.A.cols) {
        if (error != nullptr) {
            *error = "model array sizes do not match matrix dimensions";
        }
        return false;
    }
    std::vector<std::string> rows;
    rows.reserve(model.A.rows);
    for (Index i = 0; i < model.A.rows; ++i) {
        rows.push_back(row_names != nullptr && i < row_names->size()
                           ? (*row_names)[i]
                           : make_name("R", i));
    }
    std::vector<std::string> cols;
    cols.reserve(model.A.cols);
    for (Index j = 0; j < model.A.cols; ++j) {
        cols.push_back(column_names != nullptr && j < column_names->size()
                           ? (*column_names)[j]
                           : make_name("C", j));
    }

    std::vector<char> row_type(model.A.rows, 'N');
    std::vector<double> row_rhs(model.A.rows, 0.0);
    std::vector<double> row_range(model.A.rows, 0.0);
    std::vector<std::uint8_t> has_range(model.A.rows, 0);
    for (Index i = 0; i < model.A.rows; ++i) {
        const double lo = model.row_lower[i];
        const double hi = model.row_upper[i];
        if (std::isfinite(lo) && std::isfinite(hi) && lo == hi) {
            row_type[i] = 'E';
            row_rhs[i] = lo;
        } else if (std::isfinite(lo) && !std::isfinite(hi)) {
            row_type[i] = 'G';
            row_rhs[i] = lo;
        } else if (std::isfinite(hi)) {
            row_type[i] = 'L';
            row_rhs[i] = hi;
            if (std::isfinite(lo) && lo < hi) {
                row_range[i] = hi - lo;
                has_range[i] = 1;
            }
        }
    }

    const char* objective_name = "OBJ";
    output << "NAME          SPARSE_PRESOLVE\n";
    if (!model.minimize) {
        output << "OBJSENSE\n MAX\n";
    }
    output << "ROWS\n N  " << objective_name << '\n';
    for (Index i = 0; i < model.A.rows; ++i) {
        output << ' ' << row_type[i] << "  " << rows[i] << '\n';
    }

    std::vector<std::vector<std::pair<Index, double>>> column_entries(
        model.A.cols);
    for (Index i = 0; i < model.A.rows; ++i) {
        for (Offset p = model.A.row_ptr[i];
             p < model.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
            const Index j = model.A.col_ind[static_cast<std::size_t>(p)];
            const double a = model.A.value[static_cast<std::size_t>(p)];
            if (a != 0.0) {
                column_entries[j].emplace_back(i, a);
            }
        }
    }
    output << "COLUMNS\n";
    output << std::setprecision(17);
    for (Index j = 0; j < model.A.cols; ++j) {
        bool wrote = false;
        if (model.objective[j] != 0.0) {
            output << "    " << cols[j] << "  " << objective_name << ' '
                   << model.objective[j] << '\n';
            wrote = true;
        }
        for (const auto& [i, a] : column_entries[j]) {
            output << "    " << cols[j] << "  " << rows[i] << ' ' << a << '\n';
            wrote = true;
        }
        if (!wrote) {
            output << "    " << cols[j] << "  " << objective_name << " 0\n";
        }
    }

    const bool has_rhs = model.objective_offset != 0.0 ||
                         std::any_of(row_rhs.begin(), row_rhs.end(),
                                     [](double v) { return v != 0.0; });
    if (has_rhs) {
        output << "RHS\n";
        if (model.objective_offset != 0.0) {
            output << "    RHS1  " << objective_name << ' '
                   << -model.objective_offset << '\n';
        }
        for (Index i = 0; i < model.A.rows; ++i) {
            if (row_rhs[i] != 0.0) {
                output << "    RHS1  " << rows[i] << ' ' << row_rhs[i] << '\n';
            }
        }
    }

    bool any_range = false;
    for (Index i = 0; i < model.A.rows; ++i) {
        any_range = any_range || has_range[i] != 0;
    }
    if (any_range) {
        output << "RANGES\n";
        for (Index i = 0; i < model.A.rows; ++i) {
            if (has_range[i]) {
                output << "    RNG1  " << rows[i] << ' ' << row_range[i] << '\n';
            }
        }
    }

    output << "BOUNDS\n";
    for (Index j = 0; j < model.A.cols; ++j) {
        const double lo = model.col_lower[j];
        const double hi = model.col_upper[j];
        if (std::isfinite(lo) && std::isfinite(hi) && lo == hi) {
            output << " FX BND1  " << cols[j] << ' ' << lo << '\n';
            continue;
        }
        if (!std::isfinite(lo) && !std::isfinite(hi)) {
            output << " FR BND1  " << cols[j] << '\n';
            continue;
        }
        if (!std::isfinite(lo)) {
            output << " MI BND1  " << cols[j] << '\n';
        } else if (lo != 0.0) {
            output << " LO BND1  " << cols[j] << ' ' << lo << '\n';
        }
        if (std::isfinite(hi)) {
            output << " UP BND1  " << cols[j] << ' ' << hi << '\n';
        }
    }
    output << "ENDATA\n";
    return static_cast<bool>(output);
}

}  // namespace sparse_presolve
