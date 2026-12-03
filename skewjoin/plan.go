package skewjoin

import (
	"fmt"
	"sort"
)

// DetectionMode selects how HeavyKeys are derived.
type DetectionMode int

const (
	// DetectTwoPhaseSampling runs the two-phase sampling histogram (default).
	DetectTwoPhaseSampling DetectionMode = iota
	// DetectExactHistogram counts every key exactly.
	DetectExactHistogram
	// DetectPartitionStats builds runtime hash-partition statistics.
	DetectPartitionStats
)

// Config configures a Planner.
type Config[K comparable, L, R any] struct {
	// Workers is the number of simulated worker nodes. Default 4.
	Workers int
	// Env supplies hashing and exact wire sizes. A zero Env uses defaults.
	Env *Env[K, L, R]
	// Threshold is the strict heavy-key share. Default 0.30.
	Threshold float64
	// Detection selects the HeavyKeys identification path.
	Detection DetectionMode
	// Sample tunes two-phase sampling (used by DetectTwoPhaseSampling).
	Sample SampleOptions
	// HeavyKeys, when non-nil, bypass detection and pin the heavy set.
	HeavyKeys []K
	// Selection controls automatic strategy choice.
	Selection SelectionOptions
	// HashEntryOverhead is the modeled per-right-row hash-table entry cost in
	// bytes. Default 64.
	HashEntryOverhead int64
}

// Analysis is the detection result shared by all three cost evaluations.
type Analysis[K comparable] struct {
	LeftHistogram  Histogram[K]
	RightHistogram Histogram[K]
	Heavy          []HeavyKey[K]
	Sampling       TwoPhaseResult[K]
	PartitionStats []PartitionStat[K]
	Detection      DetectionMode
}

// Planner plans skew-aware join distributions.
type Planner[K comparable, L, R any] struct {
	cfg Config[K, L, R]
	env *Env[K, L, R]
}

// NewPlanner validates and normalizes config.
func NewPlanner[K comparable, L, R any](cfg Config[K, L, R]) (*Planner[K, L, R], error) {
	if cfg.Workers <= 0 {
		cfg.Workers = 4
	}
	if cfg.Threshold <= 0 {
		cfg.Threshold = DefaultHeavyThreshold
	}
	if cfg.HashEntryOverhead <= 0 {
		cfg.HashEntryOverhead = 64
	}
	if cfg.Env == nil {
		cfg.Env = &Env[K, L, R]{}
	}
	return &Planner[K, L, R]{cfg: cfg, env: cfg.Env}, nil
}

// Config returns the normalized configuration.
func (p *Planner[K, L, R]) Config() Config[K, L, R] { return p.cfg }

// Analyze builds histograms and identifies HeavyKeys using the configured mode.
// Detection always runs on the left (split) side; the right histogram is
// retained for cost accounting and for callers that want independent skew
// analysis.
func (p *Planner[K, L, R]) Analyze(left []Row[K, L], right []Row[K, R]) Analysis[K] {
	a := Analysis[K]{
		LeftHistogram:  BuildHistogram(left),
		RightHistogram: BuildHistogram(right),
		Detection:      p.cfg.Detection,
	}
	if p.cfg.HeavyKeys != nil {
		total := a.LeftHistogram.Total
		for _, key := range p.cfg.HeavyKeys {
			count := a.LeftHistogram.Counts[key]
			share := 0.0
			if total > 0 {
				share = float64(count) / float64(total)
			}
			a.Heavy = append(a.Heavy, HeavyKey[K]{Key: key, Count: count, Share: share})
		}
		sortHeavyKeys(a.Heavy)
		return a
	}
	switch p.cfg.Detection {
	case DetectExactHistogram:
		a.Heavy = DetectHeavyKeys(a.LeftHistogram, p.cfg.Threshold)
	case DetectPartitionStats:
		a.PartitionStats = BuildPartitionStats(left, p.env.HashKey, p.cfg.Workers)
		a.Heavy = HeavyKeysFromPartitionStats(a.PartitionStats, a.LeftHistogram.Total, p.cfg.Threshold)
	default:
		twoPhase := DetectHeavyKeysTwoPhase(left, p.cfg.Threshold, p.cfg.Sample)
		a.Sampling = twoPhase
		a.Heavy = twoPhase.Heavy
	}
	return a
}

// DeliveryKind classifies one routed row transfer.
type DeliveryKind int

const (
	DeliveryHashShuffle DeliveryKind = iota + 1
	DeliveryRoundRobinSplit
	DeliveryBroadcast
)

// Delivery is one ledger entry: a single row copy moving to one worker.
// Broadcast rows produce one Delivery per replicated copy.
type Delivery[K comparable] struct {
	Side      Side
	Kind      DeliveryKind
	RowID     int64
	Key       K
	ToWorker  int
	Bytes     int64
	CopyIndex int
}

// WorkerBundle is the concrete input set one simulated worker processes.
type WorkerBundle[K comparable, L, R any] struct {
	ID    int
	Left  []Row[K, L]
	Right []Row[K, R]
}

// KeyRoute is the per-key routing decision and load accounting.
type KeyRoute[K comparable] struct {
	Key   K
	Heavy bool

	LeftRows  int64
	RightRows int64

	// LeftMode is "hash_repartition" or "round_robin_split".
	LeftMode string
	// RightMode is "hash_repartition", "broadcast_to_holders" or
	// "broadcast_all".
	RightMode string

	// HashWorker is hash(key) mod Workers for hash-routed keys.
	HashWorker int
	// Holders are the workers holding the key's split left rows (heavy
	// broadcast targets), sorted ascending.
	Holders []int

	// LeftCountsByWorker / RightCopiesByWorker are length Workers load vectors.
	LeftCountsByWorker  []int64
	RightCopiesByWorker []int64
}

// Distribution is a fully materialized, executable routing plan: per-worker
// row bundles plus the complete delivery ledger and its exact Cost.
type Distribution[K comparable, L, R any] struct {
	Strategy   StrategyKind
	Workers    []WorkerBundle[K, L, R]
	Deliveries []Delivery[K]
	KeyRoutes  []KeyRoute[K]
	Cost       Cost
}

// Plan is the optimizer output: analysis, all three exact costs, the selected
// strategy and its executable Distribution, plus the selection reason.
type Plan[K comparable, L, R any] struct {
	Config   Config[K, L, R]
	Analysis Analysis[K]
	// HeavyKeys is the detected or pinned skew key set, ordered by
	// descending count with deterministic key-text tie-breaking.
	HeavyKeys    []K
	Strategy     StrategyKind
	Reason       string
	Costs        map[StrategyKind]Cost
	Distribution *Distribution[K, L, R]
}

func validStrategy(s StrategyKind) bool {
	for _, k := range AllStrategies {
		if k == s {
			return true
		}
	}
	return false
}

// Plan runs detection, evaluates all three strategies and selects one.
func (p *Planner[K, L, R]) Plan(left []Row[K, L], right []Row[K, R]) (*Plan[K, L, R], error) {
	analysis := p.Analyze(left, right)
	costs := make(map[StrategyKind]Cost, len(AllStrategies))
	distributions := make(map[StrategyKind]*Distribution[K, L, R], len(AllStrategies))
	for _, strategy := range AllStrategies {
		dist := p.route(left, right, analysis, strategy)
		costs[strategy] = dist.Cost
		distributions[strategy] = dist
	}
	chosen, reason := SelectStrategy(costs, p.cfg.Selection)
	heavyKeys := make([]K, 0, len(analysis.Heavy))
	for _, hk := range analysis.Heavy {
		heavyKeys = append(heavyKeys, hk.Key)
	}
	return &Plan[K, L, R]{
		Config:       p.cfg,
		Analysis:     analysis,
		HeavyKeys:    heavyKeys,
		Strategy:     chosen,
		Reason:       reason,
		Costs:        costs,
		Distribution: distributions[chosen],
	}, nil
}

// Route builds and returns the concrete Distribution for one strategy. It is
// the routing engine entry point and is useful for executing every candidate
// plan for conformance cross-checks.
func (p *Planner[K, L, R]) Route(left []Row[K, L], right []Row[K, R], strategy StrategyKind) (*Distribution[K, L, R], error) {
	if !validStrategy(strategy) {
		return nil, fmt.Errorf("skewjoin: unknown strategy %q", strategy)
	}
	analysis := p.Analyze(left, right)
	return p.route(left, right, analysis, strategy), nil
}

// Costs evaluates all three strategies without returning distributions.
func (p *Planner[K, L, R]) Costs(left []Row[K, L], right []Row[K, R]) map[StrategyKind]Cost {
	analysis := p.Analyze(left, right)
	costs := make(map[StrategyKind]Cost, len(AllStrategies))
	for _, strategy := range AllStrategies {
		costs[strategy] = p.route(left, right, analysis, strategy).Cost
	}
	return costs
}

type keyAccumulator[K comparable] struct {
	route   KeyRoute[K]
	holders map[int]struct{}
	rr      int
}

func (p *Planner[K, L, R]) route(
	left []Row[K, L],
	right []Row[K, R],
	analysis Analysis[K],
	strategy StrategyKind,
) *Distribution[K, L, R] {
	workers := p.cfg.Workers
	heavySet := make(map[K]struct{}, len(analysis.Heavy))
	for _, hk := range analysis.Heavy {
		heavySet[hk.Key] = struct{}{}
	}

	dist := &Distribution[K, L, R]{
		Strategy: strategy,
		Workers:  make([]WorkerBundle[K, L, R], workers),
	}
	for i := range dist.Workers {
		dist.Workers[i].ID = i
	}

	leftRows := make([]int64, workers)
	rightRows := make([]int64, workers)
	leftBytes := make([]int64, workers)
	rightBytes := make([]int64, workers)
	networkBytes := make([]int64, workers)

	var totalNetwork int64
	var broadcastCopies int64
	accs := make(map[K]*keyAccumulator[K])

	accFor := func(key K, heavy bool) *keyAccumulator[K] {
		acc, ok := accs[key]
		if !ok {
			acc = &keyAccumulator[K]{
				route: KeyRoute[K]{
					Key:                 key,
					Heavy:               heavy,
					HashWorker:          int(p.env.HashKey(key) % uint64(workers)),
					LeftCountsByWorker:  make([]int64, workers),
					RightCopiesByWorker: make([]int64, workers),
				},
				holders: make(map[int]struct{}),
			}
			accs[key] = acc
		}
		return acc
	}

	// Left side distribution.
	for _, row := range left {
		rowBytes := p.env.LeftRowBytes(row)
		heavy := strategy == StrategySplitBroadcast
		if heavy {
			_, heavy = heavySet[row.Key]
		}

		var target int
		var kind DeliveryKind
		if heavy {
			acc := accFor(row.Key, true)
			target = acc.rr % workers
			acc.rr++
			kind = DeliveryRoundRobinSplit
			acc.route.LeftMode = "round_robin_split"
			acc.route.LeftRows++
			acc.route.LeftCountsByWorker[target]++
			acc.holders[target] = struct{}{}
		} else {
			target = int(p.env.HashKey(row.Key) % uint64(workers))
			kind = DeliveryHashShuffle
			acc := accFor(row.Key, false)
			acc.route.LeftMode = "hash_repartition"
			acc.route.LeftRows++
			acc.route.HashWorker = target
			acc.route.LeftCountsByWorker[target]++
		}

		dist.Workers[target].Left = append(dist.Workers[target].Left, row)
		dist.Deliveries = append(dist.Deliveries, Delivery[K]{
			Side: SideLeft, Kind: kind, RowID: row.ID, Key: row.Key,
			ToWorker: target, Bytes: rowBytes,
		})
		leftRows[target]++
		leftBytes[target] += rowBytes
		networkBytes[target] += rowBytes
		totalNetwork += rowBytes
	}

	// Right side distribution.
	for _, row := range right {
		rowBytes := p.env.RightRowBytes(row)
		heavyKey := strategy == StrategySplitBroadcast
		if heavyKey {
			_, heavyKey = heavySet[row.Key]
		}

		switch {
		case strategy == StrategyFullBroadcast:
			acc := accFor(row.Key, false)
			acc.route.RightMode = "broadcast_all"
			acc.route.RightRows++
			for worker := 0; worker < workers; worker++ {
				dist.Workers[worker].Right = append(dist.Workers[worker].Right, row)
				dist.Deliveries = append(dist.Deliveries, Delivery[K]{
					Side: SideRight, Kind: DeliveryBroadcast, RowID: row.ID, Key: row.Key,
					ToWorker: worker, Bytes: rowBytes, CopyIndex: worker,
				})
				rightRows[worker]++
				rightBytes[worker] += rowBytes
				networkBytes[worker] += rowBytes
				totalNetwork += rowBytes
				broadcastCopies++
				acc.route.RightCopiesByWorker[worker]++
			}

		case heavyKey:
			acc := accFor(row.Key, true)
			holders := sortedWorkers(acc.holders)
			if len(holders) == 0 {
				// Defensive fallback: a pinned heavy key with no left holder
				// is hash-routed so no right row is ever dropped.
				target := int(p.env.HashKey(row.Key) % uint64(workers))
				dist.Workers[target].Right = append(dist.Workers[target].Right, row)
				dist.Deliveries = append(dist.Deliveries, Delivery[K]{
					Side: SideRight, Kind: DeliveryHashShuffle, RowID: row.ID, Key: row.Key,
					ToWorker: target, Bytes: rowBytes,
				})
				rightRows[target]++
				rightBytes[target] += rowBytes
				networkBytes[target] += rowBytes
				totalNetwork += rowBytes
				acc.route.RightMode = "hash_repartition"
				acc.route.RightRows++
				acc.route.HashWorker = target
				acc.route.RightCopiesByWorker[target]++
				continue
			}
			acc.route.RightMode = "broadcast_to_holders"
			acc.route.RightRows++
			for copyIndex, worker := range holders {
				dist.Workers[worker].Right = append(dist.Workers[worker].Right, row)
				dist.Deliveries = append(dist.Deliveries, Delivery[K]{
					Side: SideRight, Kind: DeliveryBroadcast, RowID: row.ID, Key: row.Key,
					ToWorker: worker, Bytes: rowBytes, CopyIndex: copyIndex,
				})
				rightRows[worker]++
				rightBytes[worker] += rowBytes
				networkBytes[worker] += rowBytes
				totalNetwork += rowBytes
				broadcastCopies++
				acc.route.RightCopiesByWorker[worker]++
			}

		default:
			target := int(p.env.HashKey(row.Key) % uint64(workers))
			kind := DeliveryHashShuffle
			acc := accFor(row.Key, false)
			acc.route.RightMode = "hash_repartition"
			acc.route.RightRows++
			acc.route.HashWorker = target
			acc.route.RightCopiesByWorker[target]++
			dist.Workers[target].Right = append(dist.Workers[target].Right, row)
			dist.Deliveries = append(dist.Deliveries, Delivery[K]{
				Side: SideRight, Kind: kind, RowID: row.ID, Key: row.Key,
				ToWorker: target, Bytes: rowBytes,
			})
			rightRows[target]++
			rightBytes[target] += rowBytes
			networkBytes[target] += rowBytes
			totalNetwork += rowBytes
		}
	}

	// Deterministic per-key route table.
	routes := make([]KeyRoute[K], 0, len(accs))
	for _, acc := range accs {
		route := acc.route
		if route.Heavy {
			route.Holders = sortedWorkers(acc.holders)
		}
		routes = append(routes, route)
	}
	sort.Slice(routes, func(i, j int) bool {
		return KeyString(routes[i].Key) < KeyString(routes[j].Key)
	})
	dist.KeyRoutes = routes

	cost := p.buildCost(strategy, workers, leftRows, rightRows, leftBytes, rightBytes, networkBytes, totalNetwork, broadcastCopies)
	cost.Score = cost.ScoreWith(p.cfg.Selection)
	cost.Feasible = p.cfg.Selection.MemoryLimitBytes <= 0 ||
		cost.MaxWorkerMemoryBytes <= p.cfg.Selection.MemoryLimitBytes
	dist.Cost = cost
	return dist
}

func (p *Planner[K, L, R]) buildCost(
	strategy StrategyKind,
	workers int,
	leftRows, rightRows, leftBytes, rightBytes, networkBytes []int64,
	totalNetwork, broadcastCopies int64,
) Cost {
	workerCosts := make([]WorkerCost, workers)
	var maxNetwork, maxMemory, maxRows int64
	var sumNetwork, sumMemory, sumRows float64
	for i := 0; i < workers; i++ {
		memory := leftBytes[i] + rightBytes[i] + rightRows[i]*p.cfg.HashEntryOverhead
		totalRows := leftRows[i] + rightRows[i]
		workerCosts[i] = WorkerCost{
			WorkerID:     i,
			LeftRows:     leftRows[i],
			RightRows:    rightRows[i],
			LeftBytes:    leftBytes[i],
			RightBytes:   rightBytes[i],
			NetworkBytes: networkBytes[i],
			MemoryBytes:  memory,
		}
		if networkBytes[i] > maxNetwork {
			maxNetwork = networkBytes[i]
		}
		if memory > maxMemory {
			maxMemory = memory
		}
		if totalRows > maxRows {
			maxRows = totalRows
		}
		sumNetwork += float64(networkBytes[i])
		sumMemory += float64(memory)
		sumRows += float64(totalRows)
	}
	avgRows := sumRows / float64(workers)
	avgMemory := sumMemory / float64(workers)
	avgNetwork := sumNetwork / float64(workers)

	var rowImbalance, byteImbalance float64
	if avgRows > 0 && maxRows > 0 {
		rowImbalance = float64(maxRows)/avgRows - 1
	}
	if avgMemory > 0 && maxMemory > 0 {
		byteImbalance = float64(maxMemory)/avgMemory - 1
	}
	return Cost{
		Strategy:              strategy,
		NetworkBytes:          totalNetwork,
		MaxWorkerNetworkBytes: maxNetwork,
		AvgWorkerNetworkBytes: avgNetwork,
		MaxWorkerMemoryBytes:  maxMemory,
		AvgWorkerMemoryBytes:  avgMemory,
		MaxWorkerRows:         maxRows,
		AvgWorkerRows:         avgRows,
		MaxRowImbalance:       rowImbalance,
		MaxByteImbalance:      byteImbalance,
		BroadcastCopies:       broadcastCopies,
		WorkerCosts:           workerCosts,
	}
}

func sortedWorkers(set map[int]struct{}) []int {
	out := make([]int, 0, len(set))
	for worker := range set {
		out = append(out, worker)
	}
	sort.Ints(out)
	return out
}

// Operator is one node in the logical distribution operator plan.
type Operator[K comparable] struct {
	ID      string
	Kind    string
	Side    Side
	Keys    []K
	Workers int
	Detail  string
}

// OperatorPlan is the human/optimizer-facing operator DAG description of a
// planned distribution. It complements the executable Distribution ledger.
type OperatorPlan[K comparable] struct {
	Strategy  StrategyKind
	HeavyKeys []K
	Operators []Operator[K]
	KeyRoutes []KeyRoute[K]
}

// OperatorPlan builds the operator-level plan for the selected strategy.
func (p *Plan[K, L, R]) OperatorPlan() OperatorPlan[K] {
	op := OperatorPlan[K]{
		Strategy:  p.Strategy,
		KeyRoutes: p.Distribution.KeyRoutes,
	}
	for _, hk := range p.Analysis.Heavy {
		op.HeavyKeys = append(op.HeavyKeys, hk.Key)
	}
	w := p.Config.Workers
	heavyText := KeyStrings(op.HeavyKeys)

	op.Operators = append(op.Operators,
		Operator[K]{ID: "scan-left", Kind: "Scan", Side: SideLeft, Workers: w, Detail: "scan left table"},
		Operator[K]{ID: "scan-right", Kind: "Scan", Side: SideRight, Workers: w, Detail: "scan right table"},
	)

	switch p.Strategy {
	case StrategyFullHash:
		op.Operators = append(op.Operators,
			Operator[K]{ID: "shuffle-left", Kind: "HashShuffle", Side: SideLeft, Workers: w, Detail: "hash(key) mod workers for all left rows"},
			Operator[K]{ID: "shuffle-right", Kind: "HashShuffle", Side: SideRight, Workers: w, Detail: "hash(key) mod workers for all right rows"},
		)
	case StrategySplitBroadcast:
		op.Operators = append(op.Operators,
			Operator[K]{ID: "split-heavy-left", Kind: "RoundRobinSplit", Side: SideLeft, Keys: op.HeavyKeys, Workers: w,
				Detail: fmt.Sprintf("per-key round-robin split of heavy left rows %s across %d workers; each heavy left row lands on exactly one worker", heavyText, w)},
			Operator[K]{ID: "shuffle-normal-left", Kind: "HashShuffle", Side: SideLeft, Workers: w,
				Detail: "hash(key) mod workers for non-heavy left rows"},
			Operator[K]{ID: "broadcast-heavy-right", Kind: "Broadcast", Side: SideRight, Keys: op.HeavyKeys, Workers: w,
				Detail: fmt.Sprintf("replicate heavy right rows %s once to each holder of the matching split left key", heavyText)},
			Operator[K]{ID: "shuffle-normal-right", Kind: "HashShuffle", Side: SideRight, Workers: w,
				Detail: "hash(key) mod workers for non-heavy right rows"},
		)
	case StrategyFullBroadcast:
		op.Operators = append(op.Operators,
			Operator[K]{ID: "shuffle-left", Kind: "HashShuffle", Side: SideLeft, Workers: w, Detail: "hash(key) mod workers for all left rows"},
			Operator[K]{ID: "broadcast-right-all", Kind: "Broadcast", Side: SideRight, Workers: w,
				Detail: fmt.Sprintf("replicate the entire right table to all %d workers", w)},
		)
	}

	op.Operators = append(op.Operators,
		Operator[K]{ID: "local-join", Kind: "LocalHashJoin", Workers: w, Detail: "each worker builds a hash index on its right bundle and probes its left bundle on Key"},
		Operator[K]{ID: "collect", Kind: "Collect", Workers: 1, Detail: "collect and merge match streams from all workers"},
	)
	return op
}

// KeyStrings formats keys deterministically.
func KeyStrings[K comparable](keys []K) []string {
	out := make([]string, len(keys))
	for i, key := range keys {
		out[i] = KeyString(key)
	}
	return out
}
