# Kubernetes taint/toleration controller

`prescreen.local/ps-86f0a7a1e1` is an importable, standard-library-only Go
package that implements Kubernetes taint matching, hard/soft scheduling
decisions, and a cancelable `NoExecute` eviction state machine.

## Matching rules

- `Equal` (the default when `Operator` is empty) matches both key and value.
- `Exists` matches the key and ignores the value.
- An empty key with `Exists` matches every taint key.
- An empty toleration effect matches every taint effect.
- Unknown operators do not match.

## Scheduling and eviction decisions

`EvaluateNoSchedule` blocks admission when any `NoSchedule` taint is
untolerated. `EvaluatePreferNoSchedule` reports each untolerated
`PreferNoSchedule` taint and applies a default penalty of 100 per taint.

`EvaluateNoExecute` is independent of scheduling:

- Any untolerated `NoExecute` taint causes immediate eviction.
- Otherwise every active `NoExecute` taint must have a matching toleration.
- Finite grace periods start at `Taint.TimeAdded` and the earliest deadline
  wins. The minimum finite `tolerationSeconds` among matching tolerations is
  used for each taint.
- A matching toleration with nil `TolerationSeconds` makes that taint
  unlimited and takes precedence over finite tolerations for the same taint.
- A zero or negative `tolerationSeconds` expires immediately.

## Stateful controller

`Controller` reconciles a complete taint/toleration snapshot, starts a timer at
the earliest deadline, and cancels or recalculates it when the snapshot
changes. If a taint has no `TimeAdded`, the controller records its first
observation and preserves it while the same taint remains present. A removed
and re-added taint starts a new grace period.

Timers are generation-guarded, so a callback from a replaced or removed timer
cannot evict a Pod.

```go
package main

import (
	"fmt"
	"time"

	taint "prescreen.local/ps-86f0a7a1e1"
)

func main() {
	seconds := int64(30)
	tolerations := []taint.Toleration{{
		Key:               "node.kubernetes.io/unreachable",
		Operator:          taint.TolerationOpExists,
		Effect:            taint.EffectNoExecute,
		TolerationSeconds: &seconds,
	}}
	taints := []taint.Taint{{
		Key:    "node.kubernetes.io/unreachable",
		Effect: taint.EffectNoExecute,
	}}

	decision := taint.Evaluate(tolerations, taints, time.Now())
	fmt.Println(decision.Admitted, decision.NoExecute.Action)

	controller := taint.NewController(taint.WithEvictionHandler(func(event taint.EvictionEvent) {
		fmt.Printf("evict: %s at %s\n", event.Reason, event.At)
	}))
	defer controller.Stop()
	controller.Update(taints, tolerations)
}
```

Use `WithClock` and a deterministic `Clock` implementation in tests. Run the
suite with:

```sh
go test -race ./...
```
