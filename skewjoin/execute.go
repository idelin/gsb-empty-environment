package skewjoin

import (
	"context"
	"errors"
	"sync"
	"time"
)

// WorkerStat is the execution accounting of one simulated worker.
type WorkerStat struct {
	WorkerID             int
	LeftRows             int64
	RightRows            int64
	Matches              int64
	InputBytes           int64
	EstimatedMemoryBytes int64
	Duration             time.Duration
}

// ExecutionStats aggregates the concurrent cluster run.
type ExecutionStats struct {
	Workers           int
	TotalMatches      int64
	TotalNetworkBytes int64
	TotalDuration     time.Duration
	WorkerStats       []WorkerStat
	PeakWorkerRows    int64
	MaxRowImbalance   float64
}

// Result is the join output plus execution statistics. Matches are sorted by
// (Left.ID, Right.ID).
type Result[K comparable, L, R any] struct {
	Matches []Match[K, L, R]
	Stats   ExecutionStats
}

// Cluster is a concurrent simulated worker set. Each Distribution worker
// bundle is processed by its own goroutine with a private hash index, so the
// join executes in parallel and is safe under `go test -race`.
type Cluster[K comparable, L, R any] struct {
	env *Env[K, L, R]
}

// NewCluster creates a Cluster bound to the same Env used for planning.
func NewCluster[K comparable, L, R any](env *Env[K, L, R]) *Cluster[K, L, R] {
	if env == nil {
		env = &Env[K, L, R]{}
	}
	return &Cluster[K, L, R]{env: env}
}

type workerOutcome[K comparable, L, R any] struct {
	stat    WorkerStat
	matches []Match[K, L, R]
	err     error
}

// Execute runs the distribution on W concurrent workers and merges results.
func (c *Cluster[K, L, R]) Execute(
	ctx context.Context,
	dist *Distribution[K, L, R],
) (*Result[K, L, R], error) {
	if dist == nil {
		return nil, errors.New("skewjoin: nil distribution")
	}
	if ctx == nil {
		ctx = context.Background()
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}

	workers := len(dist.Workers)
	outcomes := make(chan workerOutcome[K, L, R], workers)
	var wg sync.WaitGroup
	clusterStart := time.Now()

	for i := range dist.Workers {
		wg.Add(1)
		go func(bundle WorkerBundle[K, L, R]) {
			defer wg.Done()
			outcomes <- c.runWorker(ctx, bundle, dist.Cost.WorkerCosts[bundle.ID])
		}(dist.Workers[i])
	}

	wg.Wait()
	close(outcomes)

	var all []Match[K, L, R]
	stats := ExecutionStats{
		Workers:           workers,
		TotalNetworkBytes: dist.Cost.NetworkBytes,
		WorkerStats:       make([]WorkerStat, 0, workers),
	}
	var execErr error
	for outcome := range outcomes {
		if outcome.err != nil && execErr == nil {
			execErr = outcome.err
		}
		stats.WorkerStats = append(stats.WorkerStats, outcome.stat)
		stats.TotalMatches += outcome.stat.Matches
		all = append(all, outcome.matches...)
	}
	stats.TotalDuration = time.Since(clusterStart)

	// Worker outcomes arrive in completion order; restore worker order and
	// derive the measured load-balance figures.
	sortWorkerStats(stats.WorkerStats)
	var peakRows int64
	var sumRows float64
	for _, ws := range stats.WorkerStats {
		rows := ws.LeftRows + ws.RightRows
		if rows > peakRows {
			peakRows = rows
		}
		sumRows += float64(rows)
	}
	stats.PeakWorkerRows = peakRows
	if workers > 0 && sumRows > 0 {
		avg := sumRows / float64(workers)
		stats.MaxRowImbalance = float64(peakRows)/avg - 1
	}

	sortMatchesByID(all)
	return &Result[K, L, R]{Matches: all, Stats: stats}, execErr
}

func (c *Cluster[K, L, R]) runWorker(
	ctx context.Context,
	bundle WorkerBundle[K, L, R],
	wc WorkerCost,
) workerOutcome[K, L, R] {
	start := time.Now()
	stat := WorkerStat{
		WorkerID:             bundle.ID,
		LeftRows:             int64(len(bundle.Left)),
		RightRows:            int64(len(bundle.Right)),
		InputBytes:           wc.NetworkBytes,
		EstimatedMemoryBytes: wc.MemoryBytes,
	}

	// Build the right hash index. Every right bundle row is present exactly
	// as many times as the routing ledger delivered it; broadcast copies are
	// deliberate and verified by the conformance tests.
	index := make(map[K][]Row[K, R], len(bundle.Right))
	for _, right := range bundle.Right {
		index[right.Key] = append(index[right.Key], right)
	}

	matches := make([]Match[K, L, R], 0)
	for i, left := range bundle.Left {
		if i&1023 == 0 && ctx.Err() != nil {
			stat.Duration = time.Since(start)
			return workerOutcome[K, L, R]{stat: stat, err: ctx.Err()}
		}
		for _, right := range index[left.Key] {
			matches = append(matches, Match[K, L, R]{Left: left, Right: right})
		}
	}
	stat.Matches = int64(len(matches))
	stat.Duration = time.Since(start)
	return workerOutcome[K, L, R]{stat: stat, matches: matches}
}

func sortWorkerStats(stats []WorkerStat) {
	for i := 1; i < len(stats); i++ {
		for j := i; j > 0 && stats[j-1].WorkerID > stats[j].WorkerID; j-- {
			stats[j-1], stats[j] = stats[j], stats[j-1]
		}
	}
}

// ReferenceJoin is the ordinary single-machine equi-join oracle: build a hash
// index on the right table and probe every left row. NULL-placeholder keys are
// ordinary comparable keys to the package, matching the test workloads'
// convention that the placeholder bucket participates in the join.
func ReferenceJoin[K comparable, L, R any](
	left []Row[K, L],
	right []Row[K, R],
) []Match[K, L, R] {
	index := make(map[K][]Row[K, R], len(right))
	for _, row := range right {
		index[row.Key] = append(index[row.Key], row)
	}
	matches := make([]Match[K, L, R], 0)
	for _, leftRow := range left {
		for _, rightRow := range index[leftRow.Key] {
			matches = append(matches, Match[K, L, R]{Left: leftRow, Right: rightRow})
		}
	}
	sortMatchesByID(matches)
	return matches
}

// CountMatches returns the expected number of join pairs for two histograms:
// sum over keys of leftCount[key]*rightCount[key].
func CountMatches[K comparable, L, R any](left []Row[K, L], right []Row[K, R]) int64 {
	rightCounts := make(map[K]int64, len(right))
	for _, row := range right {
		rightCounts[row.Key]++
	}
	var total int64
	for _, row := range left {
		total += rightCounts[row.Key]
	}
	return total
}
