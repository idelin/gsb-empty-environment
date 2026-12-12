#ifndef SYMRA_MODULAR_HPP
#define SYMRA_MODULAR_HPP

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace symra::detail {

using Mod = uint64_t;

struct ModEntry {
    uint32_t col = 0;
    Mod value = 0;
};

using ModRow = std::vector<ModEntry>;
using ModVector = std::vector<ModEntry>;

struct ModSystem {
    uint32_t rows = 0;
    uint32_t cols = 0;
    Mod prime = 0;
    std::vector<ModRow> matrix;
    std::vector<Mod> rhs;
};

struct PivotStep {
    uint32_t col = 0;
    uint32_t row = 0;
};

struct PivotPlan {
    uint64_t prime = 0;
    std::vector<PivotStep> steps;
    std::vector<uint32_t> pivot_columns;
    std::vector<uint32_t> free_columns;
};

struct ModSolution {
    bool consistent = false;
    uint32_t rank = 0;
    std::vector<uint32_t> pivot_columns;
    std::vector<uint32_t> free_columns;
    std::vector<Mod> particular; // dense, length cols
    std::vector<ModVector> kernel_basis;
    PivotPlan plan;
};

enum class ModularStatus {
    Ok,
    BadPrime,
    PlanMismatch,
    InvalidInput,
};

ModularStatus solve_modular(const ModSystem& system, const PivotPlan* fixed_plan,
                            ModSolution& result, std::string* error = nullptr);

uint64_t mod_add(uint64_t a, uint64_t b, uint64_t p);
uint64_t mod_sub(uint64_t a, uint64_t b, uint64_t p);
uint64_t mod_mul(uint64_t a, uint64_t b, uint64_t p);
uint64_t mod_neg(uint64_t a, uint64_t p);
uint64_t mod_inverse(uint64_t a, uint64_t p);
uint64_t mod_pow(uint64_t base, uint64_t exponent, uint64_t p);

bool is_prime_u64(uint64_t value);
uint64_t previous_prime(uint64_t start);

} // namespace symra::detail

#endif
