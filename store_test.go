package rpki

import (
	"encoding/hex"
	"errors"
	"math/big"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

type fixedClock struct {
	t time.Time
}

func (c *fixedClock) now() time.Time { return c.t }

func testManifest(number int64, this time.Time, ttl time.Duration) *Manifest {
	return &Manifest{
		ManifestNumber: big.NewInt(number),
		ThisUpdate:     this,
		NextUpdate:     this.Add(ttl),
	}
}

func TestStateMachineAcceptsMonotonicSequence(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))
	aki := []byte("issuer-aki-1")

	base := clock.t.Add(-time.Hour)
	if err := v.Accept(testManifest(1, base, 24*time.Hour), aki); err != nil {
		t.Fatalf("first accept: %v", err)
	}
	if err := v.Accept(testManifest(2, base.Add(time.Hour), 24*time.Hour), aki); err != nil {
		t.Fatalf("second accept: %v", err)
	}

	state, ok, err := v.store.Get(hex.EncodeToString(aki))
	if err != nil || !ok {
		t.Fatalf("state lookup: ok=%v err=%v", ok, err)
	}
	if state.ManifestNumber.Int64() != 2 {
		t.Fatalf("committed number = %s", state.ManifestNumber)
	}
}

func TestStateMachineRejectsRollbackReplayAndFreeze(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))
	aki := []byte("issuer-aki-2")

	base := clock.t.Add(-2 * time.Hour)
	if err := v.Accept(testManifest(10, base, 3*time.Hour), aki); err != nil {
		t.Fatalf("seed accept: %v", err)
	}

	// Replay of the same sequence number.
	err := v.Accept(testManifest(10, base.Add(time.Hour), 3*time.Hour), aki)
	if !errors.Is(err, ErrManifestNumberReplay) {
		t.Fatalf("replay: want ErrManifestNumberReplay, got %v", err)
	}

	// Rollback to a lower number.
	err = v.Accept(testManifest(9, base.Add(time.Hour), 3*time.Hour), aki)
	if !errors.Is(err, ErrManifestNumberRollback) {
		t.Fatalf("rollback: want ErrManifestNumberRollback, got %v", err)
	}

	// Higher number but older thisUpdate.
	err = v.Accept(testManifest(11, base.Add(-time.Hour), 3*time.Hour), aki)
	if !errors.Is(err, ErrThisUpdateRegression) {
		t.Fatalf("thisUpdate regression: want ErrThisUpdateRegression, got %v", err)
	}

	// Expired manifest (now past nextUpdate), even with a higher number.
	expired := testManifest(12, base.Add(-4*time.Hour), time.Hour)
	err = v.Accept(expired, aki)
	if !errors.Is(err, ErrManifestExpired) {
		t.Fatalf("expired: want ErrManifestExpired, got %v", err)
	}

	// CheckOnly never commits.
	if err := v.CheckOnly(testManifest(11, base.Add(time.Hour), 3*time.Hour), aki); err != nil {
		t.Fatalf("CheckOnly valid manifest: %v", err)
	}
	state, _, _ := v.store.Get(hex.EncodeToString(aki))
	if state.ManifestNumber.Int64() != 10 {
		t.Fatalf("CheckOnly must not commit, got %s", state.ManifestNumber)
	}

	// A valid higher manifest still progresses the state.
	if err := v.Accept(testManifest(11, base.Add(time.Hour), 3*time.Hour), aki); err != nil {
		t.Fatalf("valid progression: %v", err)
	}
}

func TestStateMachineSkewTolerance(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(),
		WithClock(func() time.Time { return clock.t }),
		WithSkew(time.Minute))
	aki := []byte("issuer-aki-3")

	// nextUpdate is 30 seconds in the past: rejected without skew,
	// accepted with the 1-minute tolerance.
	m := testManifest(1, clock.t.Add(-time.Hour), time.Hour-time.Minute+30*time.Second)
	if err := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t })).
		Accept(m, aki); !errors.Is(err, ErrManifestExpired) {
		t.Fatalf("no skew: want ErrManifestExpired, got %v", err)
	}
	if err := v.Accept(m, aki); err != nil {
		t.Fatalf("with skew: %v", err)
	}
}

func TestAKIScopesAreIsolated(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))
	akiA := []byte("aki-A")
	akiB := []byte("aki-B")

	base := clock.t.Add(-time.Hour)
	if err := v.Accept(testManifest(5, base, 24*time.Hour), akiA); err != nil {
		t.Fatal(err)
	}
	// Same number is fine under a different issuer scope.
	if err := v.Accept(testManifest(5, base, 24*time.Hour), akiB); err != nil {
		t.Fatalf("independent AKI scope rejected: %v", err)
	}
	// Number 5 remains a replay in scope A.
	if err := v.Accept(testManifest(5, base, 24*time.Hour), akiA); !errors.Is(err, ErrManifestNumberReplay) {
		t.Fatalf("cross-scope state leakage: %v", err)
	}
}

func TestConcurrentUpdatesAreSafe(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))
	aki := []byte("concurrent-aki")

	const goroutines = 32
	const perRoutine = 20
	start := make(chan struct{})
	var wg sync.WaitGroup

	// Every goroutine submits the same window of numbers; exactly one
	// submission per number may win, every other must be a replay or
	// rollback rejection — no panics, no torn state.
	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			base := clock.t.Add(-time.Hour)
			for i := 1; i <= perRoutine; i++ {
				m := testManifest(int64(i), base.Add(time.Duration(i)*time.Minute), 24*time.Hour)
				err := v.Accept(m, aki)
				if err != nil &&
					!errors.Is(err, ErrManifestNumberReplay) &&
					!errors.Is(err, ErrManifestNumberRollback) &&
					!errors.Is(err, ErrThisUpdateRegression) {
					t.Errorf("unexpected error: %v", err)
					return
				}
			}
		}()
	}
	close(start)
	wg.Wait()

	state, ok, err := v.store.Get(hex.EncodeToString(aki))
	if err != nil || !ok {
		t.Fatalf("final state: ok=%v err=%v", ok, err)
	}
	if state.ManifestNumber.Int64() != perRoutine {
		t.Fatalf("final number = %s, want %d", state.ManifestNumber, perRoutine)
	}
}

func TestConcurrentDistinctAKIs(t *testing.T) {
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	v := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))

	const scopes = 16
	var wg sync.WaitGroup
	start := make(chan struct{})
	for i := 0; i < scopes; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			<-start
			aki := []byte{byte(idx)}
			base := clock.t.Add(-time.Hour)
			for n := int64(1); n <= 5; n++ {
				if err := v.Accept(testManifest(n, base.Add(time.Duration(n)*time.Second), 24*time.Hour), aki); err != nil {
					t.Errorf("AKI %d number %d: %v", idx, n, err)
					return
				}
			}
		}(i)
	}
	close(start)
	wg.Wait()

	for i := 0; i < scopes; i++ {
		state, ok, err := v.store.Get(hex.EncodeToString([]byte{byte(i)}))
		if err != nil || !ok || state.ManifestNumber.Int64() != 5 {
			t.Fatalf("scope %d final state = %+v ok=%v err=%v", i, state, ok, err)
		}
	}
}

func TestJSONFileStoreRoundTrip(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state.json")
	store := NewJSONFileStore(path)

	aki := "deadbeef"
	if _, ok, err := store.Get(aki); err != nil || ok {
		t.Fatalf("missing file should look empty: ok=%v err=%v", ok, err)
	}

	want := State{
		ManifestNumber: new(big.Int).SetBytes([]byte{0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}),
		ThisUpdate:     time.Date(2026, 11, 30, 9, 0, 0, 0, time.UTC),
		UpdatedAt:      time.Date(2026, 11, 30, 10, 0, 0, 0, time.UTC),
	}
	if err := store.Put(aki, want); err != nil {
		t.Fatalf("Put: %v", err)
	}

	got, ok, err := store.Get(aki)
	if err != nil || !ok {
		t.Fatalf("Get: ok=%v err=%v", ok, err)
	}
	if got.ManifestNumber.Cmp(want.ManifestNumber) != 0 || !got.ThisUpdate.Equal(want.ThisUpdate) {
		t.Fatalf("round trip mismatch: %+v", got)
	}

	// File content is valid JSON and survives a fresh store instance.
	if _, err := os.Stat(path); err != nil {
		t.Fatalf("state file missing: %v", err)
	}
	reopened := NewJSONFileStore(path)
	got2, ok, err := reopened.Get(aki)
	if err != nil || !ok || got2.ManifestNumber.Cmp(want.ManifestNumber) != 0 {
		t.Fatalf("reopened store: ok=%v err=%v number=%s", ok, err, got2.ManifestNumber)
	}
}

func TestValidatorRejectsEmptyAKI(t *testing.T) {
	v := NewValidator(NewMemoryStore())
	if err := v.Accept(testManifest(1, time.Now().UTC(), time.Hour), nil); err == nil {
		t.Fatal("empty AKI accepted")
	}
}
