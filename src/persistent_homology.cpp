#include "gsb/persistent_homology.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <numeric>
#include <utility>

namespace gsb::persistence {
namespace {

constexpr std::uint32_t kRankMask = 0x7fffffffu;
constexpr std::uint32_t kSignBit = 0x80000000u;
constexpr std::uint32_t kInvalidIndex = 0xffffffffu;

[[nodiscard]] bool is_prime_u32(std::uint32_t value) noexcept {
    if (value < 2) {
        return false;
    }
    static constexpr std::uint32_t small_primes[] = {
        2u, 3u, 5u, 7u, 11u, 13u, 17u, 19u, 23u, 29u, 31u, 37u
    };
    for (std::uint32_t prime : small_primes) {
        if (value == prime) {
            return true;
        }
        if (value % prime == 0) {
            return false;
        }
    }

    std::uint32_t odd_part = value - 1;
    unsigned power_of_two = 0;
    while ((odd_part & 1u) == 0) {
        odd_part >>= 1;
        ++power_of_two;
    }

    auto multiply_mod = [](std::uint64_t lhs, std::uint64_t rhs,
                           std::uint64_t modulus) noexcept {
        return static_cast<std::uint32_t>((lhs * rhs) % modulus);
    };
    auto power_mod = [&](std::uint32_t base, std::uint32_t exponent) noexcept {
        std::uint64_t result = 1;
        std::uint64_t factor = base;
        const std::uint64_t modulus = value;
        while (exponent != 0) {
            if ((exponent & 1u) != 0) {
                result = (result * factor) % modulus;
            }
            factor = (factor * factor) % modulus;
            exponent >>= 1;
        }
        return static_cast<std::uint32_t>(result);
    };

    // These bases are deterministic for every 32-bit integer.
    static constexpr std::uint32_t witnesses[] = {2u, 3u, 5u, 7u, 11u};
    for (std::uint32_t witness : witnesses) {
        if (witness >= value) {
            continue;
        }
        std::uint32_t x = power_mod(witness, odd_part);
        if (x == 1 || x == value - 1) {
            continue;
        }
        bool composite = true;
        for (unsigned round = 1; round < power_of_two; ++round) {
            x = multiply_mod(x, x, value);
            if (x == value - 1) {
                composite = false;
                break;
            }
        }
        if (composite) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::uint32_t mod_power(std::uint32_t base, std::uint32_t exponent,
                                      std::uint32_t modulus) noexcept {
    std::uint64_t result = 1;
    std::uint64_t factor = base;
    const std::uint64_t mod = modulus;
    while (exponent != 0) {
        if ((exponent & 1u) != 0) {
            result = (result * factor) % mod;
        }
        factor = (factor * factor) % mod;
        exponent >>= 1;
    }
    return static_cast<std::uint32_t>(result);
}

[[nodiscard]] std::uint32_t mod_inverse(std::uint32_t value,
                                        std::uint32_t prime) noexcept {
    return mod_power(value, prime - 2u, prime);
}

[[nodiscard]] std::uint32_t canonical_vertex_count(
    Simplex& simplex, std::size_t input_index, Result& failure) noexcept {
    std::array<std::uint32_t, 4> compact{};
    std::size_t count = 0;
    bool saw_empty_slot = false;
    for (std::uint32_t vertex : simplex.vertices) {
        if (vertex == kNoVertex) {
            saw_empty_slot = true;
            continue;
        }
        if (saw_empty_slot) {
            failure.status = ErrorCode::invalid_argument;
            failure.error.code = ErrorCode::invalid_argument;
            failure.error.simplex = input_index;
            failure.error.message =
                "a simplex has a vertex after an unused vertex slot";
            return 0;
        }
        compact[count++] = vertex;
    }
    if (count == 0) {
        failure.status = ErrorCode::invalid_argument;
        failure.error.code = ErrorCode::invalid_argument;
        failure.error.simplex = input_index;
        failure.error.message = "empty simplex (a simplex needs at least one vertex)";
        return 0;
    }
    std::sort(compact.begin(), compact.begin() + static_cast<std::ptrdiff_t>(count));
    for (std::size_t i = 1; i < count; ++i) {
        if (compact[i] == compact[i - 1]) {
            failure.status = ErrorCode::invalid_argument;
            failure.error.code = ErrorCode::invalid_argument;
            failure.error.simplex = input_index;
            failure.error.message = "a simplex contains a repeated vertex";
            return 0;
        }
    }
    simplex.vertices.fill(kNoVertex);
    for (std::size_t i = 0; i < count; ++i) {
        simplex.vertices[i] = compact[i];
    }
    return count;
}

[[nodiscard]] std::size_t simplex_dimension(const Simplex& simplex) noexcept {
    std::size_t count = 0;
    while (count < 4 && simplex.vertices[count] != kNoVertex) {
        ++count;
    }
    return count == 0 ? 0 : count - 1;
}

[[nodiscard]] int compare_vertices(const Simplex& lhs,
                                   const Simplex& rhs) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
        if (lhs.vertices[i] < rhs.vertices[i]) {
            return -1;
        }
        if (lhs.vertices[i] > rhs.vertices[i]) {
            return 1;
        }
    }
    return 0;
}

struct KeyOrder {
    const Simplex* cells = nullptr;

    [[nodiscard]] bool operator()(std::uint32_t lhs,
                                  std::uint32_t rhs) const noexcept {
        const std::size_t lhs_dim = simplex_dimension(cells[lhs]);
        const std::size_t rhs_dim = simplex_dimension(cells[rhs]);
        if (lhs_dim != rhs_dim) {
            return lhs_dim < rhs_dim;
        }
        const int vertex_order = compare_vertices(cells[lhs], cells[rhs]);
        if (vertex_order != 0) {
            return vertex_order < 0;
        }
        return lhs < rhs;
    }
};

struct FiltrationOrder {
    const Simplex* cells = nullptr;

    [[nodiscard]] bool operator()(std::uint32_t lhs,
                                  std::uint32_t rhs) const noexcept {
        const double lhs_weight = cells[lhs].filtration;
        const double rhs_weight = cells[rhs].filtration;
        if (lhs_weight < rhs_weight) {
            return true;
        }
        if (lhs_weight > rhs_weight) {
            return false;
        }
        const std::size_t lhs_dim = simplex_dimension(cells[lhs]);
        const std::size_t rhs_dim = simplex_dimension(cells[rhs]);
        if (lhs_dim != rhs_dim) {
            return lhs_dim < rhs_dim;
        }
        const int vertex_order = compare_vertices(cells[lhs], cells[rhs]);
        if (vertex_order != 0) {
            return vertex_order < 0;
        }
        return lhs < rhs;
    }
};

[[nodiscard]] bool same_simplex(const Simplex& lhs,
                                const Simplex& rhs) noexcept {
    return compare_vertices(lhs, rhs) == 0;
}

[[nodiscard]] std::array<std::uint32_t, 4> facet_key(
    const Simplex& simplex, std::size_t removed_position) noexcept {
    std::array<std::uint32_t, 4> key{kNoVertex, kNoVertex, kNoVertex, kNoVertex};
    std::size_t out = 0;
    const std::size_t dimension = simplex_dimension(simplex);
    for (std::size_t i = 0; i <= dimension; ++i) {
        if (i != removed_position) {
            key[out++] = simplex.vertices[i];
        }
    }
    return key;
}

// Returns the position in the key-sorted order, or the end of the dimension
// range if the face is absent.
[[nodiscard]] std::size_t find_face_position(
    const Simplex* cells, const std::vector<std::uint32_t>& key_order,
    std::size_t begin, std::size_t end,
    const std::array<std::uint32_t, 4>& key) noexcept {
    std::size_t low = begin;
    std::size_t high = end;
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2;
        const Simplex& candidate = cells[key_order[mid]];
        bool candidate_less = false;
        bool key_less = false;
        for (std::size_t i = 0; i < 4; ++i) {
            if (candidate.vertices[i] < key[i]) {
                candidate_less = true;
                break;
            }
            if (candidate.vertices[i] > key[i]) {
                key_less = true;
                break;
            }
        }
        if (candidate_less) {
            low = mid + 1;
        } else if (key_less) {
            high = mid;
        } else {
            return mid;
        }
    }
    return end;
}

struct Incidence {
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint32_t> rows;
};

struct IncidentBuildResult {
    bool ok = true;
    ErrorCode code = ErrorCode::ok;
    std::size_t simplex = 0;
    std::size_t related_simplex = 0;
    std::string message;
};

[[nodiscard]] IncidentBuildResult build_incidence(
    const Simplex* cells, const std::vector<std::uint32_t>& key_order,
    const std::array<std::size_t, 5>& dim_begin,
    const std::array<std::size_t, 5>& dim_end, std::size_t lower_dimension,
    Incidence& incidence) {
    IncidentBuildResult result;
    const std::size_t lower_begin = dim_begin[lower_dimension];
    const std::size_t lower_end = dim_end[lower_dimension];
    const std::size_t lower_count = lower_end - lower_begin;
    const std::size_t upper_begin = dim_begin[lower_dimension + 1];
    const std::size_t upper_end = dim_end[lower_dimension + 1];

    incidence.offsets.assign(lower_count + 1, 0);
    incidence.rows.clear();
    if (lower_count == 0 || upper_begin == upper_end) {
        return result;
    }

    std::vector<std::uint32_t> counts(lower_count, 0);
    for (std::size_t upper_pos = upper_begin; upper_pos < upper_end; ++upper_pos) {
        const std::uint32_t upper_input = key_order[upper_pos];
        const Simplex& upper = cells[upper_input];
        const std::size_t upper_dim = simplex_dimension(upper);
        for (std::size_t removed = 0; removed <= upper_dim; ++removed) {
            const auto key = facet_key(upper, removed);
            const std::size_t facet_pos = find_face_position(
                cells, key_order, lower_begin, lower_end, key);
            if (facet_pos == lower_end) {
                result.ok = false;
                result.code = ErrorCode::missing_face;
                result.simplex = upper_input;
                result.message = "a simplex is missing one of its codimension-one faces";
                return result;
            }
            ++counts[facet_pos - lower_begin];
        }
    }

    std::uint64_t total_entries = 0;
    for (std::size_t i = 0; i < lower_count; ++i) {
        incidence.offsets[i] = static_cast<std::uint32_t>(total_entries);
        total_entries += counts[i];
    }
    incidence.offsets[lower_count] = static_cast<std::uint32_t>(total_entries);
    if (total_entries > kRankMask) {
        result.ok = false;
        result.code = ErrorCode::too_large;
        result.message = "incidence storage exceeds the supported 32-bit size";
        return result;
    }
    incidence.rows.resize(static_cast<std::size_t>(total_entries));

    std::vector<std::uint32_t> cursor(incidence.offsets.begin(),
                                      incidence.offsets.end() - 1);
    for (std::size_t upper_pos = upper_begin; upper_pos < upper_end; ++upper_pos) {
        const std::uint32_t upper_input = key_order[upper_pos];
        const Simplex& upper = cells[upper_input];
        const std::size_t upper_dim = simplex_dimension(upper);
        for (std::size_t removed = 0; removed <= upper_dim; ++removed) {
            const auto key = facet_key(upper, removed);
            const std::size_t facet_pos = find_face_position(
                cells, key_order, lower_begin, lower_end, key);
            const std::size_t local = facet_pos - lower_begin;
            const std::uint32_t encoded =
                upper_input | ((removed & 1u) == 0 ? 0u : kSignBit);
            incidence.rows[cursor[local]++] = encoded;
        }
    }
    return result;
}

struct ColumnRef {
    std::uint32_t begin = 0;
    std::uint32_t size = 0;
};

struct StoredColumns {
    std::vector<ColumnRef> refs;
    std::vector<std::uint8_t> row_data;
    std::vector<std::uint8_t> coefficient_data;
    std::uint8_t row_width = 4;
    std::uint8_t coefficient_width = 4;

    void configure(std::uint32_t characteristic,
                   std::size_t rank_limit) noexcept {
        if (characteristic == 2) {
            coefficient_width = 0;
        } else if (characteristic <= 251) {
            coefficient_width = 1;
        } else if (characteristic <= 65521) {
            coefficient_width = 2;
        } else if (characteristic <= 16777213) {
            coefficient_width = 3;
        } else {
            coefficient_width = 4;
        }
        row_width = coefficient_width >= 3 && rank_limit <= 0x1000000u ? 3 : 4;
    }

    void reserve(std::size_t entries) {
        row_data.reserve(entries * row_width);
        if (coefficient_width != 0) {
            coefficient_data.reserve(entries * coefficient_width);
        }
    }

    [[nodiscard]] std::size_t entry_count() const noexcept {
        return row_data.size() / row_width;
    }

    [[nodiscard]] std::uint32_t row(std::size_t index) const noexcept {
        const std::size_t offset = index * row_width;
        if (row_width == 3) {
            return static_cast<std::uint32_t>(row_data[offset]) |
                   (static_cast<std::uint32_t>(row_data[offset + 1]) << 8) |
                   (static_cast<std::uint32_t>(row_data[offset + 2]) << 16);
        }
        std::uint32_t value = 0;
        std::memcpy(&value, row_data.data() + offset, sizeof(value));
        return value;
    }

    void append_row(std::uint32_t value) {
        const std::size_t offset = row_data.size();
        row_data.resize(offset + row_width);
        if (row_width == 3) {
            row_data[offset] = static_cast<std::uint8_t>(value);
            row_data[offset + 1] = static_cast<std::uint8_t>(value >> 8);
            row_data[offset + 2] = static_cast<std::uint8_t>(value >> 16);
        } else {
            std::memcpy(row_data.data() + offset, &value, sizeof(value));
        }
    }

    void ensure_entries(std::size_t additional) {
        const std::size_t current_entries = entry_count();
        const std::size_t capacity_entries = row_data.capacity() / row_width;
        const std::size_t required = current_entries + additional;
        if (required <= capacity_entries) {
            return;
        }
        std::size_t new_capacity =
            capacity_entries + capacity_entries / 4 + 1024;
        if (new_capacity < required) {
            new_capacity = required;
        }
        row_data.reserve(new_capacity * row_width);
        if (coefficient_width != 0) {
            coefficient_data.reserve(new_capacity * coefficient_width);
        }
    }

    [[nodiscard]] std::uint32_t coefficient(std::size_t index) const noexcept {
        const std::size_t offset = index * coefficient_width;
        if (coefficient_width == 1) {
            return coefficient_data[offset];
        }
        if (coefficient_width == 2) {
            std::uint16_t value = 0;
            std::memcpy(&value, coefficient_data.data() + offset, sizeof(value));
            return value;
        }
        if (coefficient_width == 3) {
            return static_cast<std::uint32_t>(coefficient_data[offset]) |
                   (static_cast<std::uint32_t>(coefficient_data[offset + 1])
                    << 8) |
                   (static_cast<std::uint32_t>(coefficient_data[offset + 2])
                    << 16);
        }
        std::uint32_t value = 0;
        std::memcpy(&value, coefficient_data.data() + offset, sizeof(value));
        return value;
    }

    void append_coefficient(std::uint32_t value) {
        const std::size_t offset = coefficient_data.size();
        coefficient_data.resize(offset + coefficient_width);
        if (coefficient_width == 1) {
            coefficient_data[offset] = static_cast<std::uint8_t>(value);
        } else if (coefficient_width == 2) {
            const std::uint16_t compact = static_cast<std::uint16_t>(value);
            std::memcpy(coefficient_data.data() + offset, &compact,
                        sizeof(compact));
        } else if (coefficient_width == 3) {
            coefficient_data[offset] = static_cast<std::uint8_t>(value);
            coefficient_data[offset + 1] =
                static_cast<std::uint8_t>(value >> 8);
            coefficient_data[offset + 2] =
                static_cast<std::uint8_t>(value >> 16);
        } else if (coefficient_width == 4) {
            std::memcpy(coefficient_data.data() + offset, &value,
                        sizeof(value));
        }
    }
};

[[nodiscard]] bool add_scaled_column(
    std::vector<std::uint32_t>& work_rows,
    std::vector<std::uint32_t>& work_coefficients,
    std::vector<std::uint32_t>& next_rows,
    std::vector<std::uint32_t>& next_coefficients,
    const StoredColumns& stored, const ColumnRef& stored_ref,
    std::uint32_t factor, std::uint32_t characteristic) {
    const std::size_t work_size = work_rows.size();
    const std::size_t stored_size = stored_ref.size;
    next_rows.clear();
    next_coefficients.clear();
    next_rows.reserve(work_size + stored_size);
    if (characteristic != 2) {
        next_coefficients.reserve(work_size + stored_size);
    }

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < work_size && j < stored_size) {
        const std::uint32_t work_row = work_rows[i];
        const std::uint32_t stored_row =
            stored.row(static_cast<std::size_t>(stored_ref.begin) + j);
        if (work_row < stored_row) {
            next_rows.push_back(work_row);
            if (characteristic != 2) {
                next_coefficients.push_back(work_coefficients[i]);
            }
            ++i;
        } else if (stored_row < work_row) {
            const std::uint32_t stored_coefficient =
                characteristic == 2
                    ? 1u
                    : stored.coefficient(static_cast<std::size_t>(
                          stored_ref.begin) + j);
            const std::uint32_t coefficient =
                characteristic == 2
                    ? 1u
                    : static_cast<std::uint32_t>(
                          (static_cast<std::uint64_t>(factor) *
                           stored_coefficient) %
                          characteristic);
            if (coefficient != 0) {
                next_rows.push_back(stored_row);
                if (characteristic != 2) {
                    next_coefficients.push_back(coefficient);
                }
            }
            ++j;
        } else {
            if (characteristic != 2) {
                const std::uint32_t stored_coefficient =
                    stored.coefficient(static_cast<std::size_t>(
                        stored_ref.begin) + j);
                const std::uint64_t sum =
                    static_cast<std::uint64_t>(work_coefficients[i]) +
                    (static_cast<std::uint64_t>(factor) * stored_coefficient) %
                        characteristic;
                const std::uint32_t coefficient =
                    static_cast<std::uint32_t>(sum % characteristic);
                if (coefficient != 0) {
                    next_rows.push_back(work_row);
                    next_coefficients.push_back(coefficient);
                }
            }
            ++i;
            ++j;
        }
    }
    while (i < work_size) {
        next_rows.push_back(work_rows[i]);
        if (characteristic != 2) {
            next_coefficients.push_back(work_coefficients[i]);
        }
        ++i;
    }
    while (j < stored_size) {
        const std::uint32_t stored_coefficient =
            characteristic == 2
                ? 1u
                : stored.coefficient(static_cast<std::size_t>(stored_ref.begin) + j);
        const std::uint32_t coefficient =
            characteristic == 2
                ? 1u
                : static_cast<std::uint32_t>(
                      (static_cast<std::uint64_t>(factor) * stored_coefficient) %
                      characteristic);
        if (coefficient != 0) {
            next_rows.push_back(
                stored.row(static_cast<std::size_t>(stored_ref.begin) + j));
            if (characteristic != 2) {
                next_coefficients.push_back(coefficient);
            }
        }
        ++j;
    }
    work_rows.swap(next_rows);
    if (characteristic != 2) {
        work_coefficients.swap(next_coefficients);
    }
    return !work_rows.empty();
}

[[nodiscard]] ErrorCode append_normalized_column(
    StoredColumns& stored, std::vector<std::uint32_t>& rows,
    std::vector<std::uint32_t>& coefficients, std::uint32_t characteristic) {
    if (rows.empty()) {
        return ErrorCode::internal_error;
    }
    const std::size_t stored_entries = stored.entry_count();
    if (rows.size() > std::numeric_limits<std::uint32_t>::max() ||
        stored_entries >
            std::numeric_limits<std::uint32_t>::max() - rows.size()) {
        return ErrorCode::too_large;
    }
    ColumnRef ref;
    ref.begin = static_cast<std::uint32_t>(stored_entries);
    ref.size = static_cast<std::uint32_t>(rows.size());
    stored.refs.push_back(ref);
    stored.ensure_entries(rows.size());
    for (std::uint32_t row : rows) {
        stored.append_row(row);
    }
    if (characteristic != 2) {
        std::uint32_t pivot_coefficient = coefficients.front();
        if (pivot_coefficient == 0) {
            return ErrorCode::internal_error;
        }
        if (pivot_coefficient != 1) {
            const std::uint32_t inverse =
                mod_inverse(pivot_coefficient, characteristic);
            for (std::uint32_t& coefficient : coefficients) {
                coefficient = static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(coefficient) * inverse) %
                    characteristic);
            }
        }
        for (std::uint32_t coefficient : coefficients) {
            stored.append_coefficient(coefficient);
        }
    }
    return ErrorCode::ok;
}

[[nodiscard]] Result failure(ErrorCode code, std::size_t simplex,
                             std::size_t related, std::string message) {
    Result result;
    result.status = code;
    result.error.code = code;
    result.error.simplex = simplex;
    result.error.related_simplex = related;
    result.error.message = std::move(message);
    return result;
}

[[nodiscard]] Result compute_impl(std::span<Simplex> simplices,
                                  std::uint32_t characteristic) {
    Result result;

    if (!is_prime_u32(characteristic)) {
        return failure(ErrorCode::composite_modulus, 0, 0,
                       "the coefficient-field order must be a prime integer");
    }

    const std::size_t count = simplices.size();
    result.simplex_count = count;
    if (count == 0) {
        return result;
    }
    if (count > static_cast<std::size_t>(kRankMask)) {
        return failure(ErrorCode::too_large, 0, 0,
                       "more than 2^31 - 1 simplices are not supported");
    }

    std::vector<std::uint8_t> dimensions(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(simplices[i].filtration)) {
            return failure(ErrorCode::non_finite_weight, i, 0,
                           "filtration values must be finite");
        }
        const std::size_t vertex_count =
            canonical_vertex_count(simplices[i], i, result);
        if (result.status != ErrorCode::ok) {
            return result;
        }
        const std::size_t dimension = vertex_count - 1;
        if (dimension > kMaxDimension) {
            return failure(ErrorCode::unsupported_dimension, i, 0,
                           "only dimensions zero through three are supported");
        }
        dimensions[i] = static_cast<std::uint8_t>(dimension);
    }

    std::vector<std::uint32_t> key_order(count);
    std::iota(key_order.begin(), key_order.end(), 0u);
    std::sort(key_order.begin(), key_order.end(),
              KeyOrder{simplices.data()});

    std::array<std::size_t, 4> dimension_counts{0, 0, 0, 0};
    for (std::size_t i = 0; i < count; ++i) {
        ++dimension_counts[dimensions[i]];
    }
    std::array<std::size_t, 5> dim_begin{0, 0, 0, 0, 0};
    for (std::size_t d = 0; d < 4; ++d) {
        dim_begin[d + 1] = dim_begin[d] + dimension_counts[d];
    }
    std::array<std::size_t, 5> dim_end{0, 0, 0, 0, count};
    for (std::size_t d = 0; d < 4; ++d) {
        dim_end[d] = dim_begin[d + 1];
    }

    for (std::size_t pos = 1; pos < count; ++pos) {
        const std::uint32_t previous = key_order[pos - 1];
        const std::uint32_t current = key_order[pos];
        if (dimensions[previous] == dimensions[current] &&
            same_simplex(simplices[previous], simplices[current])) {
            return failure(ErrorCode::duplicate_simplex, current, previous,
                           "the input contains a duplicate simplex");
        }
    }

    std::array<Incidence, 3> incidence;
    for (std::size_t dimension = 0; dimension <= 2; ++dimension) {
        const IncidentBuildResult build = build_incidence(
            simplices.data(), key_order, dim_begin, dim_end, dimension,
            incidence[dimension]);
        if (!build.ok) {
            return failure(build.code, build.simplex, build.related_simplex,
                           build.message);
        }
    }

    // Validate filtration monotonicity while the key order is still available.
    for (std::size_t pos = 0; pos < count; ++pos) {
        const std::uint32_t input = key_order[pos];
        const std::size_t dimension = dimensions[input];
        if (dimension == 0) {
            continue;
        }
        for (std::size_t removed = 0; removed <= dimension; ++removed) {
            const auto key = facet_key(simplices[input], removed);
            const std::size_t facet_pos = find_face_position(
                simplices.data(), key_order, dim_begin[dimension - 1],
                dim_end[dimension - 1], key);
            if (facet_pos == dim_end[dimension - 1]) {
                return failure(ErrorCode::missing_face, input, 0,
                               "a simplex is missing one of its codimension-one faces");
            }
            const std::uint32_t facet_input = key_order[facet_pos];
            if (simplices[facet_input].filtration >
                simplices[input].filtration) {
                return failure(
                    ErrorCode::non_monotone_filtration, input, facet_input,
                    "a simplex has filtration value smaller than one of its faces");
            }
        }
    }

    std::vector<std::uint32_t> key_positions(count);
    for (std::size_t d = 0; d < 4; ++d) {
        for (std::size_t pos = dim_begin[d]; pos < dim_end[d]; ++pos) {
            key_positions[key_order[pos]] =
                static_cast<std::uint32_t>(pos - dim_begin[d]);
        }
    }

    std::sort(key_order.begin(), key_order.end(),
              FiltrationOrder{simplices.data()});
    std::vector<std::uint32_t> filtration_rank(count, 0);
    for (std::size_t rank = 0; rank < count; ++rank) {
        filtration_rank[key_order[rank]] = static_cast<std::uint32_t>(rank);
    }

    // Translate input indices in the incidence lists to filtration ranks.
    for (std::size_t d = 0; d <= 2; ++d) {
        for (std::uint32_t& encoded : incidence[d].rows) {
            const std::uint32_t sign = encoded & kSignBit;
            const std::uint32_t input = encoded & kRankMask;
            encoded = filtration_rank[input] | sign;
        }
        const std::size_t lower_count = dim_end[d] - dim_begin[d];
        for (std::size_t local = 0; local < lower_count; ++local) {
            const std::uint32_t begin = incidence[d].offsets[local];
            const std::uint32_t end = incidence[d].offsets[local + 1];
            std::sort(
                incidence[d].rows.begin() + begin,
                incidence[d].rows.begin() + end,
                [](std::uint32_t lhs, std::uint32_t rhs) noexcept {
                    return (lhs & kRankMask) < (rhs & kRankMask);
                });
        }
    }
    std::vector<std::uint32_t>().swap(filtration_rank);

    std::array<std::vector<std::uint64_t>, 3> column_order;
    for (std::size_t d = 0; d <= 2; ++d) {
        column_order[d].reserve(dim_end[d] - dim_begin[d]);
    }
    for (std::size_t rank_plus_one = count; rank_plus_one > 0;
         --rank_plus_one) {
        const std::size_t rank = rank_plus_one - 1;
        const std::uint32_t input = key_order[rank];
        const std::size_t dimension = dimensions[input];
        if (dimension <= 2) {
            column_order[dimension].push_back(
                (static_cast<std::uint64_t>(rank) << 32) |
                key_positions[input]);
        }
    }
    std::vector<std::uint32_t>().swap(key_positions);
    std::vector<std::uint8_t>().swap(dimensions);

    std::array<std::uint64_t, 3> rank_count{0, 0, 0};
    std::vector<std::uint64_t> cleared((count + 63) / 64, 0);

    std::vector<std::uint32_t> work_rows;
    std::vector<std::uint32_t> work_coefficients;
    std::vector<std::uint32_t> next_rows;
    std::vector<std::uint32_t> next_coefficients;

    for (std::size_t dimension = 0; dimension <= 2; ++dimension) {
        std::vector<std::uint32_t> pivot_column(count, kInvalidIndex);
        StoredColumns stored;
#ifdef GSB_PH_DEBUG_STATS
        std::size_t max_work_size = 0;
#endif
        stored.refs.reserve(dim_end[dimension + 1] - dim_begin[dimension + 1]);
        stored.configure(characteristic, count);
        const std::size_t incidence_entries = incidence[dimension].rows.size();
        std::size_t headroom_divisor = 8;
        if (stored.coefficient_width >= 3) {
            headroom_divisor = dimension == 2 ? 128 : 32;
        }
        stored.reserve(incidence_entries +
                       incidence_entries / headroom_divisor + 1024);

        for (std::uint64_t packed_column : column_order[dimension]) {
            const std::size_t rank = static_cast<std::size_t>(packed_column >> 32);
            const std::uint32_t input = key_order[rank];
            if ((cleared[rank >> 6] & (std::uint64_t{1} << (rank & 63))) != 0) {
                continue;
            }

            const std::size_t local =
                static_cast<std::size_t>(packed_column & 0xffffffffu);
            const std::uint32_t begin = incidence[dimension].offsets[local];
            const std::uint32_t end = incidence[dimension].offsets[local + 1];
            if (begin == end) {
                continue;
            }

            work_rows.resize(static_cast<std::size_t>(end - begin));
            if (characteristic != 2) {
                work_coefficients.resize(work_rows.size());
            }
            for (std::uint32_t i = begin; i < end; ++i) {
                const std::uint32_t encoded = incidence[dimension].rows[i];
                const std::size_t offset = static_cast<std::size_t>(i - begin);
                work_rows[offset] = encoded & kRankMask;
                if (characteristic != 2) {
                    work_coefficients[offset] =
                        (encoded & kSignBit) != 0 ? characteristic - 1u : 1u;
                }
            }

            while (!work_rows.empty()) {
#ifdef GSB_PH_DEBUG_STATS
                max_work_size = std::max(max_work_size, work_rows.size());
#endif
                const std::uint32_t pivot = work_rows.front();
                const std::uint32_t stored_index = pivot_column[pivot];
                if (stored_index == kInvalidIndex) {
                    const ErrorCode append_status = append_normalized_column(
                        stored, work_rows, work_coefficients, characteristic);
                    if (append_status != ErrorCode::ok) {
                        return failure(append_status, input, 0,
                                       "reduced-column storage exceeded its limit");
                    }
                    pivot_column[pivot] =
                        static_cast<std::uint32_t>(stored.refs.size() - 1);
                    ++rank_count[dimension];
                    cleared[pivot >> 6] |=
                        std::uint64_t{1} << (pivot & 63);

                    const double birth = simplices[input].filtration;
                    const double death =
                        simplices[key_order[pivot]].filtration;
                    if (birth > death) {
                        return failure(
                            ErrorCode::internal_error, input, key_order[pivot],
                            "inconsistent filtration order produced a backwards interval");
                    }
                    if (birth < death) {
                        result.barcode.finite[dimension].push_back(
                            Interval{static_cast<std::uint8_t>(dimension),
                                     birth, death});
                    }
                    break;
                }

                const ColumnRef& stored_ref = stored.refs[stored_index];
                std::uint32_t factor = 1u;
                if (characteristic != 2) {
                    const std::uint32_t pivot_coefficient =
                        work_coefficients.front();
                    factor = pivot_coefficient == 0
                                 ? 0u
                                 : characteristic - pivot_coefficient;
                }
                (void)add_scaled_column(
                    work_rows, work_coefficients, next_rows,
                    next_coefficients, stored, stored_ref, factor,
                    characteristic);
            }
        }

#ifdef GSB_PH_DEBUG_STATS
        std::fprintf(stderr,
                     "dim=%zu pivots=%llu stored_columns=%zu stored_entries=%zu "
                     "row_capacity=%zu work_capacity=%zu next_capacity=%zu "
                     "max_work_size=%zu\n",
                     dimension,
                     static_cast<unsigned long long>(rank_count[dimension]),
                     stored.refs.size(), stored.entry_count(),
                     stored.row_data.capacity() / stored.row_width,
                     work_rows.capacity(),
                     next_rows.capacity(), max_work_size);
#endif

        // The rank of the d-th coboundary equals the rank of the (d+1)-st
        // boundary.  The rank count above therefore feeds the exact Betti
        // numbers used for the infinite intervals.
        incidence[dimension] = Incidence{};
        std::vector<std::uint64_t>().swap(column_order[dimension]);
    }

    const std::uint64_t cell_counts[3] = {
        static_cast<std::uint64_t>(dim_end[0] - dim_begin[0]),
        static_cast<std::uint64_t>(dim_end[1] - dim_begin[1]),
        static_cast<std::uint64_t>(dim_end[2] - dim_begin[2])};

    result.barcode.infinite[0] =
        cell_counts[0] >= rank_count[0] ? cell_counts[0] - rank_count[0] : 0;
    result.barcode.infinite[1] =
        cell_counts[1] >= rank_count[0] + rank_count[1]
            ? cell_counts[1] - rank_count[0] - rank_count[1]
            : 0;
    result.barcode.infinite[2] =
        cell_counts[2] >= rank_count[1] + rank_count[2]
            ? cell_counts[2] - rank_count[1] - rank_count[2]
            : 0;

    for (auto& intervals : result.barcode.finite) {
        std::sort(intervals.begin(), intervals.end(),
                  [](const Interval& lhs, const Interval& rhs) noexcept {
                      if (lhs.birth < rhs.birth) {
                          return true;
                      }
                      if (lhs.birth > rhs.birth) {
                          return false;
                      }
                      return lhs.death < rhs.death;
                  });
    }
    return result;
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::ok:
            return "ok";
        case ErrorCode::invalid_argument:
            return "invalid_argument";
        case ErrorCode::missing_face:
            return "missing_face";
        case ErrorCode::duplicate_simplex:
            return "duplicate_simplex";
        case ErrorCode::non_monotone_filtration:
            return "non_monotone_filtration";
        case ErrorCode::composite_modulus:
            return "composite_modulus";
        case ErrorCode::unsupported_dimension:
            return "unsupported_dimension";
        case ErrorCode::non_finite_weight:
            return "non_finite_weight";
        case ErrorCode::too_large:
            return "too_large";
        case ErrorCode::internal_error:
            return "internal_error";
    }
    return "unknown_error";
}

Result compute(std::span<Simplex> simplices,
               std::uint32_t characteristic) noexcept {
    try {
        return compute_impl(simplices, characteristic);
    } catch (const std::bad_alloc&) {
        return failure(ErrorCode::too_large, 0, 0,
                       "memory allocation failed while computing persistence");
    } catch (...) {
        return failure(ErrorCode::internal_error, 0, 0,
                       "unexpected failure while computing persistence");
    }
}

Result compute_copy(std::span<const Simplex> simplices,
                    std::uint32_t characteristic) {
    try {
        std::vector<Simplex> copy(simplices.begin(), simplices.end());
        return compute(std::span<Simplex>(copy), characteristic);
    } catch (const std::bad_alloc&) {
        return failure(ErrorCode::too_large, 0, 0,
                       "memory allocation failed while copying the input");
    }
}

}  // namespace gsb::persistence
