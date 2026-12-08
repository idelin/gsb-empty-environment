#pragma once

#include <stdexcept>
#include <string>

namespace spgemm {

// Root exception type for every contract violation detected by the library.
class SparseError : public std::runtime_error {
public:
    explicit SparseError(const std::string& message) : std::runtime_error(message) {}
    explicit SparseError(const char* message) : std::runtime_error(message) {}
};

// A matrix has a zero dimension (0 rows or 0 columns) or an otherwise invalid shape.
class DimensionError : public SparseError {
public:
    using SparseError::SparseError;
};

// An operand has zero stored non-zeros (nnz == 0) while having a positive shape.
class EmptyMatrixError : public SparseError {
public:
    using SparseError::SparseError;
};

// The inner dimensions of A and B do not agree for A * B.
class ShapeMismatchError : public SparseError {
public:
    using SparseError::SparseError;
};

// A 64-bit index/offset/count cannot be represented by the int32_t index type.
class IndexOverflowError : public SparseError {
public:
    using SparseError::SparseError;
};

// A compressed structure (row_ptr/col or col_ptr/row) violates the CSR/CSC invariant.
class InvalidStructureError : public SparseError {
public:
    using SparseError::SparseError;
};

}  // namespace spgemm
