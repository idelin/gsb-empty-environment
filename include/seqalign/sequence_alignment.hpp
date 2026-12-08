#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace seqalign {

using Symbol = std::int32_t;
using Score = std::int64_t;

class SequenceAlignmentError : public std::runtime_error {
public:
    explicit SequenceAlignmentError(const std::string& message)
        : std::runtime_error(message) {}
};

class EmptySequenceError final : public SequenceAlignmentError {
public:
    explicit EmptySequenceError(const std::string& message)
        : SequenceAlignmentError(message) {}
};

class InvalidScoreError final : public SequenceAlignmentError {
public:
    explicit InvalidScoreError(const std::string& message)
        : SequenceAlignmentError(message) {}
};

class OverflowError final : public SequenceAlignmentError {
public:
    explicit OverflowError(const std::string& message)
        : SequenceAlignmentError(message) {}
};

// Signed affine-gap contributions.
//
// A maximal gap run of length k contributes:
//   open + (k - 1) * extend
// where open is added by the first gap column and extend by every later
// column. Typical DNA/host-code scores use negative values, e.g.
// GapParameters{-5, -1} for a first gap residue cost of 5 and each extra
// residue cost of 1.
struct GapParameters {
    Score open = -5;
    Score extend = -1;

    static GapParameters fromPenalties(Score first_penalty,
                                       Score extension_penalty) {
        return GapParameters{-first_penalty, -extension_penalty};
    }
};

// Dense row-major substitution table:
// table[a * alphabet_size + b] is the score for pairing Symbol a with b.
class ScoreTable {
public:
    ScoreTable() = default;

    ScoreTable(int alphabet_size, std::vector<Score> values);

    static ScoreTable identity(int alphabet_size,
                               Score match = 2,
                               Score mismatch = -1);

    // Symbol ids 0=A, 1=C, 2=G, 3=T (and U is accepted as T by callers that
    // encode it as id 3).
    static ScoreTable dna(Score match = 2, Score mismatch = -1);

    int alphabet_size() const noexcept { return alphabet_size_; }
    const std::vector<Score>& values() const noexcept { return values_; }

    bool contains(Symbol symbol) const noexcept {
        return symbol >= 0 && symbol < static_cast<Symbol>(alphabet_size_);
    }

    Score operator()(Symbol left, Symbol right) const;
    Score at_unchecked(Symbol left, Symbol right) const noexcept {
        return values_[static_cast<std::size_t>(left) *
                            static_cast<std::size_t>(alphabet_size_) +
                        static_cast<std::size_t>(right)];
    }

private:
    int alphabet_size_ = 0;
    std::vector<Score> values_;
};

enum class OperationKind : std::uint8_t {
    Pair = 0,      // One symbol from each sequence is paired/substituted.
    ConsumeA = 1,  // Consume one A symbol against a gap in B (vertical).
    ConsumeB = 2   // Consume one B symbol against a gap in A (horizontal).
};

const char* operation_name(OperationKind kind) noexcept;

struct EditOperation {
    OperationKind kind = OperationKind::Pair;

    // Zero-based index in A for Pair/ConsumeA; -1 for ConsumeB.
    std::int32_t a_index = -1;

    // Zero-based index in B for Pair/ConsumeB; -1 for ConsumeA.
    std::int32_t b_index = -1;

    // Marginal DP contribution of this alignment column. A gap column has
    // contribution GapParameters::open for the first column of a run and
    // GapParameters::extend for subsequent columns.
    Score contribution = 0;
};

struct AlignmentOptions {
    GapParameters gap{};

    // Number of worker threads for batch APIs. 0 means hardware concurrency.
    int batch_threads = 0;

    // For diagnostics/tests: checkpoint block height. 0 selects an adaptive
    // Theta(sqrt(max(n,m))) block size, giving subquadratic working memory.
    std::size_t memory_block_rows = 0;
};

struct Alignment {
    Score score = 0;
    std::vector<EditOperation> operations;

    // Measured/conservatively accounted peak live working bytes for the
    // memory-efficient traceback engine. Excludes the immutable input
    // sequences and the returned operation vector capacity is included.
    std::size_t peak_working_bytes = 0;

    // (n+1)*(m+1)*sizeof(Score), i.e. one complete int64 DP score matrix.
    std::size_t full_matrix_bytes = 0;

    double memory_reduction_ratio() const noexcept {
        if (full_matrix_bytes == 0 || peak_working_bytes >= full_matrix_bytes)
            return 0.0;
        return 1.0 - static_cast<double>(peak_working_bytes) /
                         static_cast<double>(full_matrix_bytes);
    }
};

// Exact global affine-gap score using checked int64 row DP.
Score alignScore(const std::vector<Symbol>& a,
                 const std::vector<Symbol>& b,
                 const ScoreTable& table,
                 const GapParameters& gap = GapParameters{});

// Memory-efficient exact global alignment with canonical deterministic
// tie-breaking. The implementation uses sqrt-block checkpoints and block
// recomputation; peak DP memory is O((n/B)m + Bm + n + m), with
// B ~= sqrt(8n), i.e. subquadratic for the row orientation.
Alignment alignGlobal(const std::vector<Symbol>& a,
                      const std::vector<Symbol>& b,
                      const ScoreTable& table,
                      const AlignmentOptions& options = AlignmentOptions{});

// Full (n+1)*(m+1) three-state int64 reference. It uses the same canonical
// tie policy as alignGlobal and is intended for tests and small inputs.
Alignment alignGlobalFullMatrix(const std::vector<Symbol>& a,
                                const std::vector<Symbol>& b,
                                const ScoreTable& table,
                                const GapParameters& gap = GapParameters{});

// Batch score interface. Equal-length 4096 workloads use the optional
// NEON diagonal kernel when values are provably bounded; otherwise the
// checked portable int64 row kernel is used.
std::vector<Score> alignScoreBatch(
    const std::vector<std::vector<Symbol>>& a_batch,
    const std::vector<std::vector<Symbol>>& b_batch,
    const ScoreTable& table,
    const GapParameters& gap = GapParameters{},
    int threads = 0);

std::vector<Alignment> alignBatch(
    const std::vector<std::vector<Symbol>>& a_batch,
    const std::vector<std::vector<Symbol>>& b_batch,
    const ScoreTable& table,
    const AlignmentOptions& options = AlignmentOptions{});

// Encode an ASCII/byte sequence as Symbol ids 0..255. Use a 256x256 table.
std::vector<Symbol> encodeBytes(const std::string& text);
ScoreTable byteIdentity(Score match = 1, Score mismatch = -1);

// Convenience wrapper for byte sequences with a 256x256 substitution table.
Alignment alignByteStrings(const std::string& a,
                           const std::string& b,
                           const ScoreTable& table,
                           const AlignmentOptions& options = AlignmentOptions{});

}  // namespace seqalign
