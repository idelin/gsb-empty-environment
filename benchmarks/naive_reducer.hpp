#ifndef GSB_BENCH_NAIVE_REDUCER_HPP
#define GSB_BENCH_NAIVE_REDUCER_HPP

#include "gsb/persistent_homology.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace gsb_bench {

// Conventional sparse boundary-matrix reduction: process every column of
// every dimension in increasing filtration order, without clearing, and keep
// all reduced columns.  This is intentionally the straightforward algorithm
// that the production implementation is compared against.
[[nodiscard]] inline std::array<std::uint64_t, 3> naive_rank_counts(
    std::vector<gsb_ph::Simplex> cells, std::uint32_t prime) {
    for (gsb_ph::Simplex& cell : cells) {
        std::vector<std::uint32_t> vertices;
        for (std::uint32_t vertex : cell.vertices) {
            if (vertex != gsb_ph::kNoVertex) {
                vertices.push_back(vertex);
            }
        }
        std::sort(vertices.begin(), vertices.end());
        cell.vertices.fill(gsb_ph::kNoVertex);
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            cell.vertices[i] = vertices[i];
        }
    }
    std::sort(cells.begin(), cells.end(), [](const auto& lhs, const auto& rhs) {
        if (lhs.filtration != rhs.filtration) {
            return lhs.filtration < rhs.filtration;
        }
        if (lhs.dimension() != rhs.dimension()) {
            return lhs.dimension() < rhs.dimension();
        }
        return lhs.vertices < rhs.vertices;
    });

    const std::size_t n = cells.size();
    std::map<std::array<std::uint32_t, 4>, std::uint32_t> index_of;
    for (std::size_t i = 0; i < n; ++i) {
        index_of.emplace(cells[i].vertices, static_cast<std::uint32_t>(i));
    }

    struct Column {
        std::vector<std::uint32_t> rows;
        std::vector<std::uint32_t> coefficients;
    };
    std::array<std::uint64_t, 3> ranks{0, 0, 0};
    std::vector<std::uint32_t> pivot_column(n, gsb_ph::kNoVertex);
    std::vector<Column> stored;

    for (std::size_t dimension = 1; dimension <= 3; ++dimension) {
        std::fill(pivot_column.begin(), pivot_column.end(), gsb_ph::kNoVertex);
        stored.clear();
        for (std::size_t column_index = 0; column_index < n; ++column_index) {
            const gsb_ph::Simplex& simplex = cells[column_index];
            if (simplex.dimension() != dimension) {
                continue;
            }
            Column work;
            for (std::size_t removed = 0; removed <= dimension; ++removed) {
                auto key = simplex.vertices;
                for (std::size_t i = removed; i < dimension; ++i) {
                    key[i] = key[i + 1];
                }
                key[dimension] = gsb_ph::kNoVertex;
                const std::uint32_t row = index_of.at(key);
                work.rows.push_back(row);
                if (prime != 2) {
                    work.coefficients.push_back(
                        (removed & 1u) == 0 ? 1u : prime - 1u);
                }
            }
            std::sort(work.rows.begin(), work.rows.end());

            while (!work.rows.empty()) {
                const std::uint32_t pivot = work.rows.back();
                const std::uint32_t other_index = pivot_column[pivot];
                if (other_index == gsb_ph::kNoVertex) {
                    if (prime != 2 && work.coefficients.back() != 1) {
                        std::uint64_t inverse = 1;
                        std::uint64_t base = work.coefficients.back();
                        std::uint32_t exponent = prime - 2;
                        while (exponent != 0) {
                            if ((exponent & 1u) != 0) {
                                inverse = (inverse * base) % prime;
                            }
                            base = (base * base) % prime;
                            exponent >>= 1;
                        }
                        for (std::uint32_t& coefficient : work.coefficients) {
                            coefficient = static_cast<std::uint32_t>(
                                (static_cast<std::uint64_t>(coefficient) *
                                 inverse) %
                                prime);
                        }
                    }
                    pivot_column[pivot] =
                        static_cast<std::uint32_t>(stored.size());
                    stored.push_back(std::move(work));
                    ++ranks[dimension - 1];
                    break;
                }

                const Column& other = stored[other_index];
                const std::uint32_t factor =
                    prime == 2 ? 1u : prime - work.coefficients.back();
                Column next;
                next.rows.reserve(work.rows.size() + other.rows.size());
                if (prime != 2) {
                    next.coefficients.reserve(work.rows.size() +
                                              other.rows.size());
                }
                std::size_t i = 0;
                std::size_t j = 0;
                while (i < work.rows.size() && j < other.rows.size()) {
                    if (work.rows[i] < other.rows[j]) {
                        next.rows.push_back(work.rows[i]);
                        if (prime != 2) {
                            next.coefficients.push_back(work.coefficients[i]);
                        }
                        ++i;
                    } else if (other.rows[j] < work.rows[i]) {
                        next.rows.push_back(other.rows[j]);
                        if (prime != 2) {
                            next.coefficients.push_back(static_cast<std::uint32_t>(
                                (static_cast<std::uint64_t>(factor) *
                                 other.coefficients[j]) %
                                prime));
                        }
                        ++j;
                    } else {
                        if (prime != 2) {
                            const std::uint64_t sum =
                                static_cast<std::uint64_t>(work.coefficients[i]) +
                                (static_cast<std::uint64_t>(factor) *
                                 other.coefficients[j]) %
                                    prime;
                            const std::uint32_t coefficient =
                                static_cast<std::uint32_t>(sum % prime);
                            if (coefficient != 0) {
                                next.rows.push_back(work.rows[i]);
                                next.coefficients.push_back(coefficient);
                            }
                        }
                        ++i;
                        ++j;
                    }
                }
                while (i < work.rows.size()) {
                    next.rows.push_back(work.rows[i]);
                    if (prime != 2) {
                        next.coefficients.push_back(work.coefficients[i]);
                    }
                    ++i;
                }
                while (j < other.rows.size()) {
                    next.rows.push_back(other.rows[j]);
                    if (prime != 2) {
                        next.coefficients.push_back(static_cast<std::uint32_t>(
                            (static_cast<std::uint64_t>(factor) *
                             other.coefficients[j]) %
                            prime));
                    }
                    ++j;
                }
                work = std::move(next);
            }
        }
    }
    return ranks;
}

}  // namespace gsb_bench

#endif  // GSB_BENCH_NAIVE_REDUCER_HPP
