# Cluster Autoscaler decision planner

A dependency-free Go package that implements the decision core of a
cluster-autoscaler-style control plane. It models resource vector packing,
pending-pod eligibility, node-group expansion, full re-placement for
scale-down, disruption budgets, and anti-flapping cooldowns.

Only the Go standard library is used.

## Import paths

The canonical package is:

```go
import "prescreen.local/ps-6d89063d8b/autoscaler"
```

For convenience the module root and `pkg/autoscaler` also re-export the same
API:

```go
import ca "prescreen.local/ps-6d89063d8b"
```

## Model

`Resources` is an abstract integral vector (`CPU`, `Memory`, `GPU`,
`Storage`). Callers may use whole cores, milli-CPU, bytes, GiB, or any other
unit, as long as all nodes and pods use the same unit consistently.

`Node` describes existing capacity, labels, taints, and already scheduled
pods. `NodeGroup` describes a homogeneous template plus `MinSize`, `MaxSize`,
and price. A node group with `MaxSize == 0` has no expansion slots; set
`Unlimited: true` or a negative `MaxSize` for no upper bound.

`Pod` carries requests, optional observed usage, node selectors, tolerations,
node/pod affinity, topology-spread constraints, disruption metadata, and the
owner controller kind. A scheduled pod with no regular controller is treated
as an orphan and is not eviction-safe.

## Scale-up

```go
plan, err := autoscaler.PlanScaleUp(cluster, pendingPods, autoscaler.ScaleUpOptions{
    Expander: autoscaler.ExpanderOptimal,
})
```

`PlanScaleUp` performs the following:

1. `FilterPendingPods` removes non-pending pods, DaemonSet/static pods, pods
   blocked by conditions new nodes cannot fix, and pods whose selector,
   taints, or volume zone cannot be satisfied by any node template.
2. Each node group is simulated independently. The template's resources,
   labels, zone, taints, `MinSize`, `MaxSize`, and price are applied.
3. Equivalent pods (same requests and scheduling constraints) are grouped.
   Unconstrained batches use a class fast path, while constrained pods use
   best-fit placement and a bounded exact-search fallback.
4. The minimal number of new nodes is selected by scanning upward from a
   resource/pod-count/anti-affinity lower bound. `Zones` are ordered by pod
   demand and existing-zone balance so a one-node expansion lands in the
   required zone.
5. The selected expander chooses among groups:
   - `ExpanderOptimal` / `ExpanderBestFit`: added nodes, then waste, then price.
   - `ExpanderLeastWaste`: unused fraction of new-node capacity.
   - `ExpanderPrice`: total node price, then node count.
   - `ExpanderMostPods`: scheduled pods, then node count.
   - `ExpanderRandom`: deterministic by `RandomSeed`.

The result includes placements, generated nodes, unscheduled pods, rejection
reasons, and every group alternative.

## Scale-down

```go
plan, err := autoscaler.PlanScaleDown(cluster, now, autoscaler.DefaultScaleDownOptions())
```

Stages:

1. Utilization is computed from requests (or `Pod.Usage` when supplied),
   after removing DaemonSet and mirror-pod occupancy.
2. Nodes below the CPU/memory thresholds become candidates. Candidate nodes
   must satisfy `ScaleDownUnneededTime` and the global
   `ScaleDownDelayAfterAdd` / `ScaleDownDelayAfterDelete` /
   `ScaleDownDelayAfterFailure` windows.
3. Candidate nodes with local-storage pods, static/mirror pods, orphan pods,
   PDB violations, or node-group `minSize` violations are blocked.
4. A full re-placement simulation clears all movable pods from surviving
   nodes and tries to place every movable pod, including pods evacuated from
   candidates, back onto the surviving node set. Required pod affinity,
   anti-affinity, node affinity, taints, resource limits, max-pod limits, and
   `DoNotSchedule` topology spread are checked.
5. If the whole candidate set conflicts, a maximal feasible subset is grown
   one node at a time, which detects pairwise replay conflicts.

DaemonSet pods disappear with the removed node and do not block scale-down.
Local-storage, static, and orphan pods do block because they cannot be safely
recreated elsewhere.

`SimulateScaleDown` / `ReplayScaleDown` can be called directly to verify an
explicit candidate set.

## Cooldown state machine

```go
state := autoscaler.NewCooldownState()
state.RecordScaleUp(t0)

// In each control-loop iteration:
plan, _ := autoscaler.PlanScaleDown(cluster, now, autoscaler.ScaleDownOptions{
    State:                       state,
    ScaleDownDelayAfterAdd:      10 * time.Minute,
    ScaleDownUnneededTime:       10 * time.Minute,
    ScaleDownDelayAfterDelete:   10 * time.Minute,
    CPUUtilizationThreshold:     0.5,
    MemoryUtilizationThreshold:  0.5,
})
```

The planner observes every node on each call. Timers are continuous: a node
that becomes needed again loses its accumulated unneeded duration. Every
scale-up resets all unneeded timers, preventing immediate oscillation.
Record the outcome explicitly:

```go
if plan.Feasible && len(plan.Candidates) > 0 {
    state.RecordScaleDown(now)
}
```

## Defaults

- `DefaultScaleDownOptions()` uses 50% CPU/memory thresholds, a 10-minute
  unneeded window, and 10-minute add/delete cooldowns.
- A literal zero threshold means zero (only completely idle resource
  dimensions qualify). Use `DefaultScaleDownOptions()` for conservative
  production defaults.
- `MaxSize == 0` means the group cannot expand. Set a positive value, or use
  `Unlimited: true`.

## Verification

```sh
go test ./...
go vet ./...
```

Tests cover expander selection, mixed bin packing, equivalent-batch
acceleration, anti-affinity separation, zone/taint/max-size handling,
scale-down replay conflicts, local-storage/orphan/PDB guards, DaemonSet
exclusion, and strict cooldown/unneeded-time behavior.
