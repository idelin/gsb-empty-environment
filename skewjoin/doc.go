// Package skewjoin implements skew-aware equi-join planning, routing and
// concurrent execution for a simulated shared-nothing distributed SQL engine.
//
// The package is intentionally standard-library only and is generic over the
// join-key type K (any comparable type, including struct keys that encode a
// SQL NULL placeholder) and the left/right payload types.
//
// # Strategy overview
//
// Given W simulated workers and a set of detected heavy (skewed) join keys H,
// the planner compares three exact routing strategies:
//
//   - StrategyFullHash: every row of both sides is hash-repartitioned by
//     hash(key) mod W. A heavy key funnels all of its rows into one worker,
//     which is the classic OOM / hundred-fold slowdown failure.
//   - StrategySplitBroadcast: non-heavy keys keep exact hash partitioning on
//     both sides; heavy-key LEFT rows are split with deterministic per-key
//     round-robin across all workers (each left row lands on exactly one
//     worker), while the matching heavy-key RIGHT rows are broadcast (one
//     full copy per holder) to every worker that received that key's left
//     rows. Each skewed left row therefore observes the complete right set of
//     its key exactly once.
//   - StrategyFullBroadcast: the entire right table is replicated to every
//     worker while the left side is hash-partitioned. Correct but expensive
//     in network bytes and per-worker memory.
//
// Every strategy produces the same join result; the cost model accounts for
// the exact routed wire bytes (including broadcast copies), per-worker inbound
// bytes and the modeled peak hash-join memory. The concurrent Cluster executes
// a Distribution on one goroutine per worker and can be cross-checked against
// ReferenceJoin, the single-machine hash join.
//
// Typical usage:
//
//	planner, _ := skewjoin.NewPlanner(skewjoin.Config[Key, Order, User]{
//	    Workers: 8,
//	    Env:     env,
//	})
//	plan, _ := planner.Plan(leftRows, rightRows)
//	result, _ := skewjoin.NewCluster(env).Execute(ctx, plan.Distribution)
//	reference := skewjoin.ReferenceJoin(leftRows, rightRows)
//	skewjoin.PairMultisetEqual(result.Matches, reference)
package skewjoin
