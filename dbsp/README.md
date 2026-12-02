# dbsp

`dbsp` is a dependency-free Go implementation of a DBSP-style Z-set incremental
view maintenance engine. It uses only the Go standard library and supports
generic comparable row types.

Import:

```go
import "prescreen.local/ps-a75378464b/dbsp"
```

## Z-Sets

`dbsp.ZSet[T]` is `map[T]int`. Integer weights are multiplicities:

- positive weight: insertion or positive batch change;
- negative weight: deletion or negative batch change;
- a resulting zero weight removes the key automatically.

`Table[T]` retains the cumulative source relation. A mutation such as
`Update(old, next)` returns the batch delta `-old + next`; apply that same delta
to the incremental operator graph.

## Operator graph

Unary operators implement:

```go
type Operator[In, Out comparable] interface {
    Step(delta ZSet[In]) ZSet[Out]
}
```

Available operators:

- `NewFilter`: weighted selection; deletion deltas are evaluated against their
  own row value.
- `NewProject`: projection and weight addition when rows collapse to one key.
- `NewDistinct`: retains underlying multiplicities and emits only `0 -> positive`
  and `positive -> 0` presence flips.
- `NewJoin`: stateful inner equi-join with `Apply(leftDelta, rightDelta)`.
- `NewCountBy`, `NewSumBy`, `NewMinBy`, `NewMaxBy`: grouped aggregates.
- `Compose` and `NewPipeline`: chain unary operators and accumulate output.

The join step emits exactly:

```text
ΔA ⋈ B_prev + A_prev ⋈ ΔB + ΔA ⋈ ΔB
```

Previous states are used for the first two terms; both states advance only
after all three terms are computed. This handles simultaneous changes on both
sides without missing or double-counting the same-batch cross product.

Aggregates emit updates to current group-result rows. `MIN` and `MAX` keep a
multiplicity map per metric value, so deleting the current extremum scans for
the exact next value. Groups with zero weighted rows are removed automatically.

## Minimal wiring

```go
orders := dbsp.NewTable[Order]()

filtered := dbsp.NewFilter(func(o Order) bool { return o.Amount > 0 })
projected := dbsp.NewProject(orderToLine)
distinct := dbsp.NewDistinct[OrderLine]()
join := dbsp.NewJoin(lineCustomerID, customerID, combine)
countByRegion := dbsp.NewCountBy(lineRegion)

delta := orders.Update(oldOrder, newOrder)

filteredDelta := filtered.Step(delta)
projectedDelta := projected.Step(filteredDelta)
distinctDelta := distinct.Step(projectedDelta)

joinDelta := join.Apply(distinctDelta, customerDelta)
countDelta := countByRegion.Step(joinDelta)

// Accumulate countDelta into the materialized output Z-set, or wrap
// countByRegion with dbsp.NewPipeline.
```

The package also provides pure full-recomputation references such as
`FilterZSet`, `ProjectZSet`, `DistinctZSet`, `JoinZSet`, `CountByZSet`,
`SumByZSet`, `MinByZSet`, and `MaxByZSet`.

## Verification

The randomized tests generate reproducible insert/delete/update batches,
including batches that change both join sides, and compare every accumulated
incremental stage at every step with a from-scratch recomputation:

```bash
go test ./dbsp -count=1
go test -race ./dbsp -count=1
go vet ./...
```

`ExampleJoin` is a runnable end-to-end example under `example_test.go`.
