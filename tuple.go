package dynamicfilter

import (
	"fmt"
	"sort"
	"strings"
)

// TupleDomain is a conjunction of column domains. A missing column means that
// the column is unconstrained.
type TupleDomain map[string]Domain

// NewTupleDomain returns a defensive copy of domains.
func NewTupleDomain(domains map[string]Domain) TupleDomain {
	out := make(TupleDomain, len(domains))
	for column, domain := range domains {
		out[column] = domain
	}
	return out
}

// Clone returns a shallow copy. Domain values are immutable.
func (td TupleDomain) Clone() TupleDomain {
	if td == nil {
		return TupleDomain{}
	}
	return NewTupleDomain(td)
}

// With returns a copy with column constrained by domain.
func (td TupleDomain) With(column string, domain Domain) TupleDomain {
	out := td.Clone()
	out[column] = domain
	return out
}

// Get returns the domain for column.
func (td TupleDomain) Get(column string) (Domain, bool) {
	domain, ok := td[column]
	return domain, ok
}

// DomainOf is an alias for Get.
func (td TupleDomain) DomainOf(column string) (Domain, bool) { return td.Get(column) }

// Columns returns the constrained columns in deterministic order.
func (td TupleDomain) Columns() []string {
	out := make([]string, 0, len(td))
	for column := range td {
		out = append(out, column)
	}
	sort.Strings(out)
	return out
}

// IsNone reports whether the conjunction is unsatisfiable.
func (td TupleDomain) IsNone() bool {
	for _, domain := range td {
		if domain.IsNone() {
			return true
		}
	}
	return false
}

// IsAll reports whether the conjunction has no effective restriction.
func (td TupleDomain) IsAll() bool {
	for _, domain := range td {
		if !domain.IsAll() {
			return false
		}
	}
	return true
}

// WithoutNull removes the NULL allowance from every column.
func (td TupleDomain) WithoutNull() TupleDomain {
	out := make(TupleDomain, len(td))
	for column, domain := range td {
		out[column] = domain.WithoutNull()
	}
	return out
}

// Union merges two tuple domains. A column absent from one side is treated as
// unconstrained there, making the merged column unconstrained unless both sides
// constrain it. Build-fragment reports use the same columns, so this is exactly
// the required per-column union across build partitions.
func (td TupleDomain) Union(other TupleDomain) TupleDomain {
	out := td.Clone()
	for column, domain := range other {
		if existing, ok := td[column]; ok {
			out[column] = existing.Union(domain)
		} else {
			out[column] = All(domain.ValueType())
		}
	}
	for column, domain := range td {
		if _, ok := other[column]; !ok {
			out[column] = All(domain.ValueType())
		}
	}
	return out
}

// Intersect conjoins two tuple domains. A column absent from one side is
// unconstrained there, so the other side's restriction is retained.
func (td TupleDomain) Intersect(other TupleDomain) TupleDomain {
	out := make(TupleDomain, len(td)+len(other))
	for column, domain := range td {
		if rhs, ok := other[column]; ok {
			out[column] = domain.Intersect(rhs)
		} else {
			out[column] = domain
		}
	}
	for column, domain := range other {
		if _, ok := td[column]; !ok {
			out[column] = domain
		}
	}
	return out
}

// Intersection is an alias for Intersect.
func (td TupleDomain) Intersection(other TupleDomain) TupleDomain { return td.Intersect(other) }

// Compact applies distinct-value widening to each column and then enforces the
// total serialized byte budget across the tuple. If the budget is exceeded,
// every column safely falls back to ALL.
func (td TupleDomain) Compact(maxDistinctValues, maxSizeBytes int) TupleDomain {
	out := make(TupleDomain, len(td))
	for column, domain := range td {
		out[column] = domain.Compact(maxDistinctValues, 0)
	}
	if out.IsNone() {
		return out
	}
	if maxSizeBytes > 0 && out.SizeBytes() > maxSizeBytes {
		for column, domain := range out {
			out[column] = All(domain.ValueType())
		}
	}
	return out
}

// SizeBytes estimates the total serialized size of the tuple domain.
func (td TupleDomain) SizeBytes() int {
	size := 2
	for column, domain := range td {
		size += 4 + len(column) + domain.SizeBytes()
	}
	return size
}

// SerializedSize is an alias for SizeBytes.
func (td TupleDomain) SerializedSize() int { return td.SizeBytes() }

// String implements fmt.Stringer.
func (td TupleDomain) String() string {
	columns := td.Columns()
	parts := make([]string, 0, len(columns))
	for _, column := range columns {
		parts = append(parts, column+"="+td[column].String())
	}
	return "{" + strings.Join(parts, ", ") + "}"
}

// IntersectTupleDomains conjoins any number of tuple domains.
func IntersectTupleDomains(domains ...TupleDomain) TupleDomain {
	if len(domains) == 0 {
		return TupleDomain{}
	}
	out := domains[0].Clone()
	for _, domain := range domains[1:] {
		out = out.Intersect(domain)
	}
	return out
}

// UnionTupleDomains unions any number of tuple domains.
func UnionTupleDomains(domains ...TupleDomain) TupleDomain {
	if len(domains) == 0 {
		return TupleDomain{}
	}
	out := domains[0].Clone()
	for _, domain := range domains[1:] {
		out = out.Union(domain)
	}
	return out
}

// BuildOptions controls conversion of raw build rows into a TupleDomain.
type BuildOptions struct {
	// NullSafe selects IS NOT DISTINCT FROM semantics. When false, any build
	// row containing NULL in a join key is not a possible join match.
	NullSafe bool

	// MaxDistinctValues and MaxSizeBytes are the same safe compaction limits as
	// Domain.Compact and TupleDomain.Compact. Zero disables the limit.
	MaxDistinctValues int
	MaxSizeBytes      int
}

// BuildTupleDomain converts build-side join-key rows into a filter domain.
//
// Under ordinary equality semantics (NullSafe false), rows with any NULL key are
// omitted because NULL never equals NULL. Under IS NOT DISTINCT FROM semantics
// (NullSafe true), NULL is retained as an allowed value. An empty row set
// yields NONE for every key, which permits the probe scan to skip all splits.
func BuildTupleDomain(columns []string, rows [][]Value, opts BuildOptions) (TupleDomain, error) {
	if len(columns) == 0 {
		return nil, fmt.Errorf("dynamicfilter: build requires at least one column")
	}
	seenColumns := make(map[string]struct{}, len(columns))
	for _, column := range columns {
		if column == "" {
			return nil, fmt.Errorf("dynamicfilter: build column name is empty")
		}
		if _, ok := seenColumns[column]; ok {
			return nil, fmt.Errorf("dynamicfilter: duplicate build column %q", column)
		}
		seenColumns[column] = struct{}{}
	}

	values := make([][]Value, len(columns))
	nullSeen := make([]bool, len(columns))
	types := make([]ValueKind, len(columns))
	for rowIndex, row := range rows {
		if len(row) != len(columns) {
			return nil, fmt.Errorf("dynamicfilter: build row %d has %d values for %d columns", rowIndex, len(row), len(columns))
		}
		if !opts.NullSafe {
			hasNull := false
			for _, value := range row {
				if value.IsNull() {
					hasNull = true
					break
				}
			}
			if hasNull {
				continue
			}
		}
		for i, value := range row {
			if value.IsNull() {
				nullSeen[i] = true
				continue
			}
			if !value.validNonNull() {
				return nil, fmt.Errorf("dynamicfilter: build row %d column %q has invalid value", rowIndex, columns[i])
			}
			if types[i] == KindNull {
				types[i] = value.Kind
			} else if types[i] != value.Kind {
				return nil, fmt.Errorf("dynamicfilter: build column %q mixes %s and %s", columns[i], types[i], value.Kind)
			}
			values[i] = append(values[i], value)
		}
	}

	out := make(TupleDomain, len(columns))
	for i, column := range columns {
		domain, err := NewDiscreteSet(types[i], values[i]...)
		if err != nil {
			return nil, fmt.Errorf("dynamicfilter: build column %q: %w", column, err)
		}
		if nullSeen[i] {
			domain = domain.WithNull(true)
		}
		if domain.IsNone() {
			domain = None(types[i])
		}
		out[column] = domain
	}
	return out.Compact(opts.MaxDistinctValues, opts.MaxSizeBytes), nil
}

// ColumnStats describes the contents of one column in a split or row group.
// HasMin/HasMax distinguish a real NULL from an absent statistic. A caller that
// sets a non-NULL Min or Max may omit HasMin/HasMax; it is inferred.
type ColumnStats struct {
	Min    Value
	Max    Value
	HasMin bool
	HasMax bool

	NullCount    int64
	HasNullCount bool

	RowCount    int64
	HasRowCount bool
}

// NewColumnStats is a convenience constructor for fully known statistics.
func NewColumnStats(min, max Value, nullCount, rowCount int64) ColumnStats {
	return ColumnStats{
		Min:          min,
		Max:          max,
		HasMin:       !min.IsNull(),
		HasMax:       !max.IsNull(),
		NullCount:    nullCount,
		HasNullCount: true,
		RowCount:     rowCount,
		HasRowCount:  true,
	}
}

func (s ColumnStats) normalized() ColumnStats {
	if !s.HasMin && !s.Min.IsNull() {
		s.HasMin = true
	}
	if !s.HasMax && !s.Max.IsNull() {
		s.HasMax = true
	}
	if !s.HasNullCount && s.NullCount > 0 {
		s.HasNullCount = true
	}
	if !s.HasRowCount && s.RowCount > 0 {
		s.HasRowCount = true
	}
	return s
}

// SplitStats is the per-column metadata available to a table scan.
type SplitStats struct {
	Columns map[string]ColumnStats

	RowCount    int64
	HasRowCount bool
}

// SplitStatistics is an alias for SplitStats.
type SplitStatistics = SplitStats

func (s SplitStats) normalized() SplitStats {
	if s.Columns != nil {
		columns := make(map[string]ColumnStats, len(s.Columns))
		for column, stats := range s.Columns {
			columns[column] = stats.normalized()
		}
		s.Columns = columns
	}
	if !s.HasRowCount && s.RowCount > 0 {
		s.HasRowCount = true
	}
	return s
}

// PruneReason explains a pruning decision.
type PruneReason string

const (
	PruneReasonNone         PruneReason = ""
	PruneReasonEmptySplit   PruneReason = "empty_split"
	PruneReasonEmptyDomain  PruneReason = "empty_domain"
	PruneReasonEmptyBuild   PruneReason = "empty_build"
	PruneReasonStats        PruneReason = "stats_disjoint"
	PruneReasonPending      PruneReason = "filter_pending"
	PruneReasonNotFiltering PruneReason = "not_filtering"
)

// Decision is the result of attempting to prune a split.
type Decision struct {
	Prune  bool
	Reason PruneReason
	Column string
}

// ShouldPrune reports whether the split can be skipped.
func (d Decision) ShouldPrune() bool { return d.Prune }

// CanPrune reports whether the domain proves that no value described by stats
// can match. It is conservative: missing or incompatible statistics never cause
// pruning.
func (d Domain) CanPrune(stats ColumnStats) bool {
	stats = stats.normalized()
	if d.IsNone() {
		return true
	}
	if stats.HasRowCount && stats.RowCount == 0 {
		return true
	}
	if d.IsNullOnly() {
		hasNonNullMin := stats.HasMin && !stats.Min.IsNull() && stats.Min.validNonNull()
		hasNonNullMax := stats.HasMax && !stats.Max.IsNull() && stats.Max.validNonNull()
		if hasNonNullMin || hasNonNullMax {
			return true
		}
		if stats.HasNullCount && stats.NullCount == 0 {
			return true
		}
		return false
	}
	if stats.HasMin || stats.HasMax {
		if !d.mayContainInterval(stats) {
			return d.nullCannotMatch(stats)
		}
		return false
	}
	if stats.HasRowCount && stats.HasNullCount && stats.NullCount >= stats.RowCount {
		return !d.nullAllowed
	}
	return false
}

func (d Domain) nullCannotMatch(stats ColumnStats) bool {
	if !d.nullAllowed {
		return true
	}
	if stats.HasNullCount && stats.NullCount == 0 {
		return true
	}
	return false
}

func (d Domain) mayContainInterval(stats ColumnStats) bool {
	if d.kind == DomainAll {
		return true
	}
	if !d.HasNonNull() {
		return false
	}
	var low, high *Value
	if stats.HasMin {
		if stats.Min.IsNull() || !stats.Min.validNonNull() {
			return true
		}
		if d.typ != KindNull && stats.Min.Kind != d.typ {
			return true
		}
		value := stats.Min.normalized()
		low = &value
	}
	if stats.HasMax {
		if stats.Max.IsNull() || !stats.Max.validNonNull() {
			return true
		}
		if d.typ != KindNull && stats.Max.Kind != d.typ {
			return true
		}
		value := stats.Max.normalized()
		high = &value
	}
	if low != nil && high != nil && compareNonNull(*low, *high) > 0 {
		return true
	}
	switch d.kind {
	case DomainDiscrete:
		for _, value := range d.values {
			if valueInInterval(value, low, high) {
				return true
			}
		}
		return false
	case DomainRanges:
		for _, r := range d.ranges {
			if rangeIntersectsInterval(r, low, high) {
				return true
			}
		}
		return false
	default:
		return false
	}
}

func valueInInterval(value Value, low, high *Value) bool {
	if low != nil && compareNonNull(value, *low) < 0 {
		return false
	}
	if high != nil && compareNonNull(value, *high) > 0 {
		return false
	}
	return true
}

func rangeIntersectsInterval(r Range, low, high *Value) bool {
	if !r.Low.Unbounded && high != nil {
		cmp := compareNonNull(r.Low.Value, *high)
		if cmp > 0 || (cmp == 0 && !r.Low.Inclusive) {
			return false
		}
	}
	if !r.High.Unbounded && low != nil {
		cmp := compareNonNull(r.High.Value, *low)
		if cmp < 0 || (cmp == 0 && !r.High.Inclusive) {
			return false
		}
	}
	return true
}

// CanPruneSplit reports whether the tuple domain rules out the whole split.
func (td TupleDomain) CanPruneSplit(stats SplitStats) Decision {
	stats = stats.normalized()
	if stats.HasRowCount && stats.RowCount == 0 {
		return Decision{Prune: true, Reason: PruneReasonEmptySplit}
	}
	for _, column := range td.Columns() {
		domain := td[column]
		if domain.IsNone() {
			return Decision{Prune: true, Reason: PruneReasonEmptyDomain, Column: column}
		}
		columnStats, ok := stats.Columns[column]
		if !ok {
			continue
		}
		if domain.CanPrune(columnStats) {
			return Decision{Prune: true, Reason: PruneReasonStats, Column: column}
		}
	}
	return Decision{}
}

// PruneSplit is an alias for CanPruneSplit.
func (td TupleDomain) PruneSplit(stats SplitStats) Decision { return td.CanPruneSplit(stats) }
