package tsdb

import (
	"reflect"
	"testing"
)

func TestTombstonesNormalize(t *testing.T) {
	cases := []struct {
		name string
		in   Tombstones
		want Tombstones
	}{
		{"nil", nil, nil},
		{"single", Tombstones{{1, 5}}, Tombstones{{1, 5}}},
		{
			"overlapping",
			Tombstones{{10, 20}, {15, 25}, {30, 40}, {38, 50}},
			Tombstones{{10, 25}, {30, 50}},
		},
		{
			"touching closed intervals merge",
			Tombstones{{1, 5}, {5, 9}},
			Tombstones{{1, 9}},
		},
		{
			"unsorted and nested",
			Tombstones{{40, 50}, {1, 100}, {10, 20}},
			Tombstones{{1, 100}},
		},
		{
			"disjoint stays separate",
			Tombstones{{1, 5}, {7, 9}},
			Tombstones{{1, 5}, {7, 9}},
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := tc.in.Normalize(); !reflect.DeepEqual(got, tc.want) {
				t.Fatalf("Normalize(%v) = %v, want %v", tc.in, got, tc.want)
			}
		})
	}
}

func TestTombstonesCovers(t *testing.T) {
	ts := Tombstones{{10, 20}, {30, 40}, {35, 50}}.Normalize()
	covered := []int64{10, 15, 20, 30, 42, 50}
	uncovered := []int64{9, 21, 29, 51, -100, 1000}
	for _, ts_ := range covered {
		if !ts.Covers(ts_) {
			t.Fatalf("Covers(%d) = false, want true", ts_)
		}
	}
	for _, ts_ := range uncovered {
		if ts.Covers(ts_) {
			t.Fatalf("Covers(%d) = true, want false", ts_)
		}
	}
	// Add composes and normalizes.
	ts2 := Tombstones(nil).Add(5, 8).Add(1, 3).Add(7, 12)
	if want := (Tombstones{{1, 3}, {5, 12}}); !reflect.DeepEqual(ts2, want) {
		t.Fatalf("Add chain = %v, want %v", ts2, want)
	}
}
