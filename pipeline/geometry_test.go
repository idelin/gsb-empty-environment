package pipeline

import "testing"

// TestGeometries sweeps aligned and non-aligned grids, all of which must
// simulate to completion without deadlock.
func TestGeometries(t *testing.T) {
	cfgs := []Config{
		{P: 4, V: 2, M: 8},
		{P: 4, V: 3, M: 12},
		{P: 4, V: 2, M: 12},
		{P: 4, V: 2, M: 16},
		{P: 4, V: 2, M: 9},
		{P: 4, V: 2, M: 10},
		{P: 4, V: 3, M: 13},
		{P: 3, V: 2, M: 7},
		{P: 2, V: 2, M: 5},
		{P: 2, V: 4, M: 6},
		{P: 8, V: 2, M: 16},
		{P: 1, V: 1, M: 1},
		{P: 5, V: 3, M: 11},
	}
	for _, cfg := range cfgs {
		s, err := Generate(cfg)
		if err != nil {
			t.Fatalf("P=%d V=%d M=%d: Generate: %v", cfg.P, cfg.V, cfg.M, err)
		}
		if err := VerifyCausalOrder(s); err != nil {
			t.Errorf("P=%d V=%d M=%d: VerifyCausalOrder: %v", cfg.P, cfg.V, cfg.M, err)
			continue
		}
		sim, err := Simulate(s)
		if err != nil {
			t.Errorf("P=%d V=%d M=%d: Simulate: %v", cfg.P, cfg.V, cfg.M, err)
			continue
		}
		for r := 0; r < cfg.P; r++ {
			if sim.FwdCount[r] != cfg.M*cfg.V || sim.BwdCount[r] != cfg.M*cfg.V {
				t.Errorf("P=%d V=%d M=%d rank %d: fwd=%d bwd=%d, want %d",
					cfg.P, cfg.V, cfg.M, r, sim.FwdCount[r], sim.BwdCount[r], cfg.M*cfg.V)
			}
		}
	}
}
