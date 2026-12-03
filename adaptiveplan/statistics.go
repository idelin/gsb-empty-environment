package adaptiveplan

import (
	"fmt"
	"strings"
	"sync"
)

const histogramKeySeparator = "\x00"

// ColumnEstimate is the per-parameter histogram result.
type ColumnEstimate struct {
	ParameterName    string
	Table            string
	Column           string
	Range            SelectivityRange
	TotalRows        int64
	HistogramPresent bool
	SkewRatio        float64
}

// Statistics is a concurrency-safe registry of table row counts and histograms.
type Statistics struct {
	mu         sync.RWMutex
	generation uint64
	tableRows  map[string]int64
	histograms map[string]*ColumnHistogram
}

// NewStatistics creates an empty statistics registry.
func NewStatistics() *Statistics {
	return &Statistics{
		tableRows:  make(map[string]int64),
		histograms: make(map[string]*ColumnHistogram),
	}
}

// SetTableRows records the current row count for a table.
func (s *Statistics) SetTableRows(table string, rows int64) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.tableRows[table] = rows
}

// AddHistogram adds or replaces one column histogram.
func (s *Statistics) AddHistogram(histogram *ColumnHistogram) {
	if histogram == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if histogram.TotalRows > 0 {
		s.tableRows[histogram.Table] = histogram.TotalRows
	}
	s.histograms[histogramKey(histogram.Table, histogram.Column)] = histogram
}

// UpdateTableStats replaces all histograms for a table and bumps the statistics
// generation. Call Cache.InvalidateTable after publishing the replacement to
// atomically evict cached plans derived from the old statistics.
func (s *Statistics) UpdateTableStats(table string, rows int64, histograms ...*ColumnHistogram) uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.generation++
	if rows > 0 {
		s.tableRows[table] = rows
	}

	prefix := table + histogramKeySeparator
	for key := range s.histograms {
		if strings.HasPrefix(key, prefix) {
			delete(s.histograms, key)
		}
	}

	for _, histogram := range histograms {
		if histogram == nil {
			continue
		}
		if histogram.Table == "" {
			histogram.Table = table
		}
		if histogram.TotalRows > 0 {
			s.tableRows[histogram.Table] = histogram.TotalRows
		}
		s.histograms[histogramKey(histogram.Table, histogram.Column)] = histogram
	}
	return s.generation
}

// Generation returns the monotonically increasing statistics generation.
func (s *Statistics) Generation() uint64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.generation
}

// TableRows returns the known row count, or zero.
func (s *Statistics) TableRows(table string) int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.tableRows[table]
}

// Histogram returns a registered histogram.
func (s *Statistics) Histogram(table, column string) (*ColumnHistogram, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	h, ok := s.histograms[histogramKey(table, column)]
	return h, ok
}

// Selectivity estimates the combined AND selectivity interval for a statement.
func (s *Statistics) Selectivity(statement Statement, bindings Bindings) (SelectivityRange, []ColumnEstimate, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	combined := SelectivityRange{Point: 1, Low: 1, High: 1}
	estimates := make([]ColumnEstimate, 0, len(statement.Parameters))

	for _, parameter := range statement.Parameters {
		value, ok := bindings[parameter.Name]
		if !ok {
			return SelectivityRange{}, nil, fmt.Errorf("adaptiveplan: missing binding for parameter %q", parameter.Name)
		}

		estimate := ColumnEstimate{
			ParameterName: parameter.Name,
			Table:         parameter.Table,
			Column:        parameter.Column,
		}
		if histogram, exists := s.histograms[histogramKey(parameter.Table, parameter.Column)]; exists && histogram != nil {
			estimate.Range = histogram.Estimate(value)
			estimate.HistogramPresent = true
			estimate.TotalRows = histogram.TotalRows
			estimate.SkewRatio = HistogramSkewRatio(histogram)
		} else {
			estimate.Range = SelectivityRange{Point: 0.1, Low: 0, High: 1}
		}

		estimates = append(estimates, estimate)
		combined = MultiplySelectivity(combined, estimate.Range)
	}

	return combined, estimates, nil
}

func histogramKey(table, column string) string {
	return table + histogramKeySeparator + column
}
