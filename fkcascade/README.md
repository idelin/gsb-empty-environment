# fkcascade

Standard-library-only Go package for foreign-key cascade graph evaluation and
conflict interception for a relational database execution layer.

Import path: `prescreen.local/ps-69bcd10db0/fkcascade`

## What it does

- Composite foreign keys with paired columns and position-mapped cascade
  updates.
- SQL `MATCH SIMPLE` (any NULL component exempts the row) and `MATCH FULL`
  (all-NULL or all-NOT NULL; partial NULL is a violation).
- All five referential actions on `DELETE` and `UPDATE`:
  `CASCADE`, `SET NULL`, `SET DEFAULT`, `RESTRICT`, `NO ACTION`.
- Iterative fixed-point graph traversal with a per-row ledger, so
  self-referential trees and cyclic foreign-key graphs terminate and never
  overflow the stack.
- Diamond multi-path convergence: compatible demands merge (duplicate
  deletes collapse; `SET NULL` on distinct columns merges); contradictory
  demands (`DELETE` vs `UPDATE`, or different values for one column) raise
  `*ConflictError` before any mutation is applied.
- Timing-faithful checks: `RESTRICT` is checked immediately after each
  triggering parent mutation against the intermediate state; `NO ACTION` is
  checked at statement end against the final state.
- Atomic statements: a snapshot is taken before application; any error
  (`*RestrictError`, `*ConflictError`, `*ViolationError`, `*MatchFullError`,
  `*PKError`) restores the snapshot.

## Quick start

```go
schema, err := fkcascade.CompileSchema(
    []*fkcascade.Table{
        {Name: "parent", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
        {Name: "child",  Columns: []string{"id", "pid"}, PrimaryKey: []string{"id"}},
    },
    []*fkcascade.ForeignKey{{
        Name: "child_parent", Table: "child", Columns: []string{"pid"},
        RefTable: "parent", RefColumns: []string{"id"},
        OnDelete: fkcascade.ActionNoAction, // or ActionRestrict / ActionCascade ...
        Match:    fkcascade.MatchSimple,    // or MatchFull
    }},
)
if err != nil { panic(err) }
db, _ := fkcascade.NewDB(schema)

p, _ := db.Insert("parent", map[string]any{"id": 1})
c, _ := db.Insert("child", map[string]any{"id": 10, "pid": 1})

// An ordered atomic statement; root operation order matters for RESTRICT.
stmt := db.NewStatement().
    Delete("parent", p).
    Delete("child", c)
result, err := stmt.Execute()
// err may be *fkcascade.RestrictError / *fkcascade.ConflictError /
// *fkcascade.ViolationError / *fkcascade.MatchFullError, or wrap
// fkcascade.ErrRestrict / fkcascade.ErrConflict / fkcascade.ErrFKViolation.
_ = result
```

Use `stmt.Evaluate()` to inspect the ordered `*fkcascade.Plan` (including
provenance paths) without mutating the database. Convenience wrappers
`db.Insert`, `db.Delete`, and `db.Update` run one-root statements.

## Verification map

| Requirement | Tests |
| --- | --- |
| Self-referential tree multi-level cascade, deep chain termination | `TestSelfReferentialTreeCascade` |
| Cyclic two-table reference graph / cyclic row data | `TestRingForeignKeyCycle` |
| Composite key `MATCH SIMPLE` vs `MATCH FULL` NULL boundary | `TestCompositeKeyMatchNullBoundary` |
| Diamond `CASCADE` vs `SET NULL` conflict, abort and rollback | `TestDiamondConflictAbortsAndRollsBack` |
| Compatible diamond convergence and incompatible update values | `TestDiamondCompatibleConvergence` |
| `RESTRICT` immediate vs `NO ACTION` end check (delete ordering) | `TestRestrictVsNoActionDeleteOrdering` |
| Coordinated key swap: `NO ACTION` passes, `RESTRICT` rejects | `TestRestrictVsNoActionKeySwap` |
| Composite `UPDATE ... CASCADE` across three tables | `TestCompositeUpdateCascadeChain` |
| `SET DEFAULT` with anchor parent | `TestSetDefaultCascade` |
| Plan inspection, schema validation, missing rows | `TestEvaluatePlanInspection`, `TestSchemaValidation`, `TestRowNotFound` |

Run everything with:

```sh
go test ./... -count=1
go test -race ./...
go vet ./...
```
