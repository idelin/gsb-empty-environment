#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace gsb {

/// Return codes.  Zero is success; every non-zero value is a stable, explicit
/// error category that callers can branch on.
enum class ErrorCode : int {
    Ok = 0,
    InvalidArgument = 1,
    InvalidRange = 2,
    NonFiniteInput = 3,
    ConvergenceFailure = 4,
    OutputOverflow = 5,
    SinkFailure = 6,
};

const char* errorCodeName(ErrorCode code) noexcept;
std::string errorCodeMessage(ErrorCode code);

/// Inclusive closed ordinal interval.  Ranks are one-based and refer to the
/// ascending full spectrum, e.g. ClosedRange{1, n} requests all pairs.
struct ClosedRange {
    std::size_t first = 1;
    std::size_t last = 1;

    static ClosedRange oneBased(std::size_t first, std::size_t last) noexcept {
        return {first, last};
    }

    /// Convenience factory for zero-based inclusive C++ ranks.
    static ClosedRange zeroBasedInclusive(std::size_t firstZeroBased,
                                          std::size_t lastZeroBased) noexcept {
        return {firstZeroBased + 1, lastZeroBased + 1};
    }
};

struct SolveOptions {
    /// When false, the complete spectrum is returned.
    bool hasRange = false;
    ClosedRange range{1, 1};

    /// Number of deterministic inverse-iteration refinement rounds per vector.
    int refinementRounds = 2;

    /// Orthogonalization passes used for closely spaced eigenvalues.
    int orthogonalizationPasses = 2;
};

struct EigenResult {
    ErrorCode error = ErrorCode::Ok;
    std::string message;

    std::size_t order = 0;
    std::size_t count = 0;

    /// Ascending selected eigenvalues, in the scaled original matrix units.
    std::vector<double> eigenvalues;

    /// Column-major orthonormal eigenvector matrix.
    /// `eigenvectors[column * order + row]` is component `row` of column
    /// `column`; `count == eigenvalues.size()`.
    std::vector<double> eigenvectors;
};

/// Receives eigenvectors in ascending requested-rank order.  Implementations
/// must copy `vector` if they need it after the callback returns.
class EigenvectorSink {
public:
    virtual ~EigenvectorSink() = default;

    /// @param outputIndex Zero-based column index in the requested result.
    /// @param rankOneBased Rank of this eigenvalue in the full ascending spectrum.
    virtual bool writeEigenvector(std::size_t outputIndex,
                                  std::size_t rankOneBased,
                                  double eigenvalue,
                                  const double* vector,
                                  std::size_t order) = 0;

    virtual bool flush() { return true; }
};

/// Solve a real symmetric tridiagonal matrix.
///
/// @param diagonal       Length `n`, main diagonal.
/// @param offDiagonal    Length at least `n - 1`; `offDiagonal[i]` is the
///                       symmetric coupling between rows `i` and `i + 1`.
/// @param order          Matrix order `n`.
/// @param range          Optional one-based closed rank interval.  Nullptr or
///                       an options object without a range requests all.
/// @param result         Receives eigenvalues and column-major vectors.
///
/// The in-memory vector matrix requires `n * count` doubles.  For a 50,000
/// order full spectrum this is about 20 GiB; use `solveStreaming` plus a
/// file or incremental sink for that case.
ErrorCode solveTridiagonal(const double* diagonal,
                          const double* offDiagonal,
                          std::size_t order,
                          const ClosedRange* range,
                          EigenResult& result);

ErrorCode solveTridiagonal(const double* diagonal,
                          const double* offDiagonal,
                          std::size_t order,
                          const SolveOptions& options,
                          EigenResult& result);

/// Streaming entry point.  Only O(n + cluster workspace) numerical storage is
/// retained by the solver itself; the sink decides where vectors go.
ErrorCode solveTridiagonalStreaming(const double* diagonal,
                                    const double* offDiagonal,
                                    std::size_t order,
                                    const SolveOptions& options,
                                    EigenvectorSink& sink,
                                    std::vector<double>* selectedEigenvalues = nullptr,
                                    std::vector<std::size_t>* selectedRanks = nullptr);

/// A sink that stores all vectors in a column-major `EigenResult`.
class MemoryEigenvectorSink final : public EigenvectorSink {
public:
    MemoryEigenvectorSink(EigenResult& result, std::size_t order, std::size_t count);

    bool writeEigenvector(std::size_t outputIndex,
                          std::size_t rankOneBased,
                          double eigenvalue,
                          const double* vector,
                          std::size_t order) override;
    bool flush() override;

private:
    EigenResult& result_;
    std::size_t order_;
};

/// Writes raw little-endian IEEE-754 doubles, one column after another.
/// The file contains exactly `order * count` doubles and no header.
class BinaryFileEigenvectorSink final : public EigenvectorSink {
public:
    explicit BinaryFileEigenvectorSink(const std::string& path);
    ~BinaryFileEigenvectorSink() override;

    bool writeEigenvector(std::size_t outputIndex,
                          std::size_t rankOneBased,
                          double eigenvalue,
                          const double* vector,
                          std::size_t order) override;
    bool flush() override;
    bool good() const noexcept;
    const std::string& error() const noexcept;

private:
    void* fileHandle_ = nullptr;  // std::FILE* kept out of the public header
    std::string error_;
};

}  // namespace gsb
