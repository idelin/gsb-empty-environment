// Package indexsplit implements a deterministic log-applier reference and
// exact order reduction for splitting an ordered commit batch across two
// partial-unique-index maintainers.
//
// The domain model uses SQL three-valued predicates. A partial index contains
// only rows whose predicate evaluates to TRUE. Unique constraints are checked
// at transaction commit; a conflict rolls back every tentative index and table
// movement of that transaction.
//
// The main entry points are:
//
//   - NewReference builds the original ordered reference runs for candidate
//     initial tables.
//   - SolveMinimalOrder finds the minimum number of forward precedence edges
//     whose every topological extension preserves outcomes and final indexes.
//   - SolveChainOrder solves the stricter model where only adjacent original
//     sequence edges may be deleted.
//   - SolveTwoWorker finds a two-worker assignment and minimum explicit
//     cross-worker synchronization edges.
//   - VerifyOrder and FindShortestDivergence diagnose any incorrect candidate
//     order with the shortest witness prefix, initial table, and index diffs.
package indexsplit
