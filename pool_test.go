package qos2_test

import (
	"errors"
	"sort"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestPacketIDPoolMonotonicAndRecyclable(t *testing.T) {
	pool := q.NewPacketIDPool()

	id, err := pool.Acquire()
	if err != nil || id != 1 {
		t.Fatalf("first Acquire = %d, %v; want 1", id, err)
	}
	pool.Release(id)

	// A monotonic cursor does not immediately hand back a just-released id.
	id, err = pool.Acquire()
	if err != nil || id != 2 {
		t.Fatalf("Acquire after release = %d, %v; want 2", id, err)
	}

	seen := map[uint16]bool{1: true, 2: true}
	for len(seen) < int(q.MaxPacketID) {
		id, err := pool.Acquire()
		if err != nil {
			t.Fatalf("Acquire at %d ids: %v", len(seen), err)
		}
		if id == 0 || seen[id] {
			t.Fatalf("duplicate/zero id %d after %d allocations", id, len(seen))
		}
		seen[id] = true
	}
	// The identifier released before the scan is recycled after the cursor
	// wraps.
	id, err = pool.Acquire()
	if err != nil || id != 1 {
		t.Fatalf("wrapped Acquire = %d, %v; want released id 1", id, err)
	}
	if _, err := pool.Acquire(); !errors.Is(err, q.ErrPacketIDExhausted) {
		t.Fatalf("Acquire on exhausted pool err = %v, want ErrPacketIDExhausted", err)
	}

	pool.Release(2)
	id, err = pool.Acquire()
	if err != nil || id != 2 {
		t.Fatalf("recycled Acquire = %d, %v; want 2", id, err)
	}
	if pool.Len() != int(q.MaxPacketID) {
		t.Fatalf("pool len = %d, want %d", pool.Len(), q.MaxPacketID)
	}
}

func TestPacketIDPoolSnapshotRestore(t *testing.T) {
	pool := q.NewPacketIDPool()
	var ids []uint16
	for i := 0; i < 5; i++ {
		id, err := pool.Acquire()
		if err != nil {
			t.Fatal(err)
		}
		ids = append(ids, id)
	}
	pool.Release(ids[1])
	pool.Release(ids[3])

	state := pool.Snapshot()
	sort.Slice(state.InUse, func(i, j int) bool { return state.InUse[i] < state.InUse[j] })
	if len(state.InUse) != 3 {
		t.Fatalf("snapshot in use = %v, want 3", state.InUse)
	}

	restored := q.NewPacketIDPool()
	if err := restored.Restore(state); err != nil {
		t.Fatal(err)
	}
	if restored.Len() != 3 || restored.Next() != state.Next {
		t.Fatalf("restored pool len=%d next=%d, want 3/%d", restored.Len(), restored.Next(), state.Next)
	}

	state.InUse = append(state.InUse, 0)
	if err := q.NewPacketIDPool().Restore(state); !errors.Is(err, q.ErrInvalidSnapshot) {
		t.Fatalf("restore with id 0 err = %v, want ErrInvalidSnapshot", err)
	}
}
