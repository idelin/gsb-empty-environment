package tsdb

import (
	"errors"
	"testing"
)

var oooLabels = NewLabels(map[string]string{"__name__": "cpu", "host": "a"})

func TestOOOHeadWindow(t *testing.T) {
	h := NewOOOHead(100)
	if _, ok := h.MinValidTime(); ok {
		t.Fatal("MinValidTime set before any observation")
	}
	// First sample establishes the maximum timestamp.
	if err := h.Insert(oooLabels, 1000, 1); err != nil {
		t.Fatalf("Insert: %v", err)
	}
	if mv, ok := h.MinValidTime(); !ok || mv != 900 {
		t.Fatalf("MinValidTime = %d, %v; want 900, true", mv, ok)
	}
	// Exactly at the window boundary: accepted.
	if err := h.Insert(oooLabels, 900, 2); err != nil {
		t.Fatalf("Insert at boundary: %v", err)
	}
	// Below the window: rejected.
	if err := h.Insert(oooLabels, 899, 3); !errors.Is(err, ErrOutOfOrder) {
		t.Fatalf("Insert below window: err = %v, want ErrOutOfOrder", err)
	}
	// The in-order head advancing pushes the window boundary up.
	h.Observe(2000)
	if mv, _ := h.MinValidTime(); mv != 1900 {
		t.Fatalf("MinValidTime = %d, want 1900", mv)
	}
	if err := h.Insert(oooLabels, 1899, 4); !errors.Is(err, ErrOutOfOrder) {
		t.Fatalf("Insert below advanced window: err = %v, want ErrOutOfOrder", err)
	}
	if err := h.Insert(oooLabels, 1900, 4); err != nil {
		t.Fatalf("Insert at advanced boundary: %v", err)
	}
	// A sample beyond maxTime (e.g. forwarded by mistake) advances the
	// window itself.
	if err := h.Insert(oooLabels, 3000, 5); err != nil {
		t.Fatalf("Insert beyond maxTime: %v", err)
	}
	if mt, _ := h.MaxTime(); mt != 3000 {
		t.Fatalf("MaxTime = %d, want 3000", mt)
	}
	// The window boundary moved up with maxTime: 2000 < 3000-100.
	if err := h.Insert(oooLabels, 2000, 6); !errors.Is(err, ErrOutOfOrder) {
		t.Fatalf("Insert at 2000 after maxTime advance: err = %v, want ErrOutOfOrder", err)
	}
	if err := h.Insert(oooLabels, 2900, 6); err != nil {
		t.Fatalf("Insert at new boundary 2900: %v", err)
	}
}

func TestOOOHeadDedupLastWriteWins(t *testing.T) {
	h := NewOOOHead(1000)
	inserts := []Sample{
		{T: 100, V: 1},
		{T: 50, V: 2},
		{T: 75, V: 3},
		{T: 100, V: 4}, // overwrite
		{T: 50, V: 5},  // overwrite
	}
	for _, s := range inserts {
		if err := h.Insert(oooLabels, s.T, s.V); err != nil {
			t.Fatalf("Insert(%d): %v", s.T, err)
		}
	}
	got := h.Samples(oooLabels.Hash())
	want := []Sample{
		{T: 50, V: 5},
		{T: 75, V: 3},
		{T: 100, V: 4},
	}
	assertSamplesEqual(t, want, got)
}

func TestOOOHeadFlush(t *testing.T) {
	h := NewOOOHead(10000)
	l2 := NewLabels(map[string]string{"__name__": "mem", "host": "a"})
	for _, s := range []Sample{{T: 30, V: 3}, {T: 10, V: 1}, {T: 20, V: 2}} {
		if err := h.Insert(oooLabels, s.T, s.V); err != nil {
			t.Fatal(err)
		}
	}
	if err := h.Insert(l2, 15, 9); err != nil {
		t.Fatal(err)
	}
	b := h.Flush()
	if b == nil {
		t.Fatal("Flush returned nil")
	}
	if !b.OOO {
		t.Fatal("flushed block not marked OOO")
	}
	if b.MinT != 10 || b.MaxT != 31 {
		t.Fatalf("block range = [%d, %d), want [10, 31)", b.MinT, b.MaxT)
	}
	got, err := Collect(b.Series(oooLabels.Hash()).Chunk.Iterator())
	if err != nil {
		t.Fatal(err)
	}
	assertSamplesEqual(t, []Sample{
		{T: 10, V: 1}, {T: 20, V: 2}, {T: 30, V: 3},
	}, got)
	if len(b.Index().Match(Label{Name: "host", Value: "a"})) != 2 {
		t.Fatal("flushed block index missing series")
	}
	// Buffer is reset after flushing.
	if b2 := h.Flush(); b2 != nil {
		t.Fatal("Flush after Flush returned non-nil")
	}
}
