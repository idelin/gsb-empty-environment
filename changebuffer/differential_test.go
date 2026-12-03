package changebuffer

import (
	"errors"
	"fmt"
	"math/rand"
	"testing"
)

// TestDifferentialRandomHotCold runs many seeds of randomized mixed
// Insert/DeleteMark/DeletePurge streams across small pages (forced splits),
// tiny LRU pools (forced cold/hot crossing) and periodic merges, comparing the
// buffered engine against the fully synchronous reference after every
// checkpoint plus random point and range probes.
func TestDifferentialRandomHotCold(t *testing.T) {
	pageSizes := []int{256, 384, 512, 1024, 4096}
	for seed := int64(0); seed < 24; seed++ {
		t.Run(fmt.Sprintf("seed-%02d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(0x5eed_0000 + seed*7919))
			pageSize := pageSizes[rng.Intn(len(pageSizes))]
			poolCap := 1 + rng.Intn(5)
			keyCount := 30 + rng.Intn(70)
			pkCount := 1 + rng.Intn(4)
			space := SpaceID(1000 + seed)

			cfg := EngineConfig{
				SpaceID:      space,
				Name:         "diff-nonunique",
				PageSize:     pageSize,
				PoolCapacity: poolCap,
				HighWater:    1 << 30, // background disabled; deterministic manual merges
				LowWater:     1,
				Filter:       DefaultFilterConfig(),
			}
			eng := newTestEngine(t, cfg)
			ref := NewReference(IndexSpec{SpaceID: space, Name: "ref"}, pageSize)

			total := 800 + rng.Intn(1200)
			checkpoint := 40
			for step := 0; step < total; step++ {
				m := randomMutation(rng, keyCount, pkCount, 24)
				eErr := applyMutationEngine(eng, m)
				rErr := applyMutationReference(ref, m)
				if eErr != nil || rErr != nil {
					t.Fatalf("seed %d step %d op=%s rid=%+v payload=%d: engine=%v reference=%v",
						seed, step, m.typ, m.rid, len(m.payload), eErr, rErr)
				}

				if (step+1)%checkpoint != 0 {
					continue
				}
				label := fmt.Sprintf("seed%d@step%d", seed, step)

				// Point probes force lazy merge of individual pages.
				for q := 0; q < 12; q++ {
					compareGet(t, eng, ref, randomRID(rng, keyCount, pkCount), label+"/get")
				}
				// Random cold/hot crossing: flush every leaf to disk.
				if rng.Intn(2) == 0 {
					eng.EvictAllLeaves()
				}
				if _, err := eng.MergeAll(); err != nil {
					t.Fatalf("%s MergeAll: %v", label, err)
				}
				compareSnapshots(t, eng, ref, label)
				if got := eng.BufferLen(); got != 0 {
					t.Fatalf("%s buffer not truncated after merge: %d ops", label, got)
				}
				// Random inclusive range scans.
				from := RID{Key: int64(rng.Intn(keyCount + 1)), PK: int64(rng.Intn(pkCount + 1))}
				to := RID{Key: int64(rng.Intn(keyCount + 1)), PK: int64(rng.Intn(pkCount + 1))}
				if from.Compare(to) > 0 {
					from, to = to, from
				}
				compareScanRange(t, eng, ref, from, to, label+"/scan")
			}

			if _, err := eng.MergeAll(); err != nil {
				t.Fatalf("final MergeAll: %v", err)
			}
			compareSnapshots(t, eng, ref, fmt.Sprintf("seed%d-final", seed))

			st := eng.Stats()
			if st.SubmitTotal != int64(total) {
				t.Fatalf("SubmitTotal=%d want %d", st.SubmitTotal, total)
			}
			if st.Buffered+st.HotDirect+st.DegradedSync != st.SubmitTotal {
				t.Fatalf("path counters do not sum: buffered=%d hot=%d degraded=%d total=%d",
					st.Buffered, st.HotDirect, st.DegradedSync, st.SubmitTotal)
			}
			t.Logf("seed=%d pageSize=%d poolCap=%d ops=%d engSplits=%d refSplits=%d buffered=%d hot=%d degraded=%d merged=%d",
				seed, pageSize, poolCap, total, st.Splits, ref.Splits(),
				st.Buffered, st.HotDirect, st.DegradedSync, st.MergedOps)
		})
	}
}

// TestDifferentialUniqueIndex verifies that unique indexes never enter the
// Change Buffer, duplicate-key conflicts match the reference exactly, and the
// synchronous path stays logically identical under mixed mark/purge.
func TestDifferentialUniqueIndex(t *testing.T) {
	pageSizes := []int{256, 512, 1024}
	for seed := int64(0); seed < 12; seed++ {
		t.Run(fmt.Sprintf("unique-seed-%02d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(0x5171 + seed*104729))
			pageSize := pageSizes[rng.Intn(len(pageSizes))]
			space := SpaceID(5000 + seed)
			cfg := EngineConfig{
				SpaceID:      space,
				Name:         "diff-unique",
				Unique:       true,
				PageSize:     pageSize,
				PoolCapacity: 2 + rng.Intn(4),
				HighWater:    1 << 30,
				LowWater:     1,
			}
			eng := newTestEngine(t, cfg)
			ref := NewReference(IndexSpec{SpaceID: space, Unique: true}, pageSize)

			var keys []int64
			nextKey := int64(0)
			total := 500 + rng.Intn(600)
			for step := 0; step < total; step++ {
				var m mutation
				action := rng.Intn(10)
				switch {
				case action < 6:
					// Insert: mostly fresh keys, sometimes a conflicting key with
					// a different primary key (unique on Key).
					if len(keys) == 0 || rng.Intn(3) == 0 {
						k := nextKey
						nextKey++
						keys = append(keys, k)
						payload := []byte(fmt.Sprintf("row-%d", k))
						m = mutation{typ: OpInsert, rid: RID{Key: k, PK: k}, payload: payload}
					} else {
						k := keys[rng.Intn(len(keys))]
						m = mutation{typ: OpInsert, rid: RID{Key: k, PK: 100000 + k}, payload: []byte("dup")}
					}
				case action < 8:
					if len(keys) == 0 {
						m = mutation{typ: OpDeleteMark, rid: randomRID(rng, 16, 1)}
					} else {
						k := keys[rng.Intn(len(keys))]
						m = mutation{typ: OpDeleteMark, rid: RID{Key: k, PK: k}}
					}
				default:
					if len(keys) == 0 {
						m = mutation{typ: OpDeletePurge, rid: randomRID(rng, 16, 1)}
					} else {
						k := keys[rng.Intn(len(keys))]
						m = mutation{typ: OpDeletePurge, rid: RID{Key: k, PK: k}}
					}
				}

				eErr := applyMutationEngine(eng, m)
				rErr := applyMutationReference(ref, m)
				if (eErr == nil) != (rErr == nil) {
					t.Fatalf("seed %d step %d op=%s rid=%+v: engine err=%v ref err=%v",
						seed, step, m.typ, m.rid, eErr, rErr)
				}
				if eErr != nil && !errors.Is(eErr, ErrDuplicateKey) {
					t.Fatalf("unexpected engine error: %v", eErr)
				}
				if rErr != nil && !errors.Is(rErr, ErrDuplicateKey) {
					t.Fatalf("unexpected reference error: %v", rErr)
				}
				if eng.BufferLen() != 0 {
					t.Fatalf("unique index buffered %d ops at step %d", eng.BufferLen(), step)
				}

				if (step+1)%50 == 0 {
					compareSnapshots(t, eng, ref, fmt.Sprintf("unique-seed%d@%d", seed, step))
				}
			}
			if _, err := eng.MergeAll(); err != nil {
				t.Fatal(err)
			}
			compareSnapshots(t, eng, ref, fmt.Sprintf("unique-seed%d-final", seed))
			if st := eng.Stats(); st.Buffered != 0 {
				t.Fatalf("unique engine buffered %d ops total", st.Buffered)
			}
		})
	}
}
