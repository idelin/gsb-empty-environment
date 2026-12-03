package changebuffer

import (
	"fmt"
	"math/rand"
	"testing"
)

// TestWaterOverflowAdmissionBoundary drives the exact byte boundary where a
// buffered insert must be rejected by the IBUF_BITMAP estimate and degrade to
// a synchronous read/merge, then verifies equality with the reference and
// proves no operation is lost.
func TestWaterOverflowAdmissionBoundary(t *testing.T) {
	const pageSize = 256 // usable capacity = 192
	space := SpaceID(77)

	t.Run("pending cost crosses estimate", func(t *testing.T) {
		eng := newTestEngine(t, EngineConfig{
			SpaceID: space, PageSize: pageSize, PoolCapacity: 16,
			HighWater: 1 << 30, LowWater: 1,
		})
		ref := NewReference(IndexSpec{SpaceID: space}, pageSize)
		pk := PageKey{Space: space, Page: 1} // initial root leaf

		// Record size = LeafRecOverhead(24) + payload(76) = 100.
		big := []byte(fmt.Sprintf("%076d", 0))
		if RecordEncodedSize(RID{}, big) != 100 {
			t.Fatalf("record size math changed: %d", RecordEncodedSize(RID{}, big))
		}

		// The empty root bitmap is High with 192 free.
		if level, free, ok := eng.Bitmap().Get(pk); !ok || level != WaterHigh || free != 192 {
			t.Fatalf("initial bitmap=%s free=%d ok=%v", level, free, ok)
		}
		eng.EvictAllLeaves() // make the root cold with the High estimate

		op1 := &Op{Type: OpInsert, Size: 100, RID: RID{Key: 1, PK: 1}}
		d1 := eng.filter.Admit(eng.Spec(), pk, op1, eng.Buffer().PendingCost(pk))
		if !d1.Allowed {
			t.Fatalf("first 100-byte insert should be admitted into 192 free: %+v", d1)
		}
		if err := eng.Insert(RID{Key: 1, PK: 1}, big); err != nil {
			t.Fatal(err)
		}
		if eng.BufferLen() != 1 {
			t.Fatalf("first op should be buffered, len=%d", eng.BufferLen())
		}

		// Second 100-byte insert: estimated free = 192-100 = 92 < 100.
		op2 := &Op{Type: OpInsert, Size: 100, RID: RID{Key: 2, PK: 1}}
		d2 := eng.filter.Admit(eng.Spec(), pk, op2, eng.Buffer().PendingCost(pk))
		if d2.Allowed || d2.Reason != ReasonFreeSpaceInsufficient {
			t.Fatalf("second op must hit insufficient estimate: %+v", d2)
		}

		if err := eng.Insert(RID{Key: 2, PK: 1}, big); err != nil {
			t.Fatalf("degraded insert must succeed via split: %v", err)
		}
		// Degrade path fused op1 and applied op2 directly; buffer is empty and
		// a split produced two leaf pages.
		if eng.BufferLen() != 0 {
			t.Fatalf("degrade should drain the page batch, len=%d", eng.BufferLen())
		}
		st := eng.Stats()
		if st.DegradedSync == 0 {
			t.Fatal("expected at least one degraded synchronous submission")
		}
		if st.Splits == 0 {
			t.Fatal("overflow must have split the page")
		}

		// Same stream on the reference.
		if err := ref.Insert(RID{Key: 1, PK: 1}, big); err != nil {
			t.Fatal(err)
		}
		if err := ref.Insert(RID{Key: 2, PK: 1}, big); err != nil {
			t.Fatal(err)
		}
		compareSnapshots(t, eng, ref, "pending-cost-boundary")

		// Zero-loss probe: both records visible and alive.
		for _, k := range []int64{1, 2} {
			rec, ok, err := eng.Get(RID{Key: k, PK: 1})
			if err != nil || !ok || rec.State != RecAlive {
				t.Fatalf("key %d missing/wrong: rec=%+v ok=%v err=%v", k, rec, ok, err)
			}
		}
	})

	t.Run("critical tier hard blocks", func(t *testing.T) {
		eng := newTestEngine(t, EngineConfig{
			SpaceID: space, PageSize: pageSize, PoolCapacity: 8,
			HighWater: 1 << 30, LowWater: 1,
		})
		ref := NewReference(IndexSpec{SpaceID: space}, pageSize)
		// Four 48-byte records exactly fill the 192-byte capacity.
		recPayload := make([]byte, 24) // size 48
		for k := int64(0); k < 4; k++ {
			rid := RID{Key: k, PK: 1}
			if err := eng.Insert(rid, recPayload); err != nil {
				t.Fatal(err)
			}
			if err := ref.Insert(rid, recPayload); err != nil {
				t.Fatal(err)
			}
		}
		pk := PageKey{Space: space, Page: 1}
		level, free, _ := eng.Bitmap().Get(pk)
		if level != WaterCritical || free != 0 {
			t.Fatalf("filled root bitmap level=%s free=%d want Critical/0", level, free)
		}
		eng.EvictAllLeaves()

		// Next insert must be hard-rejected by the Critical gate and degrade.
		next := RID{Key: 99, PK: 1}
		d := eng.filter.Admit(eng.Spec(), pk, &Op{Type: OpInsert, Size: 24, RID: next}, 0)
		if d.Allowed || d.Reason != ReasonSpaceCritical {
			t.Fatalf("critical page must hard-block: %+v", d)
		}
		if err := eng.Insert(next, nil); err != nil {
			t.Fatalf("degraded critical insert failed: %v", err)
		}
		if err := ref.Insert(next, nil); err != nil {
			t.Fatal(err)
		}
		if eng.BufferLen() != 0 {
			t.Fatalf("critical insert must not buffer, len=%d", eng.BufferLen())
		}
		compareSnapshots(t, eng, ref, "critical-tier")
	})

	t.Run("low tier exact water boundary", func(t *testing.T) {
		bm := NewBitmap()
		f := NewFilter(bm, DefaultFilterConfig())
		capacity := 192
		pk := PageKey{Space: space, Page: 9}
		// Free exactly at the Low floor (ceil(192/8)=24) -> classified Low.
		bm.Set(pk, ClassifyFree(24, capacity), 24, capacity)
		if bm.Level(pk) != WaterLow {
			t.Fatalf("free=24 should be Low, got %s", bm.Level(pk))
		}
		// A 24-byte insert fits exactly (est 24 >= 24).
		if d := f.Admit(IndexSpec{SpaceID: space}, pk, &Op{Type: OpInsert, Size: 24}, 0); !d.Allowed {
			t.Fatalf("exact-fit should admit: %+v", d)
		}
		// One more byte required crosses the boundary -> degrade.
		if d := f.Admit(IndexSpec{SpaceID: space}, pk, &Op{Type: OpInsert, Size: 25}, 0); d.Allowed || d.Reason != ReasonFreeSpaceInsufficient {
			t.Fatalf("one-byte overflow must reject: %+v", d)
		}
	})
}

// TestSpaceOverflowFuzz hammers tiny pages with variable-size records and
// random lifecycle ops across many seeds; the buffered engine must match the
// reference exactly and must perform splits (proving overflow is handled).
func TestSpaceOverflowFuzz(t *testing.T) {
	pageSizes := []int{128, 160, 192, 256, 320}
	for seed := int64(0); seed < 20; seed++ {
		t.Run(fmt.Sprintf("overflow-seed-%02d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(20261204 + seed*31337))
			pageSize := pageSizes[rng.Intn(len(pageSizes))]
			space := SpaceID(9000 + seed)
			eng := newTestEngine(t, EngineConfig{
				SpaceID: space, PageSize: pageSize,
				PoolCapacity: 1 + rng.Intn(3),
				HighWater:    1 << 30, LowWater: 1,
			})
			ref := NewReference(IndexSpec{SpaceID: space}, pageSize)

			keyCount := 40 + rng.Intn(60)
			ops := 500 + rng.Intn(700)
			for step := 0; step < ops; step++ {
				m := randomMutation(rng, keyCount, 2, 40)
				if err := applyMutationEngine(eng, m); err != nil {
					t.Fatalf("seed %d step %d engine %s %+v: %v", seed, step, m.typ, m.rid, err)
				}
				if err := applyMutationReference(ref, m); err != nil {
					t.Fatalf("seed %d step %d ref %s %+v: %v", seed, step, m.typ, m.rid, err)
				}
				if (step+1)%60 == 0 {
					if rng.Intn(2) == 0 {
						eng.EvictAllLeaves()
					}
					if _, err := eng.MergeAll(); err != nil {
						t.Fatal(err)
					}
					compareSnapshots(t, eng, ref, fmt.Sprintf("ovf-%d@%d", seed, step))
				}
			}
			if _, err := eng.MergeAll(); err != nil {
				t.Fatal(err)
			}
			compareSnapshots(t, eng, ref, fmt.Sprintf("ovf-%d-final", seed))
			st := eng.Stats()
			if st.Splits == 0 {
				t.Fatalf("seed %d with pageSize=%d produced no splits; overflow path untested", seed, pageSize)
			}
			t.Logf("seed=%d pageSize=%d ops=%d splits=%d bufferPeak? buffered=%d degraded=%d",
				seed, pageSize, ops, st.Splits, st.Buffered, st.DegradedSync)
		})
	}
}
