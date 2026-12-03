package fasttrack

import (
	"errors"
	"testing"
)

func requireRace(t *testing.T, race *Race) {
	t.Helper()
	if race == nil {
		t.Fatal("expected a data race, got nil")
	}
	if len(race.Conflicts) == 0 {
		t.Fatal("race has no conflicting prior accesses")
	}
}

func requireNoRace(t *testing.T, race *Race) {
	t.Helper()
	if race != nil {
		t.Fatalf("unexpected data race: %v", race)
	}
}

func TestBasicDataRaces(t *testing.T) {
	a := New(4)

	requireNoRace(t, a.Write(0, 10))
	requireRace(t, a.Write(1, 10))

	requireNoRace(t, a.Read(0, 11))
	requireRace(t, a.Write(1, 11))

	requireNoRace(t, a.Read(0, 12))
	requireNoRace(t, a.Read(1, 12))
	// Reads alone never race, but the read set must become a vector.  A
	// subsequent concurrent write conflicts with both readers.
	race := a.Write(2, 12)
	requireRace(t, race)
	if len(race.Conflicts) != 2 {
		t.Fatalf("write should conflict with both prior readers, got %v", race.Conflicts)
	}
}

func TestSameThreadAccessesAreOrdered(t *testing.T) {
	a := New(2)
	for i := 0; i < 10; i++ {
		requireNoRace(t, a.Write(0, 1))
		requireNoRace(t, a.Read(0, 1))
		requireNoRace(t, a.Write(0, 1))
	}
}

func TestMutexSynchronization(t *testing.T) {
	a := New(3)
	if err := a.Acquire(0, 7); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Write(0, 20))
	if err := a.Release(0, 7); err != nil {
		t.Fatal(err)
	}
	if err := a.Acquire(1, 7); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(1, 20))

	if err := a.Release(1, 7); err != nil {
		t.Fatal(err)
	}
	if err := a.Acquire(2, 7); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Write(2, 20))
}

func TestCrossLockTransitiveSynchronization(t *testing.T) {
	a := New(3)
	if err := a.Acquire(0, 1); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Write(0, 30))
	if err := a.Release(0, 1); err != nil {
		t.Fatal(err)
	}

	if err := a.Acquire(1, 1); err != nil {
		t.Fatal(err)
	}
	if err := a.Acquire(1, 2); err != nil {
		t.Fatal(err)
	}
	if err := a.Release(1, 2); err != nil {
		t.Fatal(err)
	}

	if err := a.Acquire(2, 2); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(2, 30))
}

func TestDisjointLocksDoNotHideRace(t *testing.T) {
	a := New(2)
	if err := a.Acquire(0, 1); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Write(0, 40))
	if err := a.Release(0, 1); err != nil {
		t.Fatal(err)
	}

	if err := a.Acquire(1, 2); err != nil {
		t.Fatal(err)
	}
	requireRace(t, a.Write(1, 40))
}

func TestForkJoinSynchronization(t *testing.T) {
	a := New(3)
	requireNoRace(t, a.Write(0, 50))
	if err := a.Fork(0, 1); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(1, 50))

	requireNoRace(t, a.Write(1, 51))
	if err := a.Finish(1); err != nil {
		t.Fatal(err)
	}
	if err := a.Join(0, 1); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(0, 51))

	// Events after the fork are concurrent in the opposite direction.
	requireNoRace(t, a.Write(0, 52))
	if err := a.Fork(0, 2); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(2, 52))
	requireNoRace(t, a.Write(0, 53))
	requireRace(t, a.Read(2, 53))
}

func TestBarrierSynchronization(t *testing.T) {
	a := New(3)
	requireNoRace(t, a.Write(0, 60))
	if err := a.Barrier(0, 9, 2); err != nil {
		t.Fatal(err)
	}
	if err := a.Barrier(1, 9, 2); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(1, 60))

	// An access made concurrent with the barrier remains a race.
	requireNoRace(t, a.Write(2, 61))
	requireRace(t, a.Read(0, 61))
}

func TestChannelSynchronizationAndFIFO(t *testing.T) {
	a := New(3)
	requireNoRace(t, a.Write(0, 70))
	if err := a.Send(0, 4); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Write(1, 71))
	if err := a.Send(1, 4); err != nil {
		t.Fatal(err)
	}

	if err := a.Receive(2, 4); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(2, 70))
	// The second receive matches the second send, so variable 71 is visible.
	if err := a.Receive(2, 4); err != nil {
		t.Fatal(err)
	}
	requireNoRace(t, a.Read(2, 71))
}

func TestAdaptiveReadStateAndWriteShrink(t *testing.T) {
	a := New(4)

	requireNoRace(t, a.Write(0, 80))
	requireNoRace(t, a.Read(0, 80))
	state := a.Variable(80)
	if !state.HasWrite || state.Write.Thread != 0 {
		t.Fatalf("unexpected write state: %+v", state)
	}
	if state.ReadMode != ReadEpoch || state.ReadEpoch.Thread != 0 {
		t.Fatalf("expected compact read epoch, got %+v", state)
	}

	// A second reader cannot be represented by one epoch.  The state must
	// expand to a two-entry vector and then support O(1) per-reader updates.
	a.Read(1, 80)
	state = a.Variable(80)
	if state.ReadMode != ReadVector {
		t.Fatalf("expected vector read state, got %+v", state)
	}
	if len(state.ReadVector) != 4 {
		t.Fatalf("unexpected vector length: %d", len(state.ReadVector))
	}
	if state.ReadVector[0] == 0 || state.ReadVector[1] == 0 {
		t.Fatalf("vector does not contain both readers: %v", state.ReadVector)
	}

	a.Read(2, 80)
	state = a.Variable(80)
	if state.ReadVector[2] == 0 {
		t.Fatalf("third reader missing from vector: %v", state.ReadVector)
	}

	// Write reclaims the vector: W_x becomes one epoch and R_x shrinks back to
	// empty, ready for the next read to create a fresh epoch.
	a.Write(0, 80)
	state = a.Variable(80)
	if state.ReadMode != NoReads {
		t.Fatalf("write did not shrink read vector: %+v", state)
	}
	if state.Write.Thread != 0 {
		t.Fatalf("unexpected writer epoch: %+v", state.Write)
	}

	requireNoRace(t, a.Read(0, 80))
	state = a.Variable(80)
	if state.ReadMode != ReadEpoch || state.ReadEpoch.Thread != 0 {
		t.Fatalf("read after shrink did not recreate epoch: %+v", state)
	}

	stats := a.Stats()
	if stats.ReadInflations == 0 || stats.ReadShrinks == 0 {
		t.Fatalf("adaptive paths were not exercised: %+v", stats)
	}
}

func TestFastPathCounters(t *testing.T) {
	a := New(2)

	a.Write(0, 90) // Write-Exclusive
	a.Write(0, 90) // Write-Same-Epoch
	a.Read(0, 90)  // Read-Same-Epoch
	a.Read(0, 91)  // Read-Exclusive
	a.Read(0, 90)  // Read-Same-Epoch

	a.Fork(0, 1)
	a.Read(1, 90)  // Read-Shared -> inflate
	a.Read(1, 90)  // Read-Vector
	a.Write(0, 90) // Write-Shared-Vector -> shrink

	stats := a.Stats()
	if stats.WriteSameEpoch == 0 || stats.WriteExclusive == 0 || stats.WriteSharedVector == 0 {
		t.Fatalf("write paths missing: %+v", stats)
	}
	if stats.ReadSameEpoch == 0 || stats.ReadExclusive == 0 || stats.ReadSharedEpoch == 0 || stats.ReadVector == 0 {
		t.Fatalf("read paths missing: %+v", stats)
	}
	if stats.ReadInflations == 0 || stats.ReadShrinks == 0 {
		t.Fatalf("adaptive transitions missing: %+v", stats)
	}
}

func TestSyncErrors(t *testing.T) {
	a := New(2)
	if err := a.Acquire(0, 1); err != nil {
		t.Fatal(err)
	}
	if err := a.Acquire(1, 1); !errors.Is(err, ErrLockHeld) {
		t.Fatalf("expected ErrLockHeld, got %v", err)
	}
	if err := a.Release(1, 1); !errors.Is(err, ErrWrongLockOwner) {
		t.Fatalf("expected ErrWrongLockOwner, got %v", err)
	}
	if err := a.Release(0, 2); !errors.Is(err, ErrLockNotHeld) {
		t.Fatalf("expected ErrLockNotHeld, got %v", err)
	}
	if err := a.Acquire(-1, 1); !errors.Is(err, ErrInvalidThread) {
		t.Fatalf("expected ErrInvalidThread, got %v", err)
	}
	if err := a.Receive(0, 2); !errors.Is(err, ErrEmptyChannel) {
		t.Fatalf("expected ErrEmptyChannel, got %v", err)
	}
	if err := a.Barrier(0, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := a.Barrier(0, 1, 2); !errors.Is(err, ErrBarrierDuplicate) {
		t.Fatalf("expected ErrBarrierDuplicate, got %v", err)
	}
	if err := a.Barrier(1, 1, 3); !errors.Is(err, ErrBarrierCount) {
		t.Fatalf("expected ErrBarrierCount, got %v", err)
	}
}

func TestRaceHistoryIsCopied(t *testing.T) {
	a := New(2)
	race := a.Write(0, 1)
	a.Write(1, 1)
	races := a.Races()
	if len(races) != 1 {
		t.Fatalf("expected one race, got %d", len(races))
	}
	races[0].Conflicts[0].Thread = 99
	if got := a.Races()[0].Conflicts[0].Thread; got != 0 {
		t.Fatalf("Races exposed internal storage: %d", got)
	}
	_ = race
}

func TestGenericAccessAndAnalyzerFactory(t *testing.T) {
	for _, algorithm := range []Algorithm{AlgorithmFastTrack, AlgorithmDjit} {
		analyzer := NewAnalyzer(algorithm, 2)
		if analyzer.Threads() != 2 {
			t.Fatalf("algorithm %d: unexpected thread count", algorithm)
		}
		requireNoRace(t, analyzer.Access(0, 1, AccessWrite))
		requireRace(t, analyzer.Access(1, 1, AccessRead))
	}
}
