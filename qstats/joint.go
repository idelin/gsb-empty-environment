package qstats

import "sort"

// JointOption configures multi-column statistics construction.
type JointOption func(*jointConfig)

type jointConfig struct {
	mcvSize      int
	hllPrecision uint8
}

func defaultJointConfig() jointConfig {
	return jointConfig{mcvSize: DefaultJointMCVSize, hllPrecision: DefaultHLLPrecision}
}

// WithJointMCVSize sets the maximum number of joint value combinations.
func WithJointMCVSize(n int) JointOption {
	return func(c *jointConfig) {
		if n > 0 {
			c.mcvSize = n
		}
	}
}

// WithJointHLLPrecision sets the HyperLogLog precision for the joint tuple
// distinct-combination estimate.
func WithJointHLLPrecision(p uint8) JointOption {
	return func(c *jointConfig) {
		if p >= 4 && p <= 18 {
			c.hllPrecision = p
		}
	}
}

// JointMCVEntry is one frequent column combination with its exact count.
type JointMCVEntry struct {
	// Values are the component values aligned with MultiColumnStats.Columns.
	Values []any
	Count  int64
}

// JointMCV is the ordered list of most frequent joint combinations.
type JointMCV struct {
	Entries []JointMCVEntry
	Limit   int
	Mass    int64
}

// MultiColumnStats stores joint MCV, joint NDV and the directed functional
// dependency degree matrix for a fixed column tuple.
type MultiColumnStats struct {
	Columns []string
	// N is the number of tuples consumed.
	N   int64
	MCV *JointMCV
	// NDV is the HyperLogLog estimate of distinct joint combinations.
	NDV uint64
	// FD[i][j] is the row-weighted degree of functional dependency
	// Columns[i] -> Columns[j] in [0,1]. 1 means every value of column i
	// maps to exactly one value of column j (e.g. city -> province).
	FD [][]float64

	hll *HLL
}

// FDDegree returns the directed functional dependency degree from column
// `from` to column `to`.
func (j *MultiColumnStats) FDDegree(from, to string) (float64, bool) {
	i := indexOfColumn(j.Columns, from)
	k := indexOfColumn(j.Columns, to)
	if i < 0 || k < 0 || i == k || j.FD == nil {
		return 0, false
	}
	return j.FD[i][k], true
}

// DependencyDegree returns the strongest directed functional dependency in
// the tuple, in [0,1]. The joint correction uses this score as the amount
// of correlation evidence.
func (j *MultiColumnStats) DependencyDegree() float64 {
	if j == nil || j.FD == nil {
		return 0
	}
	best := 0.0
	for i := range j.FD {
		for k := range j.FD[i] {
			if i != k && j.FD[i][k] > best {
				best = j.FD[i][k]
			}
		}
	}
	return clamp01(best)
}

func indexOfColumn(cols []string, name string) int {
	for i, c := range cols {
		if c == name {
			return i
		}
	}
	return -1
}

// entryMatches reports whether a joint MCV combination satisfies all
// normalized per-column conditions. Nil components follow the condition's
// NULL policy.
func (j *MultiColumnStats) entryMatches(e JointMCVEntry, conds map[string]*Cond) bool {
	for i, col := range j.Columns {
		cond := conds[col]
		if cond == nil {
			continue
		}
		v := e.Values[i]
		if v == nil {
			if !cond.IncludeNull {
				return false
			}
			continue
		}
		if !cond.matchNonNil(v) {
			return false
		}
	}
	return true
}

// JointBuilder consumes a stream of aligned tuples and builds
// MultiColumnStats.
type JointBuilder struct {
	columns []string
	cfg     jointConfig
	counts  map[string]int64
	reps    map[string][]any
	hll     *HLL
	n       int64
}

// NewJointBuilder creates a builder for the given ordered column tuple.
func NewJointBuilder(columns []string, opts ...JointOption) *JointBuilder {
	cfg := defaultJointConfig()
	for _, opt := range opts {
		opt(&cfg)
	}
	hll, _ := NewHLL(cfg.hllPrecision)
	cols := append([]string(nil), columns...)
	return &JointBuilder{
		columns: cols,
		cfg:     cfg,
		counts:  make(map[string]int64),
		reps:    make(map[string][]any),
		hll:     hll,
	}
}

// Add ingests one tuple. The slice length must match the declared columns.
func (b *JointBuilder) Add(values []any) error {
	if len(values) != len(b.columns) {
		return ErrColumnCountMismatch
	}
	b.n++
	key := compositeKey(values)
	if _, ok := b.counts[key]; !ok {
		b.counts[key] = 0
		b.reps[key] = append([]any(nil), values...)
		b.hll.AddKey(key)
	}
	b.counts[key]++
	return nil
}

// Rows returns the number of tuples consumed.
func (b *JointBuilder) Rows() int64 { return b.n }

// Finish computes joint MCV and the pairwise directed FD matrix.
func (b *JointBuilder) Finish() *MultiColumnStats {
	k := len(b.columns)
	j := &MultiColumnStats{
		Columns: append([]string(nil), b.columns...),
		N:       b.n,
		FD:      make([][]float64, k),
		hll:     b.hll,
		NDV:     b.hll.Count(),
	}
	for i := range j.FD {
		j.FD[i] = make([]float64, k)
	}

	// Joint MCV: top combinations by exact count.
	type rawCombo struct {
		key    string
		values []any
		count  int64
	}
	raw := make([]rawCombo, 0, len(b.counts))
	for key, count := range b.counts {
		raw = append(raw, rawCombo{key: key, values: b.reps[key], count: count})
	}
	sort.Slice(raw, func(i, k int) bool {
		if raw[i].count != raw[k].count {
			return raw[i].count > raw[k].count
		}
		return raw[i].key < raw[k].key
	})
	limit := b.cfg.mcvSize
	if limit > len(raw) {
		limit = len(raw)
	}
	j.MCV = &JointMCV{Limit: b.cfg.mcvSize}
	for i := 0; i < limit; i++ {
		j.MCV.Entries = append(j.MCV.Entries, JointMCVEntry{
			Values: append([]any(nil), raw[i].values...),
			Count:  raw[i].count,
		})
		j.MCV.Mass += raw[i].count
	}

	// FD(i -> j): group rows by the value of column i and measure the row
	// weight of the dominant j value inside each group. A perfect functional
	// dependency yields degree 1.
	if b.n > 0 && k > 1 {
		type fdGroup struct {
			total   int64
			bCounts map[string]int64
		}
		groups := make([][]map[string]*fdGroup, k)
		for i := 0; i < k; i++ {
			groups[i] = make([]map[string]*fdGroup, k)
			for cj := 0; cj < k; cj++ {
				if i != cj {
					groups[i][cj] = make(map[string]*fdGroup)
				}
			}
		}
		for _, combo := range raw {
			vals := combo.values
			c := combo.count
			for i := 0; i < k; i++ {
				aKey := canonKey(vals[i])
				for cj := 0; cj < k; cj++ {
					if i == cj {
						continue
					}
					bKey := canonKey(vals[cj])
					g := groups[i][cj][aKey]
					if g == nil {
						g = &fdGroup{bCounts: make(map[string]int64)}
						groups[i][cj][aKey] = g
					}
					g.total += c
					g.bCounts[bKey] += c
				}
			}
		}
		for i := 0; i < k; i++ {
			for cj := 0; cj < k; cj++ {
				if i == cj {
					continue
				}
				var consistent int64
				for _, g := range groups[i][cj] {
					var dominant int64
					for _, bc := range g.bCounts {
						if bc > dominant {
							dominant = bc
						}
					}
					consistent += dominant
				}
				j.FD[i][cj] = clamp01(float64(consistent) / float64(b.n))
			}
		}
	}
	return j
}

// BuildJointStats is a convenience helper for an in-memory tuple stream.
// Each row is a component slice aligned with columns.
func BuildJointStats(columns []string, rows [][]any, opts ...JointOption) (*MultiColumnStats, error) {
	b := NewJointBuilder(columns, opts...)
	for _, row := range rows {
		if err := b.Add(row); err != nil {
			return nil, err
		}
	}
	return b.Finish(), nil
}
