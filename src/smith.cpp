#include "gsb/smith.hpp"

#include "gsb/sparse_matrix.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace gsb {

namespace {

enum class OperationKind : std::uint8_t {
    RowSubScaled,
    RowSwap,
    RowScale,
    ColumnSubScaled,
    ColumnSwap,
    ColumnScale,
};

struct Operation {
    OperationKind kind;
    int a = 0;
    int b = 0;
    BigInt factor;
};

SparseIntegerMatrix makeSparseMatrix(const TripletMatrix& matrix) {
    SparseIntegerMatrix sparse(matrix.rows(), matrix.columns());
    for (const Triplet& triplet : matrix.triplets()) {
        sparse.addOriginalEntry(triplet.row, triplet.column, triplet.value);
    }
    return sparse;
}

struct PivotCandidate {
    int row;
    int column;
    BigInt absoluteValue;
    std::size_t rowDegree;
    std::size_t columnDegree;
};

bool isBetterPivot(const PivotCandidate& candidate, const PivotCandidate& best,
                   const BigInt& candidateValue) {
    // The caller supplies the live matrix value; comparing magnitudes directly
    // avoids copying an arbitrary-precision absolute value for every scanned
    // sparse entry.
    if (compareMagnitude(candidateValue, best.absoluteValue) != 0) {
        return compareMagnitude(candidateValue, best.absoluteValue) < 0;
    }
    const std::size_t candidateDegree = candidate.rowDegree + candidate.columnDegree;
    const std::size_t bestDegree = best.rowDegree + best.columnDegree;
    if (candidateDegree != bestDegree) return candidateDegree < bestDegree;
    if (candidate.rowDegree != best.rowDegree) {
        return candidate.rowDegree < best.rowDegree;
    }
    if (candidate.columnDegree != best.columnDegree) {
        return candidate.columnDegree < best.columnDegree;
    }
    if (candidate.row != best.row) return candidate.row < best.row;
    return candidate.column < best.column;
}

class SmithEngine {
public:
    struct RunResult {
        int rank = 0;
        std::vector<BigInt> invariantFactors;
        std::vector<Operation> operations;
        std::vector<BigInt> transformedRhs;
    };

    SmithEngine(SparseIntegerMatrix matrix, std::optional<std::vector<BigInt>> rhs)
        : matrix_(std::move(matrix)),
          transformedRhs_(matrix_.rowCount()),
          enforceInteriorDivisibility_(true),
          preferLocalPivot_(false) {
        if (rhs.has_value()) {
            if (static_cast<int>(rhs->size()) != matrix_.rowCount()) {
                throw std::invalid_argument("rhs length does not match matrix rows");
            }
            transformedRhs_ = std::move(*rhs);
        }
    }

    SmithEngine(SparseIntegerMatrix matrix, std::optional<std::vector<BigInt>> rhs,
                bool enforceInteriorDivisibility, bool preferLocalPivot)
        : matrix_(std::move(matrix)),
          transformedRhs_(matrix_.rowCount()),
          enforceInteriorDivisibility_(enforceInteriorDivisibility),
          preferLocalPivot_(preferLocalPivot) {
        if (rhs.has_value()) {
            if (static_cast<int>(rhs->size()) != matrix_.rowCount()) {
                throw std::invalid_argument("rhs length does not match matrix rows");
            }
            transformedRhs_ = std::move(*rhs);
        }
    }

    RunResult run() {
        const int rowCount = matrix_.rowCount();
        const int columnCount = matrix_.columnCount();
        const int limit = std::min(rowCount, columnCount);

        for (int k = 0; k < limit; ++k) {
            std::optional<PivotCandidate> pivot;
            if (preferLocalPivot_) pivot = findLocalPivot(k);
            if (!pivot.has_value()) pivot = findPivot(k);
            if (!pivot.has_value()) {
                result_.rank = k;
                break;
            }

            if (pivot->row != k) swapCurrentRows(k, pivot->row);
            if (pivot->column != k) swapCurrentColumns(k, pivot->column);
            normalizePivotRowSign(k);

            while (true) {
                if (reducePivotBorders(k)) continue;
                if (enforceInteriorDivisibility_ && reduceDivisibilityViolation(k)) {
                    continue;
                }
                break;
            }

            const BigInt* pivotValue = matrix_.currentCell(k, k);
            if (pivotValue == nullptr || pivotValue->isZero() || pivotValue->isNegative()) {
                throw std::runtime_error("Smith elimination produced an invalid pivot");
            }
            result_.invariantFactors.push_back(*pivotValue);
            result_.rank = k + 1;
        }

        if (result_.rank == 0 && !result_.invariantFactors.empty()) {
            result_.rank = static_cast<int>(result_.invariantFactors.size());
        }
        result_.operations = std::move(operations_);
        result_.transformedRhs = std::move(transformedRhs_);
        return std::move(result_);
    }

private:
    std::optional<PivotCandidate> findPivot(int k) const {
        const int rowCount = matrix_.rowCount();
        const int columnCount = matrix_.columnCount();
        (void)columnCount;
        std::optional<PivotCandidate> best;

        for (int rowPosition = k; rowPosition < rowCount; ++rowPosition) {
            const int physicalRow = matrix_.physicalRow(rowPosition);
            const auto& rowMap = matrix_.physicalRowMap(physicalRow);
            for (const auto& [physicalColumn, value] : rowMap) {
                const int columnPosition =
                    matrix_.currentColumnPosition(physicalColumn);
                if (columnPosition < k || value.isZero()) continue;

                PivotCandidate candidate{
                    rowPosition,
                    columnPosition,
                    BigInt{},
                    rowMap.size(),
                    matrix_.physicalColumnMap(physicalColumn).size(),
                };

                if (!best.has_value()) {
                    best = std::move(candidate);
                    best->absoluteValue = value.abs();
                    continue;
                }
                if (isBetterPivot(candidate, *best, value)) {
                    best = std::move(candidate);
                    best->absoluteValue = value.abs();
                }
            }
        }
        return best;
    }

    std::optional<PivotCandidate> findLocalPivot(int k) const {
        std::optional<PivotCandidate> best;

        auto consider = [&](int rowPosition, int columnPosition,
                             const BigInt& value) {
            if (value.isZero()) return;
            PivotCandidate candidate{
                rowPosition,
                columnPosition,
                BigInt{},
                matrix_.physicalRowMap(matrix_.physicalRow(rowPosition)).size(),
                matrix_.physicalColumnMap(matrix_.physicalColumn(columnPosition)).size(),
            };
            if (!best.has_value()) {
                best = std::move(candidate);
                best->absoluteValue = value.abs();
            } else if (isBetterPivot(candidate, *best, value)) {
                best = std::move(candidate);
                best->absoluteValue = value.abs();
            }
        };

        if (const BigInt* diagonal = matrix_.currentCell(k, k); diagonal != nullptr) {
            consider(k, k, *diagonal);
        }

        const int pivotPhysicalRow = matrix_.physicalRow(k);
        for (const auto& [physicalColumn, value] :
             matrix_.physicalRowMap(pivotPhysicalRow)) {
            const int columnPosition = matrix_.currentColumnPosition(physicalColumn);
            if (columnPosition >= k) consider(k, columnPosition, value);
        }

        const int pivotPhysicalColumn = matrix_.physicalColumn(k);
        for (const auto& [physicalRow, value] :
             matrix_.physicalColumnMap(pivotPhysicalColumn)) {
            const int rowPosition = matrix_.currentRowPosition(physicalRow);
            if (rowPosition >= k) consider(rowPosition, k, value);
        }
        return best;
    }

    void recordRowSubScaled(int destination, int source, const BigInt& factor) {
        operations_.push_back(
            Operation{OperationKind::RowSubScaled, destination, source, factor});
        matrix_.rowSubScaled(destination, source, factor);
        transformedRhs_[destination] -= factor * transformedRhs_[source];
    }

    void swapCurrentRows(int left, int right) {
        if (left == right) return;
        operations_.push_back(Operation{OperationKind::RowSwap, left, right, {}});
        matrix_.swapCurrentRows(left, right);
        std::swap(transformedRhs_[left], transformedRhs_[right]);
    }

    void scaleCurrentRow(int position, const BigInt& factor) {
        operations_.push_back(
            Operation{OperationKind::RowScale, position, 0, factor});
        matrix_.scaleCurrentRow(position, factor);
        transformedRhs_[position] *= factor;
    }

    void swapCurrentColumns(int left, int right) {
        if (left == right) return;
        operations_.push_back(Operation{OperationKind::ColumnSwap, left, right, {}});
        matrix_.swapCurrentColumns(left, right);
    }

    void columnSubScaled(int destination, int source, const BigInt& factor) {
        operations_.push_back(
            Operation{OperationKind::ColumnSubScaled, destination, source, factor});
        matrix_.columnSubScaled(destination, source, factor);
    }

    void scaleCurrentColumn(int position, const BigInt& factor) {
        operations_.push_back(
            Operation{OperationKind::ColumnScale, position, 0, factor});
        matrix_.scaleCurrentColumn(position, factor);
    }

    void normalizePivotRowSign(int k) {
        const BigInt* pivot = matrix_.currentCell(k, k);
        if (pivot != nullptr && pivot->isNegative()) {
            scaleCurrentRow(k, BigInt{-1});
        }
    }

    // Classical Euclidean border reduction.  Divisible entries are eliminated in
    // the same sweep; a non-divisible entry performs one truncated-division
    // step, swaps the smaller remainder into the pivot, and restarts.
    bool reducePivotBorders(int k) {
        const int rowCount = matrix_.rowCount();
        const int columnCount = matrix_.columnCount();

        for (int i = k + 1; i < rowCount; ++i) {
            const BigInt* entry = matrix_.currentCell(i, k);
            if (entry == nullptr || entry->isZero()) continue;
            BigInt pivot = matrix_.currentCellCopy(k, k);
            DivisionResult division = divideTruncated(*entry, pivot);

            if (division.remainder.isZero()) {
                recordRowSubScaled(i, k, division.quotient);
                continue;
            }
            if (division.quotient.isZero()) {
                swapCurrentRows(k, i);
                normalizePivotRowSign(k);
                return true;
            }
            recordRowSubScaled(i, k, division.quotient);
            swapCurrentRows(k, i);
            normalizePivotRowSign(k);
            return true;
        }

        for (int j = k + 1; j < columnCount; ++j) {
            const BigInt* entry = matrix_.currentCell(k, j);
            if (entry == nullptr || entry->isZero()) continue;
            BigInt pivot = matrix_.currentCellCopy(k, k);
            DivisionResult division = divideTruncated(*entry, pivot);

            if (division.remainder.isZero()) {
                columnSubScaled(j, k, division.quotient);
                continue;
            }
            if (division.quotient.isZero()) {
                swapCurrentColumns(k, j);
                const BigInt* newPivot = matrix_.currentCell(k, k);
                if (newPivot != nullptr && newPivot->isNegative()) {
                    scaleCurrentColumn(k, BigInt{-1});
                }
                return true;
            }
            columnSubScaled(j, k, division.quotient);
            swapCurrentColumns(k, j);
            const BigInt* newPivot = matrix_.currentCell(k, k);
            if (newPivot != nullptr && newPivot->isNegative()) {
                scaleCurrentColumn(k, BigInt{-1});
            }
            return true;
        }
        return false;
    }

    // If p does not divide an active interior entry, bring that entry into the
    // pivot row.  The following border reduction replaces p by a proper
    // divisor and therefore makes progress toward d_k.
    bool reduceDivisibilityViolation(int k) {
        const BigInt pivot = matrix_.currentCellCopy(k, k);
        int bestRow = -1;
        int bestColumn = -1;
        BigInt bestAbsolute;

        for (int i = k + 1; i < matrix_.rowCount(); ++i) {
            const int physicalRow = matrix_.physicalRow(i);
            for (const auto& [physicalColumn, value] :
                 matrix_.physicalRowMap(physicalRow)) {
                const int j = matrix_.currentColumnPosition(physicalColumn);
                if (j <= k) continue;
                BigInt remainder = value % pivot;
                if (remainder.isZero()) continue;
                if (bestRow == -1 || compareMagnitude(value, bestAbsolute) < 0) {
                    bestRow = i;
                    bestColumn = j;
                    bestAbsolute = value.abs();
                }
            }
        }

        if (bestRow == -1) return false;
        (void)bestColumn;
        // R_k <- R_k + R_bestRow, expressed as R_k <- R_k - (-1) R_bestRow.
        recordRowSubScaled(k, bestRow, BigInt{-1});
        return true;
    }

    SparseIntegerMatrix matrix_;
    std::vector<BigInt> transformedRhs_;
    std::vector<Operation> operations_;
    RunResult result_;
    bool enforceInteriorDivisibility_;
    bool preferLocalPivot_;
};

std::vector<BigInt> applyColumnOperationsReverse(
    std::vector<BigInt> vectorValue,
    const std::vector<Operation>& operations) {
    for (auto it = operations.rbegin(); it != operations.rend(); ++it) {
        switch (it->kind) {
        case OperationKind::ColumnSubScaled:
            // The elementary matrix has E[source, destination] = -factor.
            // Applying E to z updates z[source] -= factor * z[destination].
            vectorValue[static_cast<std::size_t>(it->b)] -=
                it->factor * vectorValue[static_cast<std::size_t>(it->a)];
            break;
        case OperationKind::ColumnSwap:
            std::swap(vectorValue[it->a], vectorValue[it->b]);
            break;
        case OperationKind::ColumnScale:
            vectorValue[it->a] *= it->factor;
            break;
        case OperationKind::RowSubScaled:
        case OperationKind::RowSwap:
        case OperationKind::RowScale:
            break;
        }
    }
    return vectorValue;
}

Solution buildSolution(const SmithEngine::RunResult& run, int rowCount,
                       int columnCount, bool buildKernelBasis) {
    Solution solution;
    solution.solvable = true;

    for (int i = run.rank; i < rowCount; ++i) {
        if (!run.transformedRhs[static_cast<std::size_t>(i)].isZero()) {
            solution.solvable = false;
        }
    }

    std::vector<BigInt> smithSolution(columnCount, BigInt{});
    for (int i = 0; i < run.rank; ++i) {
        DivisionResult division = divideTruncated(
            run.transformedRhs[static_cast<std::size_t>(i)],
            run.invariantFactors[static_cast<std::size_t>(i)]);
        if (!division.remainder.isZero()) {
            solution.solvable = false;
        } else {
            smithSolution[i] = std::move(division.quotient);
        }
    }

    if (!solution.solvable) {
        solution.particular.clear();
    } else {
        solution.particular =
            applyColumnOperationsReverse(std::move(smithSolution), run.operations);
    }

    if (buildKernelBasis) {
        const int kernelDimension = columnCount - run.rank;
        solution.kernelBasis = BigDenseMatrix(kernelDimension, columnCount);
        for (int freeColumn = run.rank; freeColumn < columnCount; ++freeColumn) {
            std::vector<BigInt> unit(columnCount, BigInt{});
            unit[static_cast<std::size_t>(freeColumn)] = BigInt{1};
            std::vector<BigInt> basisVector =
                applyColumnOperationsReverse(std::move(unit), run.operations);
            const int basisRow = freeColumn - run.rank;
            for (int column = 0; column < columnCount; ++column) {
                solution.kernelBasis(basisRow, column) =
                    std::move(basisVector[static_cast<std::size_t>(column)]);
            }
        }
    }
    return solution;
}

BigDenseMatrix materializeLeftTransform(int rowCount,
                                        const std::vector<Operation>& operations) {
    BigDenseMatrix transform = BigDenseMatrix::identity(rowCount);
    for (const Operation& operation : operations) {
        switch (operation.kind) {
        case OperationKind::RowSubScaled:
            for (int column = 0; column < rowCount; ++column) {
                transform(operation.a, column) -=
                    operation.factor * transform(operation.b, column);
            }
            break;
        case OperationKind::RowSwap:
            transform.swapRows(operation.a, operation.b);
            break;
        case OperationKind::RowScale:
            for (int column = 0; column < rowCount; ++column) {
                transform(operation.a, column) *= operation.factor;
            }
            break;
        case OperationKind::ColumnSubScaled:
        case OperationKind::ColumnSwap:
        case OperationKind::ColumnScale:
            break;
        }
    }
    return transform;
}

BigDenseMatrix materializeRightTransform(int columnCount,
                                         const std::vector<Operation>& operations) {
    BigDenseMatrix transform = BigDenseMatrix::identity(columnCount);
    for (const Operation& operation : operations) {
        switch (operation.kind) {
        case OperationKind::ColumnSubScaled:
            for (int row = 0; row < columnCount; ++row) {
                transform(row, operation.a) -=
                    operation.factor * transform(row, operation.b);
            }
            break;
        case OperationKind::ColumnSwap:
            transform.swapColumns(operation.a, operation.b);
            break;
        case OperationKind::ColumnScale:
            for (int row = 0; row < columnCount; ++row) {
                transform(row, operation.a) *= operation.factor;
            }
            break;
        case OperationKind::RowSubScaled:
        case OperationKind::RowSwap:
        case OperationKind::RowScale:
            break;
        }
    }
    return transform;
}

struct Dsu {
    std::vector<int> parent;
    std::vector<int> size;

    explicit Dsu(int count) : parent(count), size(count, 1) {
        for (int i = 0; i < count; ++i) parent[i] = i;
    }

    int find(int value) {
        if (parent[value] == value) return value;
        return parent[value] = find(parent[value]);
    }

    void unite(int left, int right) {
        left = find(left);
        right = find(right);
        if (left == right) return;
        if (size[left] < size[right]) std::swap(left, right);
        parent[right] = left;
        size[left] += size[right];
    }
};

struct Component {
    std::vector<int> rows;
    std::vector<int> columns;
};

std::vector<Component> findConnectedComponents(const TripletMatrix& matrix) {
    const int rowCount = matrix.rows();
    const int columnCount = matrix.columns();
    Dsu dsu(rowCount + columnCount);

    for (const Triplet& triplet : matrix.triplets()) {
        if (!triplet.value.isZero() &&
            triplet.row >= 0 && triplet.row < rowCount &&
            triplet.column >= 0 && triplet.column < columnCount) {
            dsu.unite(triplet.row, rowCount + triplet.column);
        }
    }

    std::map<int, std::vector<int>> rowsByRoot;
    std::map<int, std::vector<int>> columnsByRoot;
    for (int row = 0; row < rowCount; ++row) {
        rowsByRoot[dsu.find(row)].push_back(row);
    }
    for (int column = 0; column < columnCount; ++column) {
        columnsByRoot[dsu.find(rowCount + column)].push_back(column);
    }

    std::vector<Component> components;
    for (const auto& [root, columns] : columnsByRoot) {
        auto rowsIt = rowsByRoot.find(root);
        if (rowsIt == rowsByRoot.end()) continue;
        components.push_back(Component{rowsIt->second, columns});
    }
    return components;
}

void compareExchangeFactors(std::vector<BigInt>& factors, int left, int right,
                            bool ascending, const BigInt& sentinel) {
    BigInt x = factors[static_cast<std::size_t>(left)];
    BigInt y = factors[static_cast<std::size_t>(right)];

    BigInt meet;
    BigInt join;
    const bool xIsMaximum = (x == sentinel);
    const bool yIsMaximum = (y == sentinel);

    if (xIsMaximum || yIsMaximum) {
        if (xIsMaximum && yIsMaximum) {
            meet = sentinel;
            join = sentinel;
        } else if (xIsMaximum) {
            meet = y;
            join = sentinel;
        } else {
            meet = x;
            join = sentinel;
        }
    } else {
        meet = gcdAbs(x, y);
        join = lcmAbs(x, y);
    }

    if (ascending) {
        factors[static_cast<std::size_t>(left)] = std::move(meet);
        factors[static_cast<std::size_t>(right)] = std::move(join);
    } else {
        factors[static_cast<std::size_t>(left)] = std::move(join);
        factors[static_cast<std::size_t>(right)] = std::move(meet);
    }
}

void bitonicMergeFactors(std::vector<BigInt>& factors, int begin, int count,
                         bool ascending, const BigInt& sentinel);

void bitonicSortFactors(std::vector<BigInt>& factors, int begin, int count,
                         bool ascending, const BigInt& sentinel) {
    if (count < 2) return;
    const int half = count / 2;
    bitonicSortFactors(factors, begin, half, true, sentinel);
    bitonicSortFactors(factors, begin + half, count - half, false, sentinel);
    bitonicMergeFactors(factors, begin, count, ascending, sentinel);
}

void bitonicMergeFactors(std::vector<BigInt>& factors, int begin, int count,
                         bool ascending, const BigInt& sentinel) {
    if (count < 2) return;
    const int half = count / 2;
    for (int offset = 0; offset < half; ++offset) {
        compareExchangeFactors(factors, begin + offset,
                               begin + offset + half, ascending, sentinel);
    }
    bitonicMergeFactors(factors, begin, half, ascending, sentinel);
    bitonicMergeFactors(factors, begin + half, count - half, ascending, sentinel);
}

struct ComponentProcessOutput {
    std::vector<BigInt> factors;
    Solution solution;
};

ComponentProcessOutput processComponents(const TripletMatrix& matrix,
                                         const std::vector<BigInt>* rhs,
                                         bool buildKernelBasis) {
    const int rowCount = matrix.rows();
    const int columnCount = matrix.columns();
    SparseIntegerMatrix globalSparse = makeSparseMatrix(matrix);
    std::vector<Component> components = findConnectedComponents(matrix);

    std::vector<Solution> localSolutions;
    std::vector<Component> usedComponents;
    std::vector<BigInt> allFactors;
    int kernelDimension = 0;

    for (const Component& component : components) {
        const int localRows = static_cast<int>(component.rows.size());
        const int localColumns = static_cast<int>(component.columns.size());
        SparseIntegerMatrix localMatrix(localRows, localColumns);

        std::vector<int> globalColumnToLocal(columnCount, -1);
        for (int j = 0; j < localColumns; ++j) {
            globalColumnToLocal[component.columns[static_cast<std::size_t>(j)]] = j;
        }

        for (int i = 0; i < localRows; ++i) {
            const int globalRow = component.rows[static_cast<std::size_t>(i)];
            for (const auto& [globalColumn, value] :
                 globalSparse.physicalRowMap(globalRow)) {
                const int localColumn =
                    globalColumnToLocal[static_cast<std::size_t>(globalColumn)];
                if (localColumn >= 0) {
                    localMatrix.addOriginalEntry(i, localColumn, value);
                }
            }
        }

        std::optional<std::vector<BigInt>> localRhs;
        if (rhs != nullptr) {
            localRhs.emplace(static_cast<std::size_t>(localRows));
            for (int i = 0; i < localRows; ++i) {
                (*localRhs)[static_cast<std::size_t>(i)] =
                    (*rhs)[static_cast<std::size_t>(
                        component.rows[static_cast<std::size_t>(i)])];
            }
        }

        // Component results are canonicalized later by canonicalizeInvariantFactors.
        // Skip the expensive global interior-divisibility enforcement here; the
        // border diagonalization already yields an equivalent diagonal factor list.
        SmithEngine engine(std::move(localMatrix), std::move(localRhs), false, true);
        SmithEngine::RunResult run = engine.run();

        Solution localSolution;
        if (rhs != nullptr || buildKernelBasis) {
            localSolution = buildSolution(run, localRows, localColumns,
                                          buildKernelBasis);
        }
        kernelDimension += buildKernelBasis ? localColumns - run.rank : 0;

        allFactors.insert(allFactors.end(),
                          std::make_move_iterator(run.invariantFactors.begin()),
                          std::make_move_iterator(run.invariantFactors.end()));
        localSolutions.push_back(std::move(localSolution));
        usedComponents.push_back(component);
    }

    ComponentProcessOutput output;
    output.factors = canonicalizeInvariantFactors(std::move(allFactors));

    if (rhs == nullptr && !buildKernelBasis) {
        return output;
    }

    std::vector<char> assignedRows(static_cast<std::size_t>(rowCount), false);
    std::vector<char> assignedColumns(static_cast<std::size_t>(columnCount), false);
    int isolatedColumns = 0;
    for (const Component& component : usedComponents) {
        for (int row : component.rows) assignedRows[static_cast<std::size_t>(row)] = true;
        for (int column : component.columns) {
            assignedColumns[static_cast<std::size_t>(column)] = true;
        }
    }
    for (int column = 0; column < columnCount; ++column) {
        if (!assignedColumns[static_cast<std::size_t>(column)]) ++isolatedColumns;
    }
    if (buildKernelBasis) kernelDimension += isolatedColumns;

    Solution& globalSolution = output.solution;
    globalSolution.solvable = true;
    globalSolution.particular.assign(static_cast<std::size_t>(columnCount), BigInt{});
    globalSolution.kernelBasis =
        BigDenseMatrix(kernelDimension, columnCount);

    int kernelRow = 0;
    for (std::size_t componentIndex = 0;
         componentIndex < usedComponents.size(); ++componentIndex) {
        const Component& component = usedComponents[componentIndex];
        const Solution& localSolution = localSolutions[componentIndex];
        if (rhs != nullptr && !localSolution.solvable) {
            globalSolution.solvable = false;
        }
        if (rhs != nullptr && localSolution.solvable) {
            for (int j = 0; j < static_cast<int>(component.columns.size()); ++j) {
                globalSolution.particular[static_cast<std::size_t>(
                    component.columns[static_cast<std::size_t>(j)])] =
                    localSolution.particular[static_cast<std::size_t>(j)];
            }
        }
        for (int localBasisRow = 0;
             localBasisRow < localSolution.kernelBasis.rows(); ++localBasisRow) {
            for (int j = 0; j < static_cast<int>(component.columns.size()); ++j) {
                globalSolution.kernelBasis(kernelRow,
                                            component.columns[static_cast<std::size_t>(j)]) =
                    localSolution.kernelBasis(localBasisRow, j);
            }
            ++kernelRow;
        }
    }

    for (int column = 0; column < columnCount; ++column) {
        if (!assignedColumns[static_cast<std::size_t>(column)]) {
            globalSolution.kernelBasis(kernelRow, column) = BigInt{1};
            ++kernelRow;
        }
    }

    if (rhs != nullptr) {
        for (int row = 0; row < rowCount; ++row) {
            if (!assignedRows[static_cast<std::size_t>(row)] &&
                !(*rhs)[static_cast<std::size_t>(row)].isZero()) {
                globalSolution.solvable = false;
            }
        }
    }

    if (!globalSolution.solvable) {
        globalSolution.particular.clear();
    }
    return output;
}

AnalysisResult runMonolithic(const TripletMatrix& matrix,
                              const std::vector<BigInt>* rhs,
                              const AlgebraOptions& options) {
    const int rowCount = matrix.rows();
    const int columnCount = matrix.columns();
    SparseIntegerMatrix sparse = makeSparseMatrix(matrix);
    std::optional<std::vector<BigInt>> engineRhs;
    if (rhs != nullptr) engineRhs = *rhs;

    SmithEngine engine(std::move(sparse), std::move(engineRhs));
    SmithEngine::RunResult run = engine.run();

    AnalysisResult result;
    result.smith.rows = rowCount;
    result.smith.columns = columnCount;
    result.smith.rank = run.rank;

    Solution solution;
    if (rhs != nullptr || options.computeKernelBasis) {
        solution = buildSolution(run, rowCount, columnCount,
                                 options.computeKernelBasis);
        if (rhs == nullptr) solution.solvable = true;
    }
    result.solution = std::move(solution);
    result.smith.invariantFactors = std::move(run.invariantFactors);

    if (options.computeLeftTransform) {
        result.smith.hasLeftTransform = true;
        result.smith.leftTransform =
            materializeLeftTransform(rowCount, run.operations);
    }
    if (options.computeRightTransform) {
        result.smith.hasRightTransform = true;
        result.smith.rightTransform =
            materializeRightTransform(columnCount, run.operations);
    }
    return result;
}

bool wantsMonolithicTransforms(const AlgebraOptions& options) {
    return options.computeLeftTransform || options.computeRightTransform ||
           !options.componentDecomposition;
}

} // namespace

std::vector<BigInt> canonicalizeInvariantFactors(std::vector<BigInt> factors) {
    if (factors.size() <= 1) return factors;

    int count = static_cast<int>(factors.size());
    int powerOfTwo = 1;
    while (powerOfTwo < count) powerOfTwo <<= 1;

    BigInt sentinel = factors[0];
    for (int i = 1; i < count; ++i) {
        sentinel = lcmAbs(sentinel, factors[static_cast<std::size_t>(i)]);
    }

    std::vector<BigInt> network(static_cast<std::size_t>(powerOfTwo));
    for (int i = 0; i < count; ++i) {
        network[static_cast<std::size_t>(i)] = std::move(factors[i]);
    }
    for (int i = count; i < powerOfTwo; ++i) {
        network[static_cast<std::size_t>(i)] = sentinel;
    }

    bitonicSortFactors(network, 0, powerOfTwo, true, sentinel);
    network.resize(static_cast<std::size_t>(count));
    return network;
}

SmithForm computeSmithForm(const TripletMatrix& matrix,
                           const AlgebraOptions& options) {
    if (wantsMonolithicTransforms(options)) {
        return runMonolithic(matrix, nullptr, options).smith;
    }
    ComponentProcessOutput output =
        processComponents(matrix, nullptr, /*buildKernelBasis=*/false);
    SmithForm form;
    form.rows = matrix.rows();
    form.columns = matrix.columns();
    form.invariantFactors = std::move(output.factors);
    form.rank = static_cast<int>(form.invariantFactors.size());
    return form;
}

Solution solveLinearSystem(const TripletMatrix& matrix,
                           const std::vector<BigInt>& rhs,
                           const AlgebraOptions& options) {
    if (static_cast<int>(rhs.size()) != matrix.rows()) {
        throw std::invalid_argument("rhs length does not match matrix rows");
    }
    if (wantsMonolithicTransforms(options)) {
        return runMonolithic(matrix, &rhs, options).solution;
    }
    return processComponents(matrix, &rhs, options.computeKernelBasis).solution;
}

AnalysisResult analyzeMatrix(const TripletMatrix& matrix,
                             const std::optional<std::vector<BigInt>>& rhs,
                             const AlgebraOptions& options) {
    if (!rhs.has_value()) {
        AnalysisResult result;
        result.smith = computeSmithForm(matrix, options);
        return result;
    }
    if (wantsMonolithicTransforms(options)) {
        return runMonolithic(matrix, &*rhs, options);
    }
    ComponentProcessOutput output =
        processComponents(matrix, &*rhs, options.computeKernelBasis);
    AnalysisResult result;
    result.smith.rows = matrix.rows();
    result.smith.columns = matrix.columns();
    result.smith.invariantFactors = std::move(output.factors);
    result.smith.rank = static_cast<int>(result.smith.invariantFactors.size());
    result.solution = std::move(output.solution);
    return result;
}

} // namespace gsb
