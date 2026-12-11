#include "gsb/persistent_homology.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ph = gsb::persistence;

namespace {

[[nodiscard]] std::array<std::uint32_t, 4> vertices_of(
    const ph::Simplex& simplex) {
    std::array<std::uint32_t, 4> result{
        ph::kNoVertex, ph::kNoVertex, ph::kNoVertex, ph::kNoVertex};
    const std::size_t count = simplex.vertex_count();
    for (std::size_t i = 0; i < count; ++i) {
        result[i] = simplex.vertices[i];
    }
    return result;
}

[[nodiscard]] std::uint32_t mod_inverse(std::uint32_t value,
                                        std::uint32_t prime) {
    std::uint64_t result = 1;
    std::uint64_t factor = value;
    std::uint32_t exponent = prime - 2;
    while (exponent != 0) {
        if ((exponent & 1u) != 0) {
            result = (result * factor) % prime;
        }
        factor = (factor * factor) % prime;
        exponent >>= 1;
    }
    return static_cast<std::uint32_t>(result);
}

struct ReferenceBarcode {
    std::array<std::vector<std::pair<double, double>>, 3> finite;
    std::array<std::uint64_t, 3> infinite{0, 0, 0};
};

[[nodiscard]] ReferenceBarcode reference_barcode(
    std::vector<ph::Simplex> cells, std::uint32_t prime) {
    const std::size_t count = cells.size();
    for (ph::Simplex& cell : cells) {
        std::vector<std::uint32_t> vertices;
        for (std::uint32_t vertex : cell.vertices) {
            if (vertex != ph::kNoVertex) {
                vertices.push_back(vertex);
            }
        }
        std::sort(vertices.begin(), vertices.end());
        cell.vertices.fill(ph::kNoVertex);
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            cell.vertices[i] = vertices[i];
        }
    }

    std::vector<std::uint32_t> order(count);
    for (std::size_t i = 0; i < count; ++i) {
        order[i] = static_cast<std::uint32_t>(i);
    }
    std::sort(order.begin(), order.end(), [&](std::uint32_t lhs,
                                              std::uint32_t rhs) {
        const ph::Simplex& a = cells[lhs];
        const ph::Simplex& b = cells[rhs];
        if (a.filtration != b.filtration) {
            return a.filtration < b.filtration;
        }
        if (a.dimension() != b.dimension()) {
            return a.dimension() < b.dimension();
        }
        return a.vertices < b.vertices;
    });
    std::vector<std::uint32_t> rank_of(count);
    std::vector<ph::Simplex> sorted;
    sorted.reserve(count);
    for (std::size_t rank = 0; rank < count; ++rank) {
        rank_of[order[rank]] = static_cast<std::uint32_t>(rank);
        sorted.push_back(cells[order[rank]]);
    }
    cells = std::move(sorted);

    auto find_index = [&](const std::array<std::uint32_t, 4>& key,
                          std::size_t dimension) -> std::size_t {
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (cells[i].dimension() == dimension &&
                cells[i].vertices == key) {
                return i;
            }
        }
        std::cerr << "reference: missing face\n";
        std::abort();
    };

    std::array<std::vector<bool>, 4> positive;
    for (std::size_t d = 0; d < 4; ++d) {
        positive[d].assign(cells.size(), false);
    }
    std::array<std::vector<std::uint32_t>, 4> row_pair;
    for (std::size_t d = 0; d < 4; ++d) {
        row_pair[d].assign(cells.size(), ph::kNoVertex);
    }

    for (std::size_t d = 0; d < 4; ++d) {
        if (d == 0) {
            for (std::size_t i = 0; i < count; ++i) {
                if (cells[i].dimension() == 0) {
                    positive[0][i] = true;
                }
            }
            continue;
        }

        std::vector<std::vector<std::uint32_t>> columns;
        std::array<std::vector<std::uint32_t>, 4> reduced;
        (void)reduced;
        std::vector<std::uint32_t> pivot_column(count, ph::kNoVertex);
        std::vector<std::vector<std::uint32_t>> stored;

        for (std::size_t column = 0; column < count; ++column) {
            if (cells[column].dimension() != d) {
                continue;
            }
            std::vector<std::uint32_t> work(count, 0);
            const ph::Simplex& simplex = cells[column];
            for (std::size_t removed = 0; removed <= d; ++removed) {
                auto key = simplex.vertices;
                for (std::size_t i = removed; i < d; ++i) {
                    key[i] = key[i + 1];
                }
                key[d] = ph::kNoVertex;
                const std::size_t row = find_index(key, d - 1);
                const std::uint32_t coefficient =
                    prime == 2 ? 1u : ((removed & 1u) == 0 ? 1u : prime - 1u);
                work[row] = coefficient;
            }

            while (true) {
                std::size_t pivot = count;
                for (std::size_t i = count; i > 0; --i) {
                    if (work[i - 1] != 0) {
                        pivot = i - 1;
                        break;
                    }
                }
                if (pivot == count) {
                    positive[d][column] = true;
                    break;
                }
                if (pivot_column[pivot] == ph::kNoVertex) {
                    const std::uint32_t inverse =
                        prime == 2 ? 1u : mod_inverse(work[pivot], prime);
                    for (std::uint32_t& coefficient : work) {
                        coefficient = static_cast<std::uint32_t>(
                            (static_cast<std::uint64_t>(coefficient) * inverse) %
                            prime);
                    }
                    pivot_column[pivot] = static_cast<std::uint32_t>(stored.size());
                    stored.push_back(work);
                    row_pair[d - 1][pivot] = static_cast<std::uint32_t>(column);
                    break;
                }
                const std::vector<std::uint32_t>& other =
                    stored[pivot_column[pivot]];
                const std::uint32_t factor =
                    prime - work[pivot];
                for (std::size_t row = 0; row <= pivot; ++row) {
                    if (other[row] == 0) {
                        continue;
                    }
                    const std::uint64_t updated =
                        static_cast<std::uint64_t>(work[row]) +
                        (static_cast<std::uint64_t>(factor) * other[row]) % prime;
                    work[row] =
                        static_cast<std::uint32_t>(updated % prime);
                }
            }
        }
    }

    ReferenceBarcode result;
    for (std::size_t d = 0; d <= 2; ++d) {
        for (std::size_t i = 0; i < count; ++i) {
            if (cells[i].dimension() != d) {
                continue;
            }
            if (row_pair[d][i] != ph::kNoVertex) {
                const std::uint32_t death = row_pair[d][i];
                if (cells[i].filtration < cells[death].filtration) {
                    result.finite[d].push_back(
                        {cells[i].filtration, cells[death].filtration});
                }
            } else if (positive[d][i]) {
                ++result.infinite[d];
            }
        }
    }
    for (auto& intervals : result.finite) {
        std::sort(intervals.begin(), intervals.end());
    }
    return result;
}

[[nodiscard]] bool same_barcode(const ph::Result& actual,
                                const ReferenceBarcode& expected) {
    for (std::size_t d = 0; d <= 2; ++d) {
        if (actual.barcode.infinite[d] != expected.infinite[d]) {
            std::cerr << "infinite mismatch in dimension " << d << ": got "
                      << actual.barcode.infinite[d] << ", expected "
                      << expected.infinite[d] << '\n';
            return false;
        }
        if (actual.barcode.finite[d].size() != expected.finite[d].size()) {
            std::cerr << "finite count mismatch in dimension " << d << ": got "
                      << actual.barcode.finite[d].size() << ", expected "
                      << expected.finite[d].size() << '\n';
            return false;
        }
        for (std::size_t i = 0; i < expected.finite[d].size(); ++i) {
            if (actual.barcode.finite[d][i].birth != expected.finite[d][i].first ||
                actual.barcode.finite[d][i].death != expected.finite[d][i].second) {
                std::cerr << "interval mismatch in dimension " << d << " at "
                          << i << ": got ["
                          << actual.barcode.finite[d][i].birth << ", "
                          << actual.barcode.finite[d][i].death << "), expected ["
                          << expected.finite[d][i].first << ", "
                          << expected.finite[d][i].second << ")\n";
                return false;
            }
        }
    }
    return true;
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

[[nodiscard]] ph::Simplex make_simplex(
    std::initializer_list<std::uint32_t> vertices, double weight) {
    return ph::Simplex(vertices, weight);
}

void test_empty_and_vertices() {
    {
        ph::Result result = ph::compute(std::span<ph::Simplex>{}, 2);
        require(result.ok(), "empty complex should succeed");
        require(result.barcode.finite[0].empty(), "empty complex has no intervals");
        require(result.barcode.infinite[0] == 0, "empty complex has no components");
    }
    {
        std::vector<ph::Simplex> cells{
            make_simplex({3}, 0.0),
            make_simplex({1}, 0.0),
            make_simplex({7}, 0.0),
        };
        ph::Result result = ph::compute(cells, 2);
        require(result.ok(), "pure zero-dimensional complex should succeed");
        require(result.barcode.finite[0].empty(), "scattered vertices have no finite pairs");
        require(result.barcode.infinite[0] == 3, "all scattered vertices are essential");
    }
}

void test_single_triangle() {
    auto cells = [] {
        return std::vector<ph::Simplex>{
            make_simplex({0}, 0.0),
            make_simplex({1}, 0.0),
            make_simplex({2}, 0.0),
            make_simplex({0, 1}, 1.0),
            make_simplex({1, 2}, 2.0),
            make_simplex({0, 2}, 3.0),
            make_simplex({0, 1, 2}, 4.0),
        };
    };
    for (std::uint32_t prime : {2u, 3u, 5u, 101u, 257u, 65537u}) {
        auto input = cells();
        const ph::Result result = ph::compute(input, prime);
        require(result.ok(), "filled triangle should succeed");
        require(result.barcode.finite[0].size() == 2,
                "filled triangle has two finite H0 pairs");
        require(result.barcode.finite[1].size() == 1,
                "filled triangle has one finite H1 pair");
        require(result.barcode.finite[1][0].birth == 3.0,
                "H1 is born at the last boundary edge");
        require(result.barcode.finite[1][0].death == 4.0,
                "H1 dies at the triangle");
        require(result.barcode.infinite[0] == 1,
                "filled triangle has one essential component");
        require(result.barcode.infinite[1] == 0,
                "filled triangle has no essential H1");
    }
}

void test_square_and_tetrahedron_boundary() {
    {
        std::vector<ph::Simplex> cells;
        for (std::uint32_t v = 0; v < 4; ++v) {
            cells.push_back(make_simplex({v}, 0.0));
        }
        cells.push_back(make_simplex({0, 1}, 1.0));
        cells.push_back(make_simplex({1, 2}, 2.0));
        cells.push_back(make_simplex({2, 3}, 3.0));
        cells.push_back(make_simplex({0, 3}, 4.0));
        const ph::Result result = ph::compute(cells, 5);
        require(result.ok(), "square boundary should succeed");
        require(result.barcode.finite[1].empty(),
                "unfilled square has no finite H1 interval");
        require(result.barcode.infinite[1] == 1,
                "unfilled square has one essential H1 class");
        require(result.barcode.infinite[0] == 1,
                "unfilled square is connected");
    }
    {
        std::vector<ph::Simplex> cells;
        for (std::uint32_t v = 0; v < 4; ++v) {
            cells.push_back(make_simplex({v}, 0.0));
        }
        std::uint32_t weight = 1;
        for (std::uint32_t i = 0; i < 4; ++i) {
            for (std::uint32_t j = i + 1; j < 4; ++j) {
                cells.push_back(make_simplex({i, j}, weight++));
            }
        }
        for (std::uint32_t i = 0; i < 4; ++i) {
            std::vector<std::uint32_t> face;
            for (std::uint32_t j = 0; j < 4; ++j) {
                if (i != j) {
                    face.push_back(j);
                }
            }
            cells.push_back(make_simplex({face[0], face[1], face[2]}, weight++));
        }
        const ph::Result result = ph::compute(cells, 7);
        require(result.ok(), "tetrahedron boundary should succeed");
        require(result.barcode.infinite[2] == 1,
                "hollow tetrahedron has one essential H2 class");
        require(result.barcode.finite[2].empty(),
                "hollow tetrahedron has no finite H2 intervals");
    }
}

void test_zero_length_cancellation() {
    std::vector<ph::Simplex> cells{
        make_simplex({0}, 1.0),
        make_simplex({1}, 1.0),
        make_simplex({0, 1}, 1.0),
        make_simplex({2}, 1.0),
        make_simplex({1, 2}, 1.0),
        make_simplex({0, 2}, 1.0),
        make_simplex({0, 1, 2}, 1.0),
    };
    const ph::Result result = ph::compute(cells, 3);
    require(result.ok(), "equal-weight filtration should succeed");
    require(result.barcode.finite[0].empty(),
            "zero-length H0 intervals are omitted");
    require(result.barcode.finite[1].empty(),
            "zero-length H1 intervals are omitted");
    require(result.barcode.infinite[0] == 1,
            "equal-weight filled triangle retains one component");
    require(result.barcode.infinite[1] == 0,
            "equal-weight filled triangle has no H1");
}

void test_varied_small_cases() {
    {
        std::vector<ph::Simplex> cells{
            ph::Simplex{{0}, 2.0},
            ph::Simplex{{1}, 2.0},
            ph::Simplex{{2}, 2.0},
            ph::Simplex{{3}, 2.0},
            ph::Simplex{{0, 1}, 2.0},
            ph::Simplex{{0, 2}, 2.0},
            ph::Simplex{{0, 3}, 2.0},
            ph::Simplex{{1, 2}, 2.0},
            ph::Simplex{{1, 3}, 2.0},
            ph::Simplex{{2, 3}, 2.0},
            ph::Simplex{{0, 1, 2}, 2.0},
            ph::Simplex{{0, 1, 3}, 2.0},
            ph::Simplex{{0, 2, 3}, 2.0},
            ph::Simplex{{1, 2, 3}, 2.0},
            ph::Simplex{{0, 1, 2, 3}, 2.0},
        };
        const ph::Result result = ph::compute_copy(cells, 5);
        require(result.ok(), "compute_copy should accept const input");
        require(result.barcode.finite[0].empty() &&
                    result.barcode.finite[1].empty() &&
                    result.barcode.finite[2].empty(),
                "equal-weight full tetrahedron has only zero-length intervals");
        require(result.barcode.infinite[0] == 1,
                "equal-weight full tetrahedron is connected");
        require(result.barcode.infinite[1] == 0 &&
                    result.barcode.infinite[2] == 0,
                "equal-weight full tetrahedron is contractible");
    }
    {
        std::vector<ph::Simplex> cells{
            ph::Simplex{{1000000}, 0.0},
            ph::Simplex{{2000000}, 0.0},
            ph::Simplex{{1000000, 2000000}, 1.0},
            ph::Simplex{{3000000}, 1.0},
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.ok(), "large sparse vertex ids should succeed");
        require(result.barcode.infinite[0] == 2,
                "two disconnected components remain essential");
        require(result.barcode.finite[0].size() == 1,
                "the connected pair produces one finite H0 interval");
    }
    {
        std::vector<ph::Simplex> cells{
            ph::Simplex{{0}, 0.0},
            ph::Simplex{{1}, std::numeric_limits<double>::quiet_NaN()},
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::non_finite_weight,
                "NaN filtration must use non_finite_weight");
    }
    {
        std::vector<ph::Simplex> cells{
            ph::Simplex{{0}, 0.0},
            ph::Simplex{{0, 1}, 1.0},
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::missing_face,
                "an edge with a missing endpoint must use missing_face");
    }
}

void test_errors() {
    {
        std::vector<ph::Simplex> cells{
            make_simplex({0}, 0.0),
            make_simplex({1}, 0.0),
            make_simplex({0, 1}, 1.0),
            make_simplex({1, 0}, 2.0),
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::duplicate_simplex,
                "duplicate simplex must use duplicate_simplex");
    }
    {
        std::vector<ph::Simplex> cells{
            make_simplex({0}, 0.0),
            make_simplex({1}, 0.0),
            make_simplex({2}, 0.0),
            make_simplex({0, 1}, 1.0),
            make_simplex({1, 2}, 1.0),
            make_simplex({0, 1, 2}, 2.0),
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::missing_face,
                "missing edge must use missing_face");
    }
    {
        std::vector<ph::Simplex> cells{
            make_simplex({0}, 1.0),
            make_simplex({1}, 0.0),
            make_simplex({0, 1}, 0.5),
        };
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::non_monotone_filtration,
                "weight below a face must use non_monotone_filtration");
    }
    {
        std::vector<ph::Simplex> cells{make_simplex({0}, 0.0)};
        const ph::Result result = ph::compute(cells, 15);
        require(result.status == ph::ErrorCode::composite_modulus,
                "composite field order must use composite_modulus");
    }
    {
        std::vector<ph::Simplex> cells{make_simplex({0, 0}, 0.0)};
        const ph::Result result = ph::compute(cells, 2);
        require(result.status == ph::ErrorCode::invalid_argument,
                "repeated vertex must use invalid_argument");
    }
}

[[nodiscard]] std::vector<ph::Simplex> random_complex(std::mt19937& rng,
                                                      std::uint32_t vertex_count) {
    std::unordered_set<std::uint32_t> selected;
    const std::uint32_t full_mask = (1u << vertex_count) - 1u;
    for (std::uint32_t mask = 1; mask <= full_mask; ++mask) {
        const std::uint32_t size =
            static_cast<std::uint32_t>(__builtin_popcount(mask));
        if (size > 4) {
            continue;
        }
        if (std::uniform_int_distribution<int>(0, 99)(rng) < 23) {
            for (std::uint32_t sub = mask;; sub = (sub - 1) & mask) {
                selected.insert(sub);
                if (sub == 0) {
                    break;
                }
            }
        }
    }
    if (selected.empty()) {
        for (std::uint32_t v = 0; v < vertex_count; ++v) {
            selected.insert(1u << v);
        }
    }

    std::vector<ph::Simplex> cells;
    for (std::uint32_t mask : selected) {
        if (mask == 0) {
            continue;
        }
        const std::uint32_t size =
            static_cast<std::uint32_t>(__builtin_popcount(mask));
        std::vector<std::uint32_t> vertices;
        for (std::uint32_t v = 0; v < vertex_count; ++v) {
            if ((mask & (1u << v)) != 0) {
                vertices.push_back(v);
            }
        }
        if (std::uniform_int_distribution<int>(0, 1)(rng) != 0) {
            std::reverse(vertices.begin(), vertices.end());
        }
        const double weight =
            static_cast<double>(size * 10 +
                                std::uniform_int_distribution<int>(0, 5)(rng));
        cells.push_back(make_simplex({vertices[0]}, weight));
        ph::Simplex simplex;
        simplex.filtration = weight;
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            simplex.vertices[i] = vertices[i];
        }
        cells.back() = simplex;
    }
    std::shuffle(cells.begin(), cells.end(), rng);
    return cells;
}

void test_random_against_reference() {
    std::mt19937 rng(0x5eeda11u);
    const std::uint32_t primes[] = {2, 3, 5, 7, 11, 257, 65537};
    for (int iteration = 0; iteration < 250; ++iteration) {
        const std::uint32_t vertex_count =
            std::uniform_int_distribution<std::uint32_t>(1, 7)(rng);
        auto cells = random_complex(rng, vertex_count);
        for (std::uint32_t prime : primes) {
            auto mutable_cells = cells;
            const ph::Result actual = ph::compute(mutable_cells, prime);
            require(actual.ok(), "random valid complex should succeed");
            auto reference_cells = cells;
            const ReferenceBarcode expected =
                reference_barcode(std::move(reference_cells), prime);
            if (!same_barcode(actual, expected)) {
                std::cerr << "random failure at iteration " << iteration
                          << ", prime " << prime << ", vertices "
                          << vertex_count << ", cells " << cells.size() << '\n';
                std::exit(1);
            }
        }
    }
}

}  // namespace

int main() {
    test_empty_and_vertices();
    test_single_triangle();
    test_square_and_tetrahedron_boundary();
    test_zero_length_cancellation();
    test_varied_small_cases();
    test_errors();
    test_random_against_reference();
    std::cout << "all persistent homology tests passed\n";
    return 0;
}
