package skewjoin

import (
	"math"
	"sort"
)

// StrategyKind enumerates the three routable join strategies compared by the
// optimizer.
type StrategyKind string

const (
	// StrategyFullHash hash-repartitions both sides by join key.
	StrategyFullHash StrategyKind = "full_hash_shuffle"
	// StrategySplitBroadcast splits heavy-key left rows round-robin and
	// broadcasts the matching heavy-key right rows to their holders.
	StrategySplitBroadcast StrategyKind = "split_and_broadcast"
	// StrategyFullBroadcast replicates the entire right table to every worker
	// and hash-partitions the left side.
	StrategyFullBroadcast StrategyKind = "full_broadcast"
)

// AllStrategies is the deterministic comparison order used for tie-breaking.
var AllStrategies = []StrategyKind{
	StrategyFullHash,
	StrategySplitBroadcast,
	StrategyFullBroadcast,
}

// WorkerCost is the exact accounting for one simulated worker.
type WorkerCost struct {
	WorkerID     int
	LeftRows     int64
	RightRows    int64
	LeftBytes    int64
	RightBytes   int64
	NetworkBytes int64
	MemoryBytes  int64
}

// Cost is the precise network-byte and memory model of one strategy. All byte
// figures are derived from the same row-level routing ledger that the executor
// uses, so the model is exact rather than an estimate.
type Cost struct {
	Strategy StrategyKind

	// NetworkBytes is the total wire volume of every delivery, including one
	// full charge per broadcast copy.
	NetworkBytes int64
	// MaxWorkerNetworkBytes is the largest inbound byte volume at any worker.
	MaxWorkerNetworkBytes int64
	AvgWorkerNetworkBytes float64

	// MemoryBytes figures model the peak resident hash-join footprint: the
	// routed left+right rows plus per-right-row hash-table entry overhead.
	MaxWorkerMemoryBytes int64
	AvgWorkerMemoryBytes float64

	// Row load statistics (the OOM-relevant dimension).
	MaxWorkerRows int64
	AvgWorkerRows float64

	// MaxRowImbalance and MaxByteImbalance are max/avg - 1 across workers.
	MaxRowImbalance  float64
	MaxByteImbalance float64

	// BroadcastCopies counts replicated right-row copies beyond the single
	// copy a hash shuffle would deliver.
	BroadcastCopies int64

	WorkerCosts []WorkerCost

	// Score is the optimizer's weighted composite (lower is better).
	Score float64
	// Feasible reports whether the hard memory limit (if any) is respected.
	Feasible bool
}

// SelectionOptions controls automatic strategy choice.
type SelectionOptions struct {
	// Force pins the strategy; the planner still computes all Cost records.
	Force StrategyKind
	// MemoryLimitBytes is a hard per-worker peak-memory cap. Zero disables it.
	MemoryLimitBytes int64
	// MaxByteImbalance rejects plans whose max/avg memory ratio minus one
	// exceeds this value. Zero disables the balance guard. Default zero.
	MaxByteImbalance float64
	// NetworkWeight weights NetworkBytes in the composite score. Default 1.
	NetworkWeight float64
	// MemoryWeight weights MaxWorkerMemoryBytes in the composite score. Default 1.
	MemoryWeight float64
}

func (o SelectionOptions) normalized() SelectionOptions {
	if o.NetworkWeight == 0 {
		o.NetworkWeight = 1
	}
	if o.MemoryWeight == 0 {
		o.MemoryWeight = 1
	}
	return o
}

// Score computes the weighted composite for a cost record.
func (c Cost) ScoreWith(opts SelectionOptions) float64 {
	o := opts.normalized()
	return o.NetworkWeight*float64(c.NetworkBytes) +
		o.MemoryWeight*float64(c.MaxWorkerMemoryBytes)
}

// SelectStrategy ranks the three cost records and returns the chosen strategy
// plus a human-readable reason. Rules, in order:
//
//  1. Force, when set to a known strategy.
//  2. Apply the hard memory limit and the optional imbalance guard.
//  3. Pick the lowest weighted score among eligible plans; ties break in
//     AllStrategies order (full hash first, since it is simplest when equal).
func SelectStrategy(costs map[StrategyKind]Cost, opts SelectionOptions) (StrategyKind, string) {
	opts = opts.normalized()
	if opts.Force != "" {
		if _, ok := costs[opts.Force]; ok {
			return opts.Force, "forced by SelectionOptions.Force"
		}
	}

	type candidate struct {
		kind  StrategyKind
		cost  Cost
		score float64
	}

	eligible := make([]candidate, 0, len(AllStrategies))
	var feasibleAll []candidate
	for _, kind := range AllStrategies {
		cost, ok := costs[kind]
		if !ok {
			continue
		}
		cost.Score = cost.ScoreWith(opts)
		score := cost.Score
		item := candidate{kind: kind, cost: cost, score: score}
		feasible := true
		if opts.MemoryLimitBytes > 0 && cost.MaxWorkerMemoryBytes > opts.MemoryLimitBytes {
			feasible = false
		}
		cost.Feasible = feasible
		costs[kind] = cost
		if feasible {
			feasibleAll = append(feasibleAll, item)
		}
		if feasible && (opts.MaxByteImbalance <= 0 || cost.MaxByteImbalance <= opts.MaxByteImbalance) {
			eligible = append(eligible, item)
		}
	}

	pool := eligible
	reason := "lowest weighted network+memory score among balanced feasible plans"
	if len(pool) == 0 {
		pool = feasibleAll
		reason = "balance guard rejected every plan; choosing lowest score among memory-feasible plans"
	}
	if len(pool) == 0 {
		pool = make([]candidate, 0, len(AllStrategies))
		for _, kind := range AllStrategies {
			if cost, ok := costs[kind]; ok {
				pool = append(pool, candidate{kind: kind, cost: cost, score: cost.Score})
			}
		}
		reason = "memory limit rejected every plan; choosing lowest weighted score"
	}

	best := pool[0]
	for _, item := range pool[1:] {
		if item.score < best.score {
			best = item
		}
	}
	return best.kind, reason
}

// RankCosts returns costs sorted by ascending composite score for reporting.
func RankCosts(costs map[StrategyKind]Cost, opts SelectionOptions) []Cost {
	opts = opts.normalized()
	ranked := make([]Cost, 0, len(costs))
	for _, kind := range AllStrategies {
		cost, ok := costs[kind]
		if !ok {
			continue
		}
		cost.Score = cost.ScoreWith(opts)
		ranked = append(ranked, cost)
	}
	sort.SliceStable(ranked, func(i, j int) bool {
		if ranked[i].Score != ranked[j].Score {
			return ranked[i].Score < ranked[j].Score
		}
		return strategyIndex(ranked[i].Strategy) < strategyIndex(ranked[j].Strategy)
	})
	return ranked
}

func strategyIndex(kind StrategyKind) int {
	for i, k := range AllStrategies {
		if k == kind {
			return i
		}
	}
	return math.MaxInt
}
