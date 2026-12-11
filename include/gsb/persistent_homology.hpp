#ifndef GSB_PERSISTENT_HOMOLOGY_HPP
#define GSB_PERSISTENT_HOMOLOGY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

namespace gsb::persistence {

inline constexpr std::uint32_t kNoVertex = 0xffffffffu;
inline constexpr std::size_t kMaxDimension = 3;

// A simplex is a set of zero to four vertices.  Unused vertex slots contain
// kNoVertex.  The four-vertex representation keeps the record at 24 bytes,
// which matters for inputs containing millions of simplices.
//
// A simplex may be constructed with its vertices in any order.  compute()
// canonicalizes them in place (ascending vertex id) before doing any work.
struct Simplex {
    std::array<std::uint32_t, 4> vertices{kNoVertex, kNoVertex, kNoVertex, kNoVertex};
    double filtration = 0.0;

    Simplex() = default;

    Simplex(std::initializer_list<std::uint32_t> vertex_list, double weight)
        : filtration(weight) {
        std::size_t i = 0;
        for (std::uint32_t vertex : vertex_list) {
            if (i == vertices.size()) {
                vertices.fill(kNoVertex);
                filtration = weight;
                break;
            }
            vertices[i++] = vertex;
        }
    }

    Simplex(std::array<std::uint32_t, 4> vertex_list, double weight)
        : vertices(vertex_list), filtration(weight) {}

    [[nodiscard]] std::size_t vertex_count() const noexcept {
        std::size_t count = 0;
        while (count < vertices.size() && vertices[count] != kNoVertex) {
            ++count;
        }
        return count;
    }

    [[nodiscard]] std::size_t dimension() const noexcept {
        const std::size_t count = vertex_count();
        return count == 0 ? 0 : count - 1;
    }
};

static_assert(sizeof(Simplex) == 24, "Simplex must remain compact");
using Cell = Simplex;

enum class ErrorCode : std::int32_t {
    ok = 0,
    invalid_argument = 1,
    missing_face = 2,
    duplicate_simplex = 3,
    non_monotone_filtration = 4,
    composite_modulus = 5,
    unsupported_dimension = 6,
    non_finite_weight = 7,
    too_large = 8,
    internal_error = 9
};

using Status = ErrorCode;

struct Error {
    ErrorCode code = ErrorCode::ok;
    std::size_t simplex = 0;
    std::size_t related_simplex = 0;
    std::string message;

    [[nodiscard]] explicit operator bool() const noexcept {
        return code != ErrorCode::ok;
    }
};

[[nodiscard]] const char* error_code_name(ErrorCode code) noexcept;

struct Interval {
    std::uint8_t dimension = 0;
    double birth = 0.0;
    double death = 0.0;
};

struct Barcode {
    // Only dimensions 0, 1 and 2 are requested by the public contract.
    std::array<std::vector<Interval>, 3> finite;
    std::array<std::uint64_t, 3> infinite{0, 0, 0};

    [[nodiscard]] bool operator==(const Barcode&) const = default;
};

struct Result {
    ErrorCode status = ErrorCode::ok;
    Barcode barcode;
    Error error;
    std::uint64_t simplex_count = 0;

    [[nodiscard]] bool ok() const noexcept {
        return status == ErrorCode::ok;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }
};

// Computes persistent homology over F_characteristic.
//
// The input span is mutable because the vertices of every record are sorted
// in place.  The order of records in the span is never changed.
//
// The function is exact in the field arithmetic.  Finite intervals with
// birth == death are omitted (zero-length transient pairs are cancelled).
// The interval lists are returned in lexicographic (birth, death) order.
//
// characteristic must be a prime in [2, 2^32 - 1].  Input simplices must have
// dimension at most three, strictly distinct vertices, all codimension-one
// faces present, no duplicate simplex, and no filtration value smaller than
// any of its faces.
[[nodiscard]] Result compute(std::span<Simplex> simplices,
                             std::uint32_t characteristic) noexcept;

inline Result compute(Simplex* simplices, std::size_t count,
                      std::uint32_t characteristic) noexcept {
    return compute(std::span<Simplex>(simplices, count), characteristic);
}

// Convenience overload for callers that cannot expose mutable storage.  It
// makes one copy; the mutable entry point should be used for large inputs.
[[nodiscard]] Result compute_copy(std::span<const Simplex> simplices,
                                  std::uint32_t characteristic);

inline Result compute_copy(const Simplex* simplices, std::size_t count,
                           std::uint32_t characteristic) {
    return compute_copy(std::span<const Simplex>(simplices, count), characteristic);
}

}  // namespace gsb::persistence

// A short namespace alias for applications that prefer a flatter spelling.
namespace gsb_ph = gsb::persistence;

#endif  // GSB_PERSISTENT_HOMOLOGY_HPP
