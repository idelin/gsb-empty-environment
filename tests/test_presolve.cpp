#include "sparse_presolve/presolve.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace sparse_presolve;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* expression, int line)
{
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

bool close(double a, double b, double tolerance = 1e-9)
{
    return std::fabs(a - b) <=
           tolerance * std::max({1.0, std::fabs(a), std::fabs(b)});
}

Model make_model(Index rows, Index cols,
                 const std::vector<std::vector<std::pair<Index, double>>>& row_values,
                 std::vector<double> row_lo, std::vector<double> row_hi,
                 std::vector<double> col_lo, std::vector<double> col_hi,
                 std::vector<double> objective, bool minimize = true)
{
    std::vector<Index> rr;
    std::vector<Index> cc;
    std::vector<double> vv;
    for (Index i = 0; i < rows; ++i) {
        for (const auto& [j, a] : row_values[i]) {
            rr.push_back(i);
            cc.push_back(j);
            vv.push_back(a);
        }
    }
    Model model;
    model.A = Matrix::from_triplets(rows, cols, rr, cc, vv);
    model.row_lower = std::move(row_lo);
    model.row_upper = std::move(row_hi);
    model.col_lower = std::move(col_lo);
    model.col_upper = std::move(col_hi);
    model.objective = std::move(objective);
    model.minimize = minimize;
    return model;
}

void test_fixed_and_postsolve()
{
    Model model = make_model(
        1, 2, {{{0, 1.0}, {1, 1.0}}}, {5.0}, {kInf}, {2.0, 0.0}, {2.0, 10.0},
        {1.0, 1.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Optimal);
    CHECK(result.stats.fixed_columns == 1);
    CHECK(result.reduced.A.cols == 0);
    CHECK(close(result.objective_offset, 5.0));
    PostsolveResult post = result.postsolve({});
    CHECK(post.valid_input);
    CHECK(post.feasible());
    CHECK(post.x.size() == 2);
    CHECK(close(post.x[0], 2.0));
    CHECK(close(post.x[1], 3.0));
    CHECK(close(post.objective, 5.0));
}

void test_empty_columns()
{
    Model model = make_model(
        0, 2, {}, {}, {}, {1.0, -kInf}, {5.0, kInf}, {1.0, 0.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Optimal);
    CHECK(result.stats.empty_columns == 2);
    PostsolveResult post = result.postsolve({});
    CHECK(post.valid_input);
    CHECK(close(post.x[0], 1.0));
    CHECK(close(post.x[1], 0.0));
    CHECK(close(post.objective, 1.0));
}

void test_unbounded()
{
    Model model = make_model(
        0, 1, {}, {}, {}, {-kInf}, {kInf}, {1.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Unbounded);
    CHECK(result.unbounded_column.has_value());
    CHECK(result.unbounded_ray.size() == 1);
    CHECK(close(result.unbounded_ray[0], -1.0));
}

void test_infeasible_cases()
{
    {
        Model model = make_model(
            1, 1, {{}}, {1.0}, {kInf}, {0.0}, {1.0}, {1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}, {1, 1.0}}}, {3.0}, {kInf}, {0.0, 0.0},
            {1.0, 1.0}, {1.0, 1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            2, 1, {{{0, 1.0}}, {{0, 1.0}}}, {2.0, -kInf}, {kInf, 1.0},
            {0.0}, {10.0}, {1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            1, 1, {{{0, 2.0}}}, {4.0}, {kInf}, {0.0}, {1.0}, {1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            1, 1, {{{0, 1e12}}}, {2e12}, {kInf}, {0.0}, {1.0}, {1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
}

void test_redundant_and_tightening()
{
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}, {1, 1.0}}}, {-kInf}, {3.0}, {0.0, 0.0},
            {1.0, 1.0}, {1.0, 1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Optimal);
        CHECK(result.stats.redundant_rows == 1);
        PostsolveResult post = result.postsolve({});
        CHECK(post.valid_input);
        CHECK(close(post.objective, 0.0));
    }
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}, {1, 1.0}}}, {5.0}, {kInf}, {0.0, 0.0},
            {5.0, 5.0}, {1.0, 2.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Reduced);
        PostsolveResult post = result.postsolve({5.0, 0.0});
        CHECK(post.valid_input);
        CHECK(post.feasible());
        CHECK(close(post.objective, 5.0));
    }
}

void test_active_reduced_postsolve()
{
    Model model = make_model(
        1, 2, {{{0, 1.0}, {1, 1.0}}}, {5.0}, {kInf}, {0.0, 0.0},
        {10.0, 10.0}, {1.0, 2.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Reduced);
    CHECK(result.reduced.A.rows == 1);
    CHECK(result.reduced.A.cols == 2);
    CHECK(result.col_map.size() == 2);
    PostsolveResult post = result.postsolve({2.0, 3.0});
    CHECK(post.valid_input);
    CHECK(post.feasible());
    CHECK(close(post.objective, 8.0));
    CHECK(close(post.max_absolute_row_violation, 0.0, 1e-12));
}

void test_maximization()
{
    Model model = make_model(
        0, 1, {}, {}, {}, {1.0}, {2.0}, {-1.0}, false);
    Result result = presolve(model);
    CHECK(result.status == Status::Optimal);
    PostsolveResult post = result.postsolve({});
    CHECK(post.valid_input);
    CHECK(close(post.x[0], 0.0) == false);
    CHECK(close(post.x[0], 1.0));
    CHECK(close(post.objective, -1.0));
}

void test_large_dynamic_range()
{
    Model model = make_model(
        1, 2, {{{0, 1e12}, {1, 1.0}}}, {1e12 * 1e12}, {1e12 * 1e12}, {1e12, 0.0},
        {1e12, 1.0}, {1.0, 1.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Optimal);
    PostsolveResult post = result.postsolve({});
    CHECK(post.valid_input);
    if (post.valid_input) {
        CHECK(post.feasible(1e-9));
        CHECK(close(post.x[0], 1e12));
        CHECK(close(post.x[1], 0.0));
    }
}

void test_free_column()
{
    Model model = make_model(
        1, 2, {{{0, 1.0}, {1, 1.0}}}, {2.0}, {kInf}, {0.0, -kInf},
        {10.0, kInf}, {1.0, 0.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Reduced);
    CHECK(result.reduced.col_lower.size() == 2);
    CHECK(std::isinf(result.reduced.col_lower[1]) &&
          result.reduced.col_lower[1] < 0.0);
    PostsolveResult post = result.postsolve({2.0, 0.0});
    CHECK(post.valid_input);
    CHECK(post.feasible());
    CHECK(close(post.objective, 2.0));
}

void test_free_equality_elimination()
{
    Model model = make_model(
        1, 2, {{{0, 1.0}, {1, 2.0}}}, {4.0}, {4.0}, {-kInf, 0.0},
        {kInf, 10.0}, {1.0, 1.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Optimal);
    CHECK(result.stats.free_columns == 1);
    PostsolveResult post = result.postsolve({});
    CHECK(post.valid_input);
    CHECK(post.feasible());
    CHECK(close(post.x[0], -16.0));
    CHECK(close(post.x[1], 10.0));
    CHECK(close(post.objective, -6.0));
}

void test_free_elimination_with_remaining_columns()
{
    Model model = make_model(
        2, 3,
        {{{0, 1.0}, {1, 1.0}, {2, 1.0}}, {{1, 1.0}, {2, 1.0}}},
        {4.0, 1.0}, {4.0, kInf}, {-kInf, 0.0, 0.0},
        {kInf, 10.0, 10.0}, {0.0, 1.0, 1.0});
    Result result = presolve(model);
    CHECK(result.status == Status::Reduced);
    CHECK(result.stats.free_columns == 1);
    CHECK(result.reduced.A.rows == 1);
    CHECK(result.reduced.A.cols == 2);
    PostsolveResult post = result.postsolve({1.0, 0.0});
    CHECK(post.valid_input);
    CHECK(post.feasible());
    CHECK(close(post.x[0], 3.0));
    CHECK(close(post.objective, 1.0));
}

void test_status_precedence()
{
    {
        Model model = make_model(
            1, 2, {{}}, {1.0}, {kInf}, {-kInf, 0.0}, {kInf, 1.0},
            {1.0, 0.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}}}, {0.0}, {2.0}, {0.0, -kInf}, {1.0, kInf},
            {0.0, 1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Unbounded);
    }
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}, {1, 1.0}}}, {0.0}, {kInf}, {-kInf, -1.0},
            {kInf, 1.0}, {-1.0, 0.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Unbounded);
        CHECK(result.unbounded_column.has_value());
        if (result.unbounded_column.has_value()) {
            CHECK(result.unbounded_ray[*result.unbounded_column] > 0.0);
        }
    }
    {
        Model model = make_model(
            1, 2, {{{0, 1.0}, {1, 1.0}}}, {1.0}, {kInf}, {0.0, 0.0},
            {kInf, kInf}, {-1.0, 0.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Unbounded);
        CHECK(result.unbounded_column.has_value());
        if (result.unbounded_column.has_value()) {
            CHECK(result.unbounded_ray[*result.unbounded_column] > 0.0);
        }
    }
    {
        Model model = make_model(
            1, 1, {{{0, 1.0}}}, {0.0}, {kInf}, {-kInf}, {kInf}, {1.0},
            false);
        Result result = presolve(model);
        CHECK(result.status == Status::Unbounded);
        CHECK(result.unbounded_column.has_value());
        if (result.unbounded_column.has_value()) {
            CHECK(result.unbounded_ray[*result.unbounded_column] > 0.0);
        }
    }
    {
        Model model = make_model(
            2, 2,
            {{{0, 1.0}, {1, 1.0}}, {{0, 1.0}, {1, 1.0}}},
            {1.0, 2.0}, {1.0, 2.0}, {-kInf, -kInf}, {kInf, kInf},
            {1.0, 1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            2, 2,
            {{{0, 1.0}, {1, 1.0}}, {{0, 1e12}, {1, 1e12}}},
            {1.0, 2.0}, {1.0, 2.0}, {0.0, 0.0}, {10.0, 10.0},
            {1.0, 1.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
    {
        Model model = make_model(
            3, 2,
            {{{0, 1.0}, {1, 1.0}}, {{0, 1.0}, {1, -1.0}}, {{0, 1.0}}},
            {1.0, 0.0, 5.0}, {1.0, 0.0, 5.0}, {-kInf, -kInf},
            {kInf, kInf}, {0.0, 0.0});
        Result result = presolve(model);
        CHECK(result.status == Status::Infeasible);
    }
}

struct LinearSystemResult {
    bool unique = false;
    std::vector<double> x;
};

LinearSystemResult solve_square(std::vector<std::vector<double>> matrix,
                                std::vector<double> rhs)
{
    const std::size_t n = rhs.size();
    for (std::size_t col = 0; col < n; ++col) {
        std::size_t pivot = col;
        for (std::size_t row = col + 1; row < n; ++row) {
            if (std::fabs(matrix[row][col]) > std::fabs(matrix[pivot][col])) {
                pivot = row;
            }
        }
        if (std::fabs(matrix[pivot][col]) < 1e-12) {
            return {};
        }
        std::swap(matrix[pivot], matrix[col]);
        std::swap(rhs[pivot], rhs[col]);
        const double scale = matrix[col][col];
        for (std::size_t k = col; k < n; ++k) {
            matrix[col][k] /= scale;
        }
        rhs[col] /= scale;
        for (std::size_t row = 0; row < n; ++row) {
            if (row == col) {
                continue;
            }
            const double factor = matrix[row][col];
            if (factor == 0.0) {
                continue;
            }
            for (std::size_t k = col; k < n; ++k) {
                matrix[row][k] -= factor * matrix[col][k];
            }
            rhs[row] -= factor * rhs[col];
        }
    }
    return {true, std::move(rhs)};
}

bool model_feasible_at(const Model& model, const std::vector<double>& x,
                       double tolerance = 1e-7)
{
    for (Index i = 0; i < model.A.rows; ++i) {
        long double activity = 0.0L;
        for (Offset p = model.A.row_ptr[i];
             p < model.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
            activity += static_cast<long double>(
                            model.A.value[static_cast<std::size_t>(p)]) *
                        x[model.A.col_ind[static_cast<std::size_t>(p)]];
        }
        if (std::isfinite(model.row_lower[i]) &&
            activity < model.row_lower[i] - tolerance) {
            return false;
        }
        if (std::isfinite(model.row_upper[i]) &&
            activity > model.row_upper[i] + tolerance) {
            return false;
        }
    }
    for (Index j = 0; j < model.A.cols; ++j) {
        if (x[j] < model.col_lower[j] - tolerance ||
            x[j] > model.col_upper[j] + tolerance) {
            return false;
        }
    }
    return true;
}

struct ReferenceOptimum {
    bool feasible = false;
    double objective = 0.0;
    std::vector<double> x;
};

ReferenceOptimum solve_by_vertices(const Model& model)
{
    struct Plane {
        std::vector<double> a;
        double b = 0.0;
    };
    std::vector<Plane> planes;
    for (Index i = 0; i < model.A.rows; ++i) {
        std::vector<double> a(model.A.cols, 0.0);
        for (Offset p = model.A.row_ptr[i];
             p < model.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
            a[model.A.col_ind[static_cast<std::size_t>(p)]] =
                model.A.value[static_cast<std::size_t>(p)];
        }
        if (std::isfinite(model.row_lower[i])) {
            planes.push_back({a, model.row_lower[i]});
        }
        if (std::isfinite(model.row_upper[i])) {
            planes.push_back({a, model.row_upper[i]});
        }
    }
    for (Index j = 0; j < model.A.cols; ++j) {
        std::vector<double> a(model.A.cols, 0.0);
        a[j] = 1.0;
        if (std::isfinite(model.col_lower[j])) {
            planes.push_back({a, model.col_lower[j]});
        }
        if (std::isfinite(model.col_upper[j])) {
            planes.push_back({a, model.col_upper[j]});
        }
    }
    const std::size_t n = model.A.cols;
    ReferenceOptimum best;
    if (n == 0) {
        best.feasible = true;
        best.objective = model.objective_offset;
        best.x.clear();
        return best;
    }
    if (planes.size() < n) {
        return best;
    }
    std::vector<std::size_t> choice(n);
    std::function<void(std::size_t, std::size_t)> visit =
        [&](std::size_t start, std::size_t depth) {
            if (depth == n) {
                std::vector<std::vector<double>> matrix(
                    n, std::vector<double>(n, 0.0));
                std::vector<double> rhs(n, 0.0);
                for (std::size_t r = 0; r < n; ++r) {
                    matrix[r] = planes[choice[r]].a;
                    rhs[r] = planes[choice[r]].b;
                }
                LinearSystemResult solution =
                    solve_square(std::move(matrix), std::move(rhs));
                if (!solution.unique ||
                    !model_feasible_at(model, solution.x)) {
                    return;
                }
                double objective = model.objective_offset;
                for (Index j = 0; j < model.A.cols; ++j) {
                    objective += model.objective[j] * solution.x[j];
                }
                if (!best.feasible ||
                    (model.minimize ? objective < best.objective
                                    : objective > best.objective)) {
                    best.feasible = true;
                    best.objective = objective;
                    best.x = solution.x;
                }
                return;
            }
            for (std::size_t p = start; p < planes.size(); ++p) {
                choice[depth] = p;
                visit(p + 1, depth + 1);
            }
        };
    visit(0, 0);
    return best;
}

void test_random_against_vertex_reference()
{
    std::mt19937 rng(0x5eed1234u);
    std::uniform_int_distribution<int> row_count(0, 5);
    std::uniform_int_distribution<int> col_count(1, 3);
    std::uniform_int_distribution<int> coefficient(-4, 4);
    std::uniform_int_distribution<int> bound(-3, 3);
    std::uniform_int_distribution<int> rhs(-10, 10);
    std::uniform_int_distribution<int> sense(0, 2);
    std::uniform_int_distribution<int> objective_value(-3, 3);

    for (int trial = 0; trial < 250; ++trial) {
        const Index rows = static_cast<Index>(row_count(rng));
        const Index cols = static_cast<Index>(col_count(rng));
        std::vector<std::vector<std::pair<Index, double>>> row_values(rows);
        std::vector<double> row_lo(rows), row_hi(rows);
        for (Index i = 0; i < rows; ++i) {
            for (Index j = 0; j < cols; ++j) {
                const int a = coefficient(rng);
                if (a != 0) {
                    row_values[i].push_back({j, static_cast<double>(a)});
                }
            }
            const int b = rhs(rng);
            switch (sense(rng)) {
            case 0:
                row_lo[i] = -kInf;
                row_hi[i] = b;
                break;
            case 1:
                row_lo[i] = b;
                row_hi[i] = kInf;
                break;
            default:
                row_lo[i] = b;
                row_hi[i] = b;
                break;
            }
        }
        std::vector<double> col_lo(cols), col_hi(cols), objective(cols);
        for (Index j = 0; j < cols; ++j) {
            int lo = bound(rng);
            int hi = bound(rng);
            if (lo > hi) {
                std::swap(lo, hi);
            }
            if ((rng() % 11) == 0) {
                hi = lo;
            }
            col_lo[j] = lo;
            col_hi[j] = hi;
            objective[j] = objective_value(rng);
        }
        const bool minimize = (rng() & 1u) != 0;
        Model model = make_model(rows, cols, row_values, row_lo, row_hi,
                                 col_lo, col_hi, objective, minimize);
        ReferenceOptimum reference = solve_by_vertices(model);
        Result result = presolve(model);

        if (!reference.feasible) {
            CHECK(result.status == Status::Infeasible);
            continue;
        }
        CHECK(result.status != Status::Infeasible);
        CHECK(result.status != Status::Unbounded);
        if (result.status == Status::Infeasible ||
            result.status == Status::Unbounded) {
            continue;
        }
        double reduced_objective = result.objective_offset;
        std::vector<double> reduced_solution;
        if (result.status == Status::Reduced) {
            ReferenceOptimum reduced_reference =
                solve_by_vertices(result.reduced);
            CHECK(reduced_reference.feasible);
            if (!reduced_reference.feasible) {
                continue;
            }
            reduced_objective = reduced_reference.objective;
            reduced_solution = reduced_reference.x;
        }
        CHECK(close(reduced_objective, reference.objective, 1e-8));
        std::vector<double> reduced_x;
        if (result.status == Status::Reduced) {
            reduced_x = std::move(reduced_solution);
        }
        PostsolveResult post = result.postsolve(reduced_x);
        CHECK(post.valid_input);
        if (post.valid_input) {
            CHECK(post.feasible(1e-7));
            CHECK(close(post.objective, reference.objective, 1e-8));
        }
    }
}

}  // namespace

int main()
{
    test_fixed_and_postsolve();
    test_empty_columns();
    test_unbounded();
    test_infeasible_cases();
    test_redundant_and_tightening();
    test_active_reduced_postsolve();
    test_maximization();
    test_large_dynamic_range();
    test_free_column();
    test_free_equality_elimination();
    test_free_elimination_with_remaining_columns();
    test_status_precedence();
    test_random_against_vertex_reference();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
