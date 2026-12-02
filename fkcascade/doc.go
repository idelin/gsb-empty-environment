// Package fkcascade implements foreign-key cascade graph evaluation and
// conflict interception for a relational database execution layer.
//
// The package is intentionally self-contained and depends only on the Go
// standard library. It models composite foreign keys with the SQL MATCH
// SIMPLE / MATCH FULL NULL semantics, the five referential actions
// (CASCADE, SET NULL, SET DEFAULT, RESTRICT, NO ACTION), self-referential
// trees and cyclic foreign-key graphs, and diamond-shaped multi-path
// cascades that converge on the same target row.
//
// # Execution model
//
// A Statement bundles an ordered list of root mutations (DELETE / UPDATE /
// INSERT) and is the atomic evaluation unit. Execute runs a fixed-point
// graph traversal over the foreign-key reference graph to compute the full
// cascade closure, merging all demands that target the same row. Contradictory
// demands (for example DELETE versus SET NULL on the same row, or two
// different values for the same column) produce a *ConflictError before any
// row is changed.
//
// Timing of checks follows SQL semantics:
//
//   - RESTRICT is checked immediately, right after the triggering parent
//     mutation is applied, against the current intermediate state. A child
//     row that is removed later in the same statement therefore makes
//     RESTRICT fail when the parent is processed first.
//   - NO ACTION is checked at the end of the statement against the final
//     state. Coordinated in-statement cleanup (deleting the child after the
//     parent, or swapping keys together with the referencing values) is
//     accepted.
//
// Every failed statement restores a snapshot taken before application, so
// the whole statement is atomic.
package fkcascade
