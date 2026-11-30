package lsm

import (
	"bytes"
	"fmt"
	"sort"
)

// Table is a collection of point records and range tombstones belonging to
// one SSTable (or memtable). Visibility is resolved purely by sequence
// numbers, so tables need not be ordered for Get/Scan to be correct.
type Table struct {
	Points     []PointRecord
	Tombstones []RangeTombstone
}

// DBState is a full database view used for verification: the set of tables
// (across all levels) that are live at one point in time.
type DBState struct {
	Tables []Table
}

// resolve returns the winning record kind and value for key at readSeq.
// The winner is the visible record (point version or covering range
// tombstone) with the largest seq <= readSeq; range tombstones win ties.
func (s *DBState) resolve(readSeq uint64, key string) (Kind, []byte, bool) {
	var bestSeq uint64
	var bestKind Kind
	var bestVal []byte
	found := false
	for _, t := range s.Tables {
		for _, p := range t.Points {
			if p.Key != key || p.Seq > readSeq {
				continue
			}
			if !found || p.Seq > bestSeq {
				found, bestSeq, bestKind, bestVal = true, p.Seq, p.Kind, p.Value
			}
		}
		for _, rt := range t.Tombstones {
			if rt.Start > key || key >= rt.End || rt.Seq > readSeq {
				continue
			}
			if !found || rt.Seq >= bestSeq {
				found, bestSeq, bestKind, bestVal = true, rt.Seq, KindDelete, nil
			}
		}
	}
	return bestKind, bestVal, found
}

// Get returns the value of key visible at readSeq.
func (s *DBState) Get(readSeq uint64, key string) ([]byte, bool) {
	kind, val, found := s.resolve(readSeq, key)
	if !found || kind == KindDelete {
		return nil, false
	}
	return val, true
}

// KeyValue is one visible key-value pair of a scan.
type KeyValue struct {
	Key   string
	Value []byte
}

// Scan returns all key-value pairs visible at readSeq in [start, end),
// ordered by key. An empty start and end scans the whole key space.
func (s *DBState) Scan(readSeq uint64, start, end string) []KeyValue {
	keySet := map[string]struct{}{}
	for _, t := range s.Tables {
		for _, p := range t.Points {
			if (start == "" || p.Key >= start) && (end == "" || p.Key < end) {
				keySet[p.Key] = struct{}{}
			}
		}
	}
	keys := make([]string, 0, len(keySet))
	for k := range keySet {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var out []KeyValue
	for _, k := range keys {
		if val, ok := s.Get(readSeq, k); ok {
			out = append(out, KeyValue{Key: k, Value: val})
		}
	}
	return out
}

// VerifyEquivalence checks that two database states expose exactly the same
// visible key-value sets at every given read sequence number (typically all
// active snapshots plus the latest sequence number). It compares both full
// range scans and point lookups for every key present in either state, and
// returns a descriptive error on the first mismatch.
func VerifyEquivalence(before, after *DBState, readSeqs []uint64) error {
	for _, seq := range readSeqs {
		bs := before.Scan(seq, "", "")
		as := after.Scan(seq, "", "")
		if len(bs) != len(as) {
			return fmt.Errorf("lsm: scan at seq %d: %d visible keys before vs %d after (before=%v after=%v)",
				seq, len(bs), len(as), bs, as)
		}
		for i := range bs {
			if bs[i].Key != as[i].Key || !bytes.Equal(bs[i].Value, as[i].Value) {
				return fmt.Errorf("lsm: scan at seq %d: entry %d differs: before=%v after=%v",
					seq, i, bs[i], as[i])
			}
		}
		keySet := map[string]struct{}{}
		for _, s := range []*DBState{before, after} {
			for _, t := range s.Tables {
				for _, p := range t.Points {
					keySet[p.Key] = struct{}{}
				}
			}
		}
		for k := range keySet {
			bv, bok := before.Get(seq, k)
			av, aok := after.Get(seq, k)
			if bok != aok || (bok && !bytes.Equal(bv, av)) {
				return fmt.Errorf("lsm: get(%q) at seq %d: before=(%q,%v) after=(%q,%v)",
					k, seq, bv, bok, av, aok)
			}
		}
	}
	return nil
}
