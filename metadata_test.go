package bookkeeper

import (
	"reflect"
	"testing"
)

func TestConfigAndStripedRouting(t *testing.T) {
	cfg := testConfig(t)
	if cfg.FenceCoverage() != cfg.E-cfg.Qw+1 {
		t.Fatalf("FenceCoverage = %d", cfg.FenceCoverage())
	}
	if cfg.FenceCoverage() != 2 {
		t.Fatalf("E=4 Qw=3 must need 2 fenced bookies, got %d", cfg.FenceCoverage())
	}
	if _, err := NewConfig(3, 4, 2); err == nil {
		t.Fatal("expected invalid E < Qw to be rejected")
	}
	if _, err := NewConfig(4, 2, 3); err == nil {
		t.Fatal("expected invalid Qw < Qa to be rejected")
	}

	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	meta := w.Metadata()
	ensemble := meta.Fragments[0].Ensemble
	want := map[EntryID][]BookieID{
		0: {"b0", "b1", "b2"},
		1: {"b1", "b2", "b3"},
		2: {"b2", "b3", "b0"},
		3: {"b3", "b0", "b1"},
		4: {"b0", "b1", "b2"},
	}
	for id, expected := range want {
		if got := RouteEntry(ensemble, id, cfg.Qw); !reflect.DeepEqual(got, expected) {
			t.Fatalf("route(%d) = %v, want %v", id, got, expected)
		}
		got, ok := meta.WriteSetFor(id)
		if !ok || !reflect.DeepEqual(got, expected) {
			t.Fatalf("WriteSetFor(%d) = %v,%v, want %v", id, got, ok, expected)
		}
	}
}

func TestChangeEnsembleRefusesToRewriteHistory(t *testing.T) {
	meta := LedgerMetadata{
		LedgerID: 1,
		Config:   testConfig(t),
		Fragments: []Fragment{{
			Index:        0,
			FirstEntryID: 0,
			LastEntryID:  -1,
			Ensemble:     []BookieID{"b0", "b1", "b2", "b3"},
		}},
		LastEntryID: -1,
	}
	if err := meta.ChangeEnsemble(4, []BookieID{"b0", "b4", "b2", "b3"}); err != nil {
		t.Fatalf("first change: %v", err)
	}
	if err := meta.ChangeEnsemble(2, []BookieID{"b0", "b4", "b5", "b3"}); err == nil {
		t.Fatal("expected change before the current fragment start to fail")
	}
	if err := meta.ChangeEnsemble(7, []BookieID{"b0", "b4", "b5", "b3"}); err != nil {
		t.Fatalf("second change: %v", err)
	}
	if got := len(meta.Fragments); got != 3 {
		t.Fatalf("fragments = %d, want 3", got)
	}
	if meta.Fragments[0].LastEntryID != 3 {
		t.Fatalf("fragment 0 sealed at %d, want 3", meta.Fragments[0].LastEntryID)
	}
	if meta.Fragments[1].FirstEntryID != 4 || meta.Fragments[1].LastEntryID != 6 {
		t.Fatalf("fragment 1 range = [%d,%d], want [4,6]",
			meta.Fragments[1].FirstEntryID, meta.Fragments[1].LastEntryID)
	}
	if f, ok := meta.FragmentFor(1); !ok || f.Index != 0 {
		t.Fatalf("entry 1 maps to %+v, %v", f, ok)
	}
	if f, ok := meta.FragmentFor(4); !ok || f.Index != 1 {
		t.Fatalf("entry 4 maps to %+v, %v", f, ok)
	}
	if f, ok := meta.FragmentFor(8); !ok || f.Index != 2 {
		t.Fatalf("entry 8 maps to %+v, %v", f, ok)
	}
}
