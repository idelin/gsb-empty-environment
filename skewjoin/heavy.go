package skewjoin

import (
	"math/rand"
	"sort"
)

// DefaultHeavyThreshold is the share threshold above which a key is classified
// as skew/heavy. The spec calls out keys occupying more than 30% of rows.
const DefaultHeavyThreshold = 0.30

// Histogram is an exact per-key row count histogram.
type Histogram[K comparable] struct {
	Counts map[K]int64
	Total  int64
}

// BuildHistogram counts every row key exactly.
func BuildHistogram[K comparable, V any](rows []Row[K, V]) Histogram[K] {
	h := Histogram[K]{Counts: make(map[K]int64)}
	for _, row := range rows {
		h.Counts[row.Key]++
		h.Total++
	}
	return h
}

// HeavyKey is a detected skewed key with its exact statistics.
type HeavyKey[K comparable] struct {
	Key   K
	Count int64
	Share float64
}

// DetectHeavyKeys returns keys whose share is strictly greater than threshold,
// ordered by descending count and then deterministic key text.
func DetectHeavyKeys[K comparable](h Histogram[K], threshold float64) []HeavyKey[K] {
	if threshold <= 0 {
		threshold = DefaultHeavyThreshold
	}
	var heavy []HeavyKey[K]
	if h.Total == 0 {
		return heavy
	}
	for key, count := range h.Counts {
		share := float64(count) / float64(h.Total)
		if share > threshold {
			heavy = append(heavy, HeavyKey[K]{Key: key, Count: count, Share: share})
		}
	}
	sortHeavyKeys(heavy)
	return heavy
}

func sortHeavyKeys[K comparable](heavy []HeavyKey[K]) {
	sort.Slice(heavy, func(i, j int) bool {
		if heavy[i].Count != heavy[j].Count {
			return heavy[i].Count > heavy[j].Count
		}
		return KeyString(heavy[i].Key) < KeyString(heavy[j].Key)
	})
}

// SampleOptions configures the two-phase sampling histogram detector.
type SampleOptions struct {
	// Ratio is the phase-1 Bernoulli sampling ratio in (0,1]. Default 0.1.
	Ratio float64
	// Seed makes sampling deterministic. Default 20261204.
	Seed int64
	// CandidateCutoff is the phase-1 estimated share that admits a key into
	// phase 2. Zero defaults to threshold*0.6, leaving noise margin.
	CandidateCutoff float64
}

// TwoPhaseResult records the full two-phase detection trace.
type TwoPhaseResult[K comparable] struct {
	Heavy         []HeavyKey[K]
	Phase1        Histogram[K]
	Phase1Sampled int64
	Candidates    []K
	Phase2Counts  map[K]int64
	Phase2Scanned int64
	Threshold     float64
	SampleRatio   float64
	Seed          int64
}

// DetectHeavyKeysTwoPhase implements a two-phase sampling histogram:
//
// Phase 1 draws a deterministic uniform Bernoulli sample and builds a cheap
// approximate histogram. Keys whose sampled share clears the candidate cutoff
// (plus the largest keys when the sample is tiny) become candidates.
//
// Phase 2 performs one targeted scan of the full input and counts only the
// candidate keys exactly. Heavy keys are then selected with the strict
// threshold. The result is therefore exact for the returned HeavyKeys even
// though phase 1 was approximate; sampling only decides which keys are
// recount-ed.
func DetectHeavyKeysTwoPhase[K comparable, V any](
	rows []Row[K, V],
	threshold float64,
	opts SampleOptions,
) TwoPhaseResult[K] {
	if threshold <= 0 {
		threshold = DefaultHeavyThreshold
	}
	if opts.Ratio <= 0 || opts.Ratio > 1 {
		opts.Ratio = 0.1
	}
	if opts.Seed == 0 {
		opts.Seed = 20261204
	}
	cutoff := opts.CandidateCutoff
	if cutoff <= 0 {
		cutoff = threshold * 0.6
	}

	result := TwoPhaseResult[K]{
		Phase1:       Histogram[K]{Counts: make(map[K]int64)},
		Phase2Counts: make(map[K]int64),
		Threshold:    threshold,
		SampleRatio:  opts.Ratio,
		Seed:         opts.Seed,
	}

	rng := rand.New(rand.NewSource(opts.Seed))
	for _, row := range rows {
		if opts.Ratio >= 1 || rng.Float64() < opts.Ratio {
			result.Phase1.Counts[row.Key]++
			result.Phase1.Total++
			result.Phase1Sampled++
		}
	}

	// Candidate selection from the approximate histogram.
	candidateSet := make(map[K]struct{})
	if result.Phase1.Total > 0 {
		for key, count := range result.Phase1.Counts {
			share := float64(count) / float64(result.Phase1.Total)
			if share >= cutoff {
				candidateSet[key] = struct{}{}
			}
		}
	}
	// Guarantee every distinct key is a candidate when the sample collapsed
	// (very small inputs), and always keep the top-8 sampled keys as a
	// noise-robust safety net.
	if len(rows) > 0 && result.Phase1.Total == 0 {
		for _, row := range rows {
			candidateSet[row.Key] = struct{}{}
		}
	} else {
		top := topKeys(result.Phase1, 8)
		for _, key := range top {
			candidateSet[key] = struct{}{}
		}
	}

	for key := range candidateSet {
		result.Candidates = append(result.Candidates, key)
		result.Phase2Counts[key] = 0
	}
	sortKeys(result.Candidates)

	// Phase 2: exact targeted recount over the full dataset.
	for _, row := range rows {
		if _, ok := candidateSet[row.Key]; ok {
			result.Phase2Counts[row.Key]++
			result.Phase2Scanned++
		}
	}

	total := int64(len(rows))
	var heavy []HeavyKey[K]
	for key, count := range result.Phase2Counts {
		if total == 0 {
			continue
		}
		share := float64(count) / float64(total)
		if share > threshold {
			heavy = append(heavy, HeavyKey[K]{Key: key, Count: count, Share: share})
		}
	}
	sortHeavyKeys(heavy)
	result.Heavy = heavy
	return result
}

func topKeys[K comparable](h Histogram[K], limit int) []K {
	type kv struct {
		key   K
		count int64
	}
	all := make([]kv, 0, len(h.Counts))
	for key, count := range h.Counts {
		all = append(all, kv{key: key, count: count})
	}
	sort.Slice(all, func(i, j int) bool {
		if all[i].count != all[j].count {
			return all[i].count > all[j].count
		}
		return KeyString(all[i].key) < KeyString(all[j].key)
	})
	if len(all) > limit {
		all = all[:limit]
	}
	out := make([]K, len(all))
	for i, item := range all {
		out[i] = item.key
	}
	return out
}

func sortKeys[K comparable](keys []K) {
	sort.Slice(keys, func(i, j int) bool {
		return KeyString(keys[i]) < KeyString(keys[j])
	})
}

// PartitionStat is the runtime partition statistics for one hash partition:
// total rows and per-key counts inside the partition.
type PartitionStat[K comparable] struct {
	Partition int
	Rows      int64
	Keys      map[K]int64
}

// BuildPartitionStats hash-partitions rows with the supplied hash and reports
// per-partition row totals plus per-key counts. This is the "runtime partition
// statistics" detection path.
func BuildPartitionStats[K comparable, V any](
	rows []Row[K, V],
	hash func(K) uint64,
	workers int,
) []PartitionStat[K] {
	if workers < 1 {
		workers = 1
	}
	if hash == nil {
		hash = DefaultHash[K]
	}
	stats := make([]PartitionStat[K], workers)
	for i := range stats {
		stats[i].Partition = i
		stats[i].Keys = make(map[K]int64)
	}
	for _, row := range rows {
		w := int(hash(row.Key) % uint64(workers))
		stats[w].Rows++
		stats[w].Keys[row.Key]++
	}
	return stats
}

// HeavyKeysFromPartitionStats aggregates per-key counts across partitions and
// applies the strict share threshold.
func HeavyKeysFromPartitionStats[K comparable](
	stats []PartitionStat[K],
	totalRows int64,
	threshold float64,
) []HeavyKey[K] {
	if threshold <= 0 {
		threshold = DefaultHeavyThreshold
	}
	if totalRows <= 0 {
		var sum int64
		for _, p := range stats {
			sum += p.Rows
		}
		totalRows = sum
	}
	if totalRows == 0 {
		return nil
	}
	counts := make(map[K]int64)
	for _, p := range stats {
		for key, count := range p.Keys {
			counts[key] += count
		}
	}
	h := Histogram[K]{Counts: counts, Total: totalRows}
	return DetectHeavyKeys(h, threshold)
}
