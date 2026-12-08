#include "seqalign/sequence_alignment.hpp"

#include "simd_diag.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

namespace seqalign {

namespace {

using WideScore = __int128_t;

// Every reachable score is bounded by the upfront __int128 proof below and is
// therefore strictly greater than this sentinel.
constexpr Score kNegInfinity = std::numeric_limits<Score>::min();

enum State : std::uint8_t {
    kStatePair = 0,
    kStateConsumeA = 1,
    kStateConsumeB = 2
};

Score checked_add(Score left, Score right) {
    Score result = 0;
#if defined(__GNUC__) || defined(__clang__)
    if (__builtin_add_overflow(left, right, &result)) {
        throw OverflowError("sequence alignment score arithmetic overflow");
    }
#else
    const __int128 wide = static_cast<__int128>(left) + right;
    if (wide < std::numeric_limits<Score>::min() ||
        wide > std::numeric_limits<Score>::max()) {
        throw OverflowError("sequence alignment score arithmetic overflow");
    }
    result = static_cast<Score>(wide);
#endif
    return result;
}

Score candidate_add(Score source, Score delta) {
    if (source == kNegInfinity) return kNegInfinity;
    return checked_add(source, delta);
}

WideScore absolute_wide(Score value) {
    return value >= 0 ? static_cast<WideScore>(value)
                      : -static_cast<WideScore>(value);
}

// Conservative affine-path magnitude bound. It mirrors the standard Gotoh
// state automaton: p paired columns, i-p A-only columns, j-p B-only columns,
// at most p+1 gap runs, and one open marginal plus extend marginals per run.
void ensure_arithmetic_bounds(const std::vector<Symbol>& a,
                              const std::vector<Symbol>& b,
                              const ScoreTable& table,
                              const GapParameters& gap) {
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    WideScore substitution_limit = 0;
    for (Score value : table.values()) {
        substitution_limit =
            std::max(substitution_limit, absolute_wide(value));
    }
    const WideScore open_abs = absolute_wide(gap.open);
    const WideScore extend_abs = absolute_wide(gap.extend);
    const WideScore int64_max =
        static_cast<WideScore>(std::numeric_limits<Score>::max());

    WideScore bound = 0;
    const int paired_limit = std::min(n, m);
    for (int pairs = 0; pairs <= paired_limit; ++pairs) {
        const WideScore gap_columns =
            static_cast<WideScore>(n) + static_cast<WideScore>(m) -
            2LL * static_cast<WideScore>(pairs);
        const WideScore run_limit =
            std::min<WideScore>(gap_columns,
                                static_cast<WideScore>(pairs) + 1);
        WideScore gap_bound = gap_columns * extend_abs;
        if (open_abs > extend_abs) {
            gap_bound += run_limit * (open_abs - extend_abs);
        }
        const WideScore total =
            static_cast<WideScore>(pairs) * substitution_limit + gap_bound;
        bound = std::max(bound, total);
    }

    if (bound > int64_max) {
        throw OverflowError(
            "score table/gap parameters and sequence lengths can overflow int64");
    }
}

// Strictly greater replacement gives the fixed tie priority
// Pair > ConsumeA(vertical) > ConsumeB(horizontal).
int choose_three(Score pair_value, Score a_value, Score b_value) {
    int choice = kStatePair;
    Score best = pair_value;
    if (a_value > best) {
        best = a_value;
        choice = kStateConsumeA;
    }
    if (b_value > best) {
        choice = kStateConsumeB;
    }
    return choice;
}

struct Row {
    std::vector<Score> pair;
    std::vector<Score> consume_a;
    std::vector<Score> consume_b;

    void swap(Row& other) noexcept {
        pair.swap(other.pair);
        consume_a.swap(other.consume_a);
        consume_b.swap(other.consume_b);
    }
};

Row make_row(int width) {
    return Row{std::vector<Score>(static_cast<std::size_t>(width), kNegInfinity),
               std::vector<Score>(static_cast<std::size_t>(width), kNegInfinity),
               std::vector<Score>(static_cast<std::size_t>(width), kNegInfinity)};
}

struct ParentBlock {
    int width = 0;
    std::vector<std::uint8_t> parent_pair;
    std::vector<std::uint8_t> parent_a;
    std::vector<std::uint8_t> parent_b;

    void allocate(int local_rows, int columns) {
        width = columns;
        const std::size_t count =
            static_cast<std::size_t>(local_rows + 1) *
            static_cast<std::size_t>(width);
        parent_pair.assign(count, 0);
        parent_a.assign(count, 0);
        parent_b.assign(count, 0);
    }

    std::uint8_t& pair_parent(int local_row, int column) {
        return parent_pair[static_cast<std::size_t>(local_row) * width + column];
    }
    std::uint8_t& a_parent(int local_row, int column) {
        return parent_a[static_cast<std::size_t>(local_row) * width + column];
    }
    std::uint8_t& b_parent(int local_row, int column) {
        return parent_b[static_cast<std::size_t>(local_row) * width + column];
    }
    std::uint8_t pair_parent(int local_row, int column) const {
        return parent_pair[static_cast<std::size_t>(local_row) * width + column];
    }
    std::uint8_t a_parent(int local_row, int column) const {
        return parent_a[static_cast<std::size_t>(local_row) * width + column];
    }
    std::uint8_t b_parent(int local_row, int column) const {
        return parent_b[static_cast<std::size_t>(local_row) * width + column];
    }

    std::size_t bytes() const {
        return parent_pair.size() + parent_a.size() + parent_b.size();
    }
};

void validate_pair(const std::vector<Symbol>& a,
                    const std::vector<Symbol>& b,
                    const ScoreTable& table) {
    if (a.empty() || b.empty()) {
        throw EmptySequenceError(
            "global sequence alignment requires two non-empty sequences");
    }
    if (table.alphabet_size() <= 0 || table.values().empty()) {
        throw InvalidScoreError("substitution score table is not initialized");
    }
    for (Symbol symbol : a) {
        if (!table.contains(symbol)) {
            throw InvalidScoreError(
                "A contains a symbol outside the substitution table alphabet");
        }
    }
    for (Symbol symbol : b) {
        if (!table.contains(symbol)) {
            throw InvalidScoreError(
                "B contains a symbol outside the substitution table alphabet");
        }
    }
}

void initialize_top_row(Row& row, int m, const GapParameters& gap) {
    std::fill(row.pair.begin(), row.pair.end(), kNegInfinity);
    std::fill(row.consume_a.begin(), row.consume_a.end(), kNegInfinity);
    std::fill(row.consume_b.begin(), row.consume_b.end(), kNegInfinity);

    row.pair[0] = 0;
    for (int j = 1; j <= m; ++j) {
        const Score extend_candidate =
            candidate_add(row.consume_b[j - 1], gap.extend);
        const Score open_candidate =
            candidate_add(row.pair[j - 1], gap.open);
        row.consume_b[j] = std::max(extend_candidate, open_candidate);
    }
}

// Compute one interior/left-boundary row. `row` is the global row index i.
void advance_row(const Row& previous,
                 Row& current,
                 int row,
                 const std::vector<Symbol>& a,
                 const std::vector<Symbol>& b,
                 const ScoreTable& table,
                 const GapParameters& gap,
                 ParentBlock* parents,
                 int local_row) {
    const int m = static_cast<int>(b.size());
    std::fill(current.pair.begin(), current.pair.end(), kNegInfinity);
    std::fill(current.consume_a.begin(), current.consume_a.end(), kNegInfinity);
    std::fill(current.consume_b.begin(), current.consume_b.end(), kNegInfinity);

    // Left boundary j = 0: only a vertical A-only gap run is reachable.
    const Score a_extend = candidate_add(previous.consume_a[0], gap.extend);
    const Score a_open = candidate_add(previous.pair[0], gap.open);
    const State a_source = (a_extend >= a_open) ? kStateConsumeA : kStatePair;
    current.consume_a[0] = std::max(a_extend, a_open);
    if (parents != nullptr) {
        parents->a_parent(local_row, 0) = static_cast<std::uint8_t>(a_source);
    }

    for (int j = 1; j <= m; ++j) {
        const Score substitution =
            table.at_unchecked(a[static_cast<std::size_t>(row - 1)],
                               b[static_cast<std::size_t>(j - 1)]);

        const int pair_source = choose_three(previous.pair[j - 1],
                                             previous.consume_a[j - 1],
                                             previous.consume_b[j - 1]);
        const Score pair_best_predecessor =
            pair_source == kStatePair
                ? previous.pair[j - 1]
                : pair_source == kStateConsumeA
                    ? previous.consume_a[j - 1]
                    : previous.consume_b[j - 1];
        current.pair[j] = candidate_add(pair_best_predecessor, substitution);
        if (parents != nullptr) {
            parents->pair_parent(local_row, j) =
                static_cast<std::uint8_t>(pair_source);
        }

        const Score vertical_extend =
            candidate_add(previous.consume_a[j], gap.extend);
        const Score vertical_open =
            candidate_add(previous.pair[j], gap.open);
        const State vertical_source =
            (vertical_extend >= vertical_open) ? kStateConsumeA : kStatePair;
        current.consume_a[j] =
            std::max(vertical_extend, vertical_open);
        if (parents != nullptr) {
            parents->a_parent(local_row, j) =
                static_cast<std::uint8_t>(vertical_source);
        }

        const Score horizontal_extend =
            candidate_add(current.consume_b[j - 1], gap.extend);
        const Score horizontal_open =
            candidate_add(current.pair[j - 1], gap.open);
        const State horizontal_source =
            (horizontal_extend >= horizontal_open) ? kStateConsumeB
                                                   : kStatePair;
        current.consume_b[j] =
            std::max(horizontal_extend, horizontal_open);
        if (parents != nullptr) {
            parents->b_parent(local_row, j) =
                static_cast<std::uint8_t>(horizontal_source);
        }
    }
}

int resolve_threads(int requested) {
    if (requested > 0) return requested;
    const unsigned hardware = std::thread::hardware_concurrency();
    return hardware == 0 ? 1 : static_cast<int>(hardware);
}

template <class Function>
void parallel_map(std::size_t count, int threads, Function function) {
    if (count == 0) return;
    threads = std::max(1, threads);
    if (threads == 1 || count == 1) {
        for (std::size_t index = 0; index < count; ++index) function(index);
        return;
    }

    std::atomic<std::size_t> next_index{0};
    std::vector<std::exception_ptr> errors(static_cast<std::size_t>(threads));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(threads));

    for (int thread = 0; thread < threads; ++thread) {
        workers.emplace_back([&, thread]() {
            try {
                while (true) {
                    const std::size_t index = next_index.fetch_add(1);
                    if (index >= count) break;
                    function(index);
                }
            } catch (...) {
                errors[static_cast<std::size_t>(thread)] =
                    std::current_exception();
            }
        });
    }
    for (std::thread& worker : workers) worker.join();
    for (std::exception_ptr& error : errors) {
        if (error) std::rethrow_exception(error);
    }
}

std::size_t row_state_bytes(const Row& row) {
    return (row.pair.capacity() + row.consume_a.capacity() +
            row.consume_b.capacity()) *
           sizeof(Score);
}

int choose_block_rows(int n, int m, std::size_t requested) {
    if (requested != 0) {
        return static_cast<int>(std::min<std::size_t>(n, requested));
    }
    (void)m;
    // Checkpoint rows store three int64 vectors (8 bytes each), while one
    // recomputed block stores compact uint8 parent choices. Minimizing
    // 8*ceil(n/B) + B gives B ~= sqrt(8n).
    const double root = std::sqrt(static_cast<double>(n));
    int block = static_cast<int>(std::lround(std::sqrt(8.0) * root));
    block = std::max(16, block);
    return std::min(n, block);
}

struct Checkpoint {
    int row = 0;
    Row states;
};

}  // namespace

ScoreTable::ScoreTable(int alphabet_size, std::vector<Score> values)
    : alphabet_size_(alphabet_size), values_(std::move(values)) {
    if (alphabet_size_ <= 0) {
        throw InvalidScoreError("alphabet size must be positive");
    }
    const std::size_t expected =
        static_cast<std::size_t>(alphabet_size_) *
        static_cast<std::size_t>(alphabet_size_);
    if (values_.size() != expected) {
        throw InvalidScoreError(
            "score table size must equal alphabet_size * alphabet_size");
    }
}

ScoreTable ScoreTable::identity(int alphabet_size, Score match, Score mismatch) {
    if (alphabet_size <= 0) {
        throw InvalidScoreError("alphabet size must be positive");
    }
    std::vector<Score> values(
        static_cast<std::size_t>(alphabet_size) * alphabet_size, mismatch);
    for (int i = 0; i < alphabet_size; ++i) {
        values[static_cast<std::size_t>(i) * alphabet_size + i] = match;
    }
    return ScoreTable(alphabet_size, std::move(values));
}

ScoreTable ScoreTable::dna(Score match, Score mismatch) {
    return identity(4, match, mismatch);
}

Score ScoreTable::operator()(Symbol left, Symbol right) const {
    if (!contains(left) || !contains(right)) {
        throw InvalidScoreError("symbol is outside the score table alphabet");
    }
    return at_unchecked(left, right);
}

const char* operation_name(OperationKind kind) noexcept {
    switch (kind) {
        case OperationKind::Pair: return "pair";
        case OperationKind::ConsumeA: return "consume_a_gap_in_b";
        case OperationKind::ConsumeB: return "consume_b_gap_in_a";
    }
    return "unknown";
}

std::vector<Symbol> encodeBytes(const std::string& text) {
    std::vector<Symbol> result;
    result.reserve(text.size());
    for (char character : text) {
        result.push_back(static_cast<Symbol>(
            static_cast<unsigned char>(character)));
    }
    return result;
}

ScoreTable byteIdentity(Score match, Score mismatch) {
    return ScoreTable::identity(256, match, mismatch);
}

Score alignScore(const std::vector<Symbol>& a,
                 const std::vector<Symbol>& b,
                 const ScoreTable& table,
                 const GapParameters& gap) {
    validate_pair(a, b, table);
    ensure_arithmetic_bounds(a, b, table, gap);
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());

    Row previous = make_row(m + 1);
    initialize_top_row(previous, m, gap);
    for (int i = 1; i <= n; ++i) {
        Row current = make_row(m + 1);
        advance_row(previous, current, i, a, b, table, gap, nullptr, 0);
        previous.swap(current);
    }

    const int final_state = choose_three(previous.pair[m],
                                         previous.consume_a[m],
                                         previous.consume_b[m]);
    if (final_state == kStatePair) return previous.pair[m];
    if (final_state == kStateConsumeA) return previous.consume_a[m];
    return previous.consume_b[m];
}

Alignment alignGlobalFullMatrix(const std::vector<Symbol>& a,
                                const std::vector<Symbol>& b,
                                const ScoreTable& table,
                                const GapParameters& gap) {
    validate_pair(a, b, table);
    ensure_arithmetic_bounds(a, b, table, gap);
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    const std::size_t width = static_cast<std::size_t>(m + 1);
    const std::size_t cells =
        static_cast<std::size_t>(n + 1) * width;

    std::vector<Score> pair_matrix(cells, kNegInfinity);
    std::vector<Score> a_matrix(cells, kNegInfinity);
    std::vector<Score> b_matrix(cells, kNegInfinity);
    auto index = [width](int i, int j) -> std::size_t {
        return static_cast<std::size_t>(i) * width +
               static_cast<std::size_t>(j);
    };

    pair_matrix[index(0, 0)] = 0;
    for (int j = 1; j <= m; ++j) {
        b_matrix[index(0, j)] = std::max(
            candidate_add(b_matrix[index(0, j - 1)], gap.extend),
            candidate_add(pair_matrix[index(0, j - 1)], gap.open));
    }

    for (int i = 1; i <= n; ++i) {
        a_matrix[index(i, 0)] = std::max(
            candidate_add(a_matrix[index(i - 1, 0)], gap.extend),
            candidate_add(pair_matrix[index(i - 1, 0)], gap.open));

        for (int j = 1; j <= m; ++j) {
            const Score substitution =
                table.at_unchecked(a[i - 1], b[j - 1]);
            const int source = choose_three(pair_matrix[index(i - 1, j - 1)],
                                            a_matrix[index(i - 1, j - 1)],
                                            b_matrix[index(i - 1, j - 1)]);
            const Score predecessor =
                source == kStatePair
                    ? pair_matrix[index(i - 1, j - 1)]
                    : source == kStateConsumeA
                        ? a_matrix[index(i - 1, j - 1)]
                        : b_matrix[index(i - 1, j - 1)];
            pair_matrix[index(i, j)] = candidate_add(predecessor, substitution);

            a_matrix[index(i, j)] = std::max(
                candidate_add(a_matrix[index(i - 1, j)], gap.extend),
                candidate_add(pair_matrix[index(i - 1, j)], gap.open));

            b_matrix[index(i, j)] = std::max(
                candidate_add(b_matrix[index(i, j - 1)], gap.extend),
                candidate_add(pair_matrix[index(i, j - 1)], gap.open));
        }
    }

    Alignment result;
    result.full_matrix_bytes = cells * sizeof(Score);
    result.peak_working_bytes = 3ULL * cells * sizeof(Score);
    const int final_state = choose_three(pair_matrix[index(n, m)],
                                        a_matrix[index(n, m)],
                                        b_matrix[index(n, m)]);
    result.score = final_state == kStatePair
                       ? pair_matrix[index(n, m)]
                       : final_state == kStateConsumeA
                           ? a_matrix[index(n, m)]
                           : b_matrix[index(n, m)];

    std::vector<EditOperation> reversed;
    reversed.reserve(static_cast<std::size_t>(n) + m);
    int i = n;
    int j = m;
    int state = final_state;

    while (i > 0 || j > 0) {
        if (state == kStatePair) {
            if (i <= 0 || j <= 0) {
                throw SequenceAlignmentError("invalid pair traceback state");
            }
            const int source = choose_three(pair_matrix[index(i - 1, j - 1)],
                                            a_matrix[index(i - 1, j - 1)],
                                            b_matrix[index(i - 1, j - 1)]);
            reversed.push_back(EditOperation{
                OperationKind::Pair, i - 1, j - 1,
                table.at_unchecked(a[i - 1], b[j - 1])});
            state = source;
            --i;
            --j;
        } else if (state == kStateConsumeA) {
            if (i <= 0) {
                throw SequenceAlignmentError("invalid vertical traceback state");
            }
            const Score extend_candidate =
                candidate_add(a_matrix[index(i - 1, j)], gap.extend);
            const Score open_candidate =
                candidate_add(pair_matrix[index(i - 1, j)], gap.open);
            const int source =
                (extend_candidate >= open_candidate) ? kStateConsumeA
                                                     : kStatePair;
            reversed.push_back(EditOperation{
                OperationKind::ConsumeA, i - 1, -1,
                source == kStateConsumeA ? gap.extend : gap.open});
            state = source;
            --i;
        } else {
            if (j <= 0) {
                throw SequenceAlignmentError("invalid horizontal traceback state");
            }
            const Score extend_candidate =
                candidate_add(b_matrix[index(i, j - 1)], gap.extend);
            const Score open_candidate =
                candidate_add(pair_matrix[index(i, j - 1)], gap.open);
            const int source =
                (extend_candidate >= open_candidate) ? kStateConsumeB
                                                     : kStatePair;
            reversed.push_back(EditOperation{
                OperationKind::ConsumeB, -1, j - 1,
                source == kStateConsumeB ? gap.extend : gap.open});
            state = source;
            --j;
        }
    }

    std::reverse(reversed.begin(), reversed.end());
    result.operations = std::move(reversed);
    return result;
}

Alignment alignGlobal(const std::vector<Symbol>& a,
                      const std::vector<Symbol>& b,
                      const ScoreTable& table,
                      const AlignmentOptions& options) {
    validate_pair(a, b, table);
    ensure_arithmetic_bounds(a, b, table, options.gap);
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    const GapParameters gap = options.gap;
    const int block_rows = choose_block_rows(n, m, options.memory_block_rows);

    std::vector<Checkpoint> checkpoints;
    Row top_row = make_row(m + 1);
    initialize_top_row(top_row, m, gap);
    checkpoints.push_back(Checkpoint{0, std::move(top_row)});

    while (checkpoints.back().row < n) {
        const int r0 = checkpoints.back().row;
        const int r1 = std::min(n, r0 + block_rows);
        Row previous = checkpoints.back().states;
        Row current = make_row(m + 1);
        for (int row = r0 + 1; row <= r1; ++row) {
            advance_row(previous, current, row, a, b, table, gap, nullptr, 0);
            previous.swap(current);
        }
        checkpoints.push_back(Checkpoint{r1, std::move(previous)});
    }

    std::size_t checkpoint_bytes = 0;
    for (const Checkpoint& checkpoint : checkpoints) {
        checkpoint_bytes += sizeof(Checkpoint) + row_state_bytes(checkpoint.states);
    }

    Alignment result;
    result.full_matrix_bytes =
        static_cast<std::size_t>(n + 1) * static_cast<std::size_t>(m + 1) *
        sizeof(Score);

    const Row& final_row = checkpoints.back().states;
    const int final_state = choose_three(final_row.pair[m],
                                         final_row.consume_a[m],
                                         final_row.consume_b[m]);
    result.score = final_state == kStatePair
                      ? final_row.pair[m]
                      : final_state == kStateConsumeA
                          ? final_row.consume_a[m]
                          : final_row.consume_b[m];

    std::vector<EditOperation> reversed;
    reversed.reserve(static_cast<std::size_t>(n) + m);

    int i = n;
    int j = m;
    int state = final_state;
    std::size_t max_parent_bytes = 0;
    const std::size_t rolling_bytes =
        6ULL * static_cast<std::size_t>(m + 1) * sizeof(Score);

    for (int block = static_cast<int>(checkpoints.size()) - 2; block >= 0;
         --block) {
        const int r0 = checkpoints[static_cast<std::size_t>(block)].row;
        const int r1 = checkpoints[static_cast<std::size_t>(block + 1)].row;
        const int local_rows = r1 - r0;
        const int width = m + 1;

        ParentBlock parents;
        parents.allocate(local_rows, width);
        Row previous =
            checkpoints[static_cast<std::size_t>(block)].states;
        Row current = make_row(width);

        for (int local_row = 1; local_row <= local_rows; ++local_row) {
            const int global_row = r0 + local_row;
            advance_row(previous, current, global_row, a, b, table, gap,
                        &parents, local_row);
            previous.swap(current);
        }
        max_parent_bytes = std::max(max_parent_bytes, parents.bytes());

        while (i > r0) {
            const int local_row = i - r0;
            if (state == kStatePair) {
                const int source = parents.pair_parent(local_row, j);
                reversed.push_back(EditOperation{
                    OperationKind::Pair, i - 1, j - 1,
                    table.at_unchecked(a[i - 1], b[j - 1])});
                state = source;
                --i;
                --j;
            } else if (state == kStateConsumeA) {
                const int source = parents.a_parent(local_row, j);
                const Score contribution =
                    source == kStateConsumeA ? gap.extend : gap.open;
                reversed.push_back(EditOperation{
                    OperationKind::ConsumeA, i - 1, -1, contribution});
                state = source;
                --i;
            } else {
                const int source = parents.b_parent(local_row, j);
                const Score contribution =
                    source == kStateConsumeB ? gap.extend : gap.open;
                reversed.push_back(EditOperation{
                    OperationKind::ConsumeB, -1, j - 1, contribution});
                state = source;
                --j;
            }
        }

        if (block == 0) {
            const Row& top = checkpoints.front().states;
            while (j > 0 || state != kStatePair) {
                if (state == kStateConsumeB) {
                    const Score extend_candidate =
                        candidate_add(top.consume_b[j - 1], gap.extend);
                    const Score open_candidate =
                        candidate_add(top.pair[j - 1], gap.open);
                    const int source =
                        (extend_candidate >= open_candidate)
                            ? kStateConsumeB
                            : kStatePair;
                    reversed.push_back(EditOperation{
                        OperationKind::ConsumeB, -1, j - 1,
                        source == kStateConsumeB ? gap.extend : gap.open});
                    state = source;
                    --j;
                } else if (state == kStatePair) {
                    if (j != 0) {
                        throw SequenceAlignmentError(
                            "checkpoint traceback reached an invalid top row");
                    }
                    break;
                } else {
                    throw SequenceAlignmentError(
                        "checkpoint traceback reached an invalid top state");
                }
            }
        }
    }

    std::reverse(reversed.begin(), reversed.end());
    result.operations = std::move(reversed);
    result.peak_working_bytes = checkpoint_bytes + max_parent_bytes +
                                 rolling_bytes +
                                 result.operations.capacity() *
                                     sizeof(EditOperation) +
                                 4096;
    return result;
}

std::vector<Score> alignScoreBatch(
    const std::vector<std::vector<Symbol>>& a_batch,
    const std::vector<std::vector<Symbol>>& b_batch,
    const ScoreTable& table,
    const GapParameters& gap,
    int threads) {
    if (a_batch.size() != b_batch.size()) {
        throw InvalidScoreError("batch A and B have different pair counts");
    }
    for (std::size_t pair = 0; pair < a_batch.size(); ++pair) {
        validate_pair(a_batch[pair], b_batch[pair], table);
    }

    std::vector<Score> scores(a_batch.size(), 0);
    const int worker_count = resolve_threads(threads);
    const std::vector<std::int16_t> compact_table =
        detail::make_compact_int16_table(table);
    Score identity_match = 0;
    Score identity_mismatch = 0;
    const bool identity_table =
        detail::neon_identity_parameters(table, identity_match,
                                         identity_mismatch);
    parallel_map(a_batch.size(), worker_count, [&](std::size_t pair) {
        const auto& a = a_batch[pair];
        const auto& b = b_batch[pair];
        if (detail::neon_int16_safe(a, b, table, gap)) {
            if (identity_table) {
                scores[pair] = detail::neon_diagonal_score_identity_i16(
                    a, b, static_cast<std::int16_t>(identity_match),
                    static_cast<std::int16_t>(identity_mismatch), gap);
            } else {
                scores[pair] = detail::neon_diagonal_score_i16(
                    a, b, compact_table, table.alphabet_size(), gap);
            }
        } else {
            scores[pair] = alignScore(a, b, table, gap);
        }
    });
    return scores;
}

std::vector<Alignment> alignBatch(
    const std::vector<std::vector<Symbol>>& a_batch,
    const std::vector<std::vector<Symbol>>& b_batch,
    const ScoreTable& table,
    const AlignmentOptions& options) {
    if (a_batch.size() != b_batch.size()) {
        throw InvalidScoreError("batch A and B have different pair counts");
    }
    for (std::size_t pair = 0; pair < a_batch.size(); ++pair) {
        validate_pair(a_batch[pair], b_batch[pair], table);
    }

    std::vector<Alignment> results(a_batch.size());
    const int worker_count = resolve_threads(options.batch_threads);
    parallel_map(a_batch.size(), worker_count, [&](std::size_t pair) {
        results[pair] =
            alignGlobal(a_batch[pair], b_batch[pair], table, options);
    });
    return results;
}

Alignment alignByteStrings(const std::string& a,
                           const std::string& b,
                           const ScoreTable& table,
                           const AlignmentOptions& options) {
    return alignGlobal(encodeBytes(a), encodeBytes(b), table, options);
}

}  // namespace seqalign
