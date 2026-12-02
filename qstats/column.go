package qstats

// ColumnOption configures single-column statistics construction.
type ColumnOption func(*columnConfig)

type columnConfig struct {
	mcvSize      int
	histBuckets  int
	hllPrecision uint8
}

func defaultColumnConfig() columnConfig {
	return columnConfig{
		mcvSize:      DefaultMCVSize,
		histBuckets:  DefaultHistBuckets,
		hllPrecision: DefaultHLLPrecision,
	}
}

// WithMCVSize sets the maximum number of single-column MCV entries.
func WithMCVSize(n int) ColumnOption {
	return func(c *columnConfig) {
		if n > 0 {
			c.mcvSize = n
		}
	}
}

// WithHistBuckets sets the target equi-depth histogram bucket count.
func WithHistBuckets(n int) ColumnOption {
	return func(c *columnConfig) {
		if n > 0 {
			c.histBuckets = n
		}
	}
}

// WithHLLPrecision sets the HyperLogLog precision (4..18).
func WithHLLPrecision(p uint8) ColumnOption {
	return func(c *columnConfig) {
		if p >= 4 && p <= 18 {
			c.hllPrecision = p
		}
	}
}

// ColumnStats is the immutable statistics snapshot for one column.
//
// The row accounting partitions N exactly into:
//
//	N = NullCount + MCV.Mass + Histogram.Total
//
// where MCV covers exact high-frequency values and the histogram covers
// the remaining non-NULL values with equi-depth buckets.
type ColumnStats struct {
	Name         string
	N            int64
	NullCount    int64
	NullFraction float64
	MCV          *MCV
	Hist         *Histogram
	// NDV is the HyperLogLog estimate of distinct non-NULL values.
	NDV  uint64
	Kind ValueKind

	hll *HLL
}

// ColumnBuilder consumes a sample stream of scalar values and builds a
// ColumnStats snapshot. Values may be fed one at a time (e.g. from a scan
// iterator or channel) via Add.
type ColumnBuilder struct {
	name   string
	cfg    columnConfig
	counts map[string]int64
	reps   map[string]any
	hll    *HLL

	nullCount int64
	n         int64
}

// NewColumnBuilder creates a streaming builder for the named column.
func NewColumnBuilder(name string, opts ...ColumnOption) *ColumnBuilder {
	cfg := defaultColumnConfig()
	for _, opt := range opts {
		opt(&cfg)
	}
	hll, _ := NewHLL(cfg.hllPrecision)
	return &ColumnBuilder{
		name:   name,
		cfg:    cfg,
		counts: make(map[string]int64),
		reps:   make(map[string]any),
		hll:    hll,
	}
}

// Add ingests one sample value. nil is counted as NULL.
func (b *ColumnBuilder) Add(value any) {
	b.n++
	if value == nil {
		b.nullCount++
		return
	}
	key := canonKey(value)
	if _, ok := b.counts[key]; !ok {
		b.counts[key] = 0
		b.reps[key] = value
		b.hll.AddKey(key)
	}
	b.counts[key]++
}

// AddAll ingests a batch of values.
func (b *ColumnBuilder) AddAll(values []any) {
	for _, v := range values {
		b.Add(v)
	}
}

// Rows returns the number of values consumed.
func (b *ColumnBuilder) Rows() int64 { return b.n }

// Finish builds the immutable ColumnStats. The builder remains usable after
// Finish (calling Finish again rebuilds the same snapshot).
func (b *ColumnBuilder) Finish() *ColumnStats {
	mcv := buildMCV(b.counts, b.reps, b.cfg.mcvSize)
	keys, counts, kind := sortedNonMCVKeys(b.counts, b.reps, mcv)
	hist := buildHistogram(keys, counts, kind, b.cfg.histBuckets)
	if kind == KindUnknown {
		for _, rep := range b.reps {
			if k := KindOf(rep); k != KindUnknown {
				kind = k
				break
			}
		}
	}
	cs := &ColumnStats{
		Name:      b.name,
		N:         b.n,
		NullCount: b.nullCount,
		MCV:       mcv,
		Hist:      hist,
		NDV:       b.hll.Count(),
		Kind:      kind,
		hll:       b.hll,
	}
	if b.n > 0 {
		cs.NullFraction = float64(b.nullCount) / float64(b.n)
	}
	return cs
}

// BuildColumn is a convenience helper that builds column stats from an
// in-memory sample slice.
func BuildColumn(name string, values []any, opts ...ColumnOption) *ColumnStats {
	b := NewColumnBuilder(name, opts...)
	b.AddAll(values)
	return b.Finish()
}

// Validate checks the internal accounting invariants and returns an error
// describing the first violation. It is intended for tests and diagnostics.
func (cs *ColumnStats) Validate() error {
	if cs == nil {
		return ErrNilStats
	}
	var mcvMass, histTotal int64
	if cs.MCV != nil {
		mcvMass = cs.MCV.Mass
	}
	if cs.Hist != nil {
		histTotal = cs.Hist.Total
	}
	if got := cs.NullCount + mcvMass + histTotal; got != cs.N {
		return &InvariantError{
			Column: cs.Name,
			Reason: "row partition mismatch",
			Detail: "null=" + itoa(cs.NullCount) + " mcv=" + itoa(mcvMass) +
				" hist=" + itoa(histTotal) + " want N=" + itoa(cs.N),
		}
	}
	if cs.NullFraction < 0 || cs.NullFraction > 1 {
		return &InvariantError{Column: cs.Name, Reason: "null fraction out of [0,1]"}
	}
	for i, b := range cs.Hist.Buckets {
		if b.Count <= 0 || b.NDV <= 0 {
			return &InvariantError{Column: cs.Name, Reason: "empty histogram bucket", Detail: itoa(int64(i))}
		}
		if b.LoCount <= 0 || b.HiCount <= 0 || b.LoCount > b.Count || b.HiCount > b.Count {
			return &InvariantError{Column: cs.Name, Reason: "bad bucket edge counts", Detail: itoa(int64(i))}
		}
	}
	return nil
}

func itoa(v int64) string {
	return formatInt(v)
}
