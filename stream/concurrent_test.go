package stream

import (
	"fmt"
	"sync"
	"testing"
	"time"
)

// TestConcurrentAutoClaim exercises many consumers repeatedly driving
// XAUTOCLAIM continuation cursors against the same group while entries are
// being deleted underneath them. Run under -race to validate locking.
func TestConcurrentAutoClaim(t *testing.T) {
	clk := newFakeClock(5_000)
	s := NewStreamWithClock(clk.now)

	const total = 200
	allIDs := make([]ID, 0, total)
	for i := 0; i < total; i++ {
		clk.advance(time.Millisecond)
		id, err := s.XAdd("*", []string{"i", fmt.Sprint(i)}, AddOptions{})
		if err != nil {
			t.Fatalf("XAdd: %v", err)
		}
		allIDs = append(allIDs, id)
	}
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "producer", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}

	// Turn every fifth entry into a ghost while the claims run.
	var ghosts []ID
	for i := 1; i < total; i += 5 {
		ghosts = append(ghosts, allIDs[i])
	}

	// Make every pending entry immediately claimable.
	clk.advance(10 * time.Minute)

	const workers = 8
	var wg sync.WaitGroup
	errCh := make(chan error, workers)

	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			consumer := fmt.Sprintf("worker-%d", worker)
			cursor := ZeroID.String()
			for {
				res, err := s.XAutoClaim("g", consumer, cursor, AutoClaimOptions{
					Count:   7,
					MinIdle: time.Second,
				})
				if err != nil {
					errCh <- err
					return
				}
				cursor = res.NextCursor.String()
				if cursor == ZeroID.String() {
					return
				}
			}
		}(w)
	}

	// Concurrent trims producing more ghosts.
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < len(ghosts); i += 2 {
			if _, err := s.XDel(ghosts[i]); err != nil {
				errCh <- err
				return
			}
			time.Sleep(time.Microsecond)
		}
	}()

	wg.Wait()
	close(errCh)
	for err := range errCh {
		t.Fatalf("concurrent operation error: %v", err)
	}

	// A final full sweep from 0-0 must purge every remaining ghost, including
	// entries deleted after the workers happened to scan their region of the
	// PEL.
	sweep, err := s.XAutoClaim("g", "sweeper", ZeroID.String(), AutoClaimOptions{MinIdle: time.Second})
	if err != nil {
		t.Fatalf("final sweep: %v", err)
	}
	for sweep.NextCursor != ZeroID {
		sweep, err = s.XAutoClaim("g", "sweeper", sweep.NextCursor.String(), AutoClaimOptions{MinIdle: time.Second})
		if err != nil {
			t.Fatalf("final sweep continue: %v", err)
		}
	}

	// Every surviving entry must still be present exactly once in the PEL;
	// every deleted entry must have been purged.
	summary, err := s.XPendingSummary("g")
	if err != nil {
		t.Fatal(err)
	}
	ghostSet := make(map[ID]bool, len(ghosts))
	for _, id := range ghosts {
		ghostSet[id] = true
	}
	wantPending := 0
	for _, id := range allIDs {
		exists, err := s.XRange(id, id, 1)
		if err != nil {
			t.Fatal(err)
		}
		if len(exists) == 1 {
			wantPending++
			continue
		}
		ghostSet[id] = true
	}
	if int(summary.Total) != wantPending {
		t.Fatalf("PEL total = %d, want %d (ghosts must all be purged)", summary.Total, wantPending)
	}

	detail, err := s.XPendingDetail("g", ZeroID, allIDs[total-1], total)
	if err != nil {
		t.Fatal(err)
	}
	seen := make(map[ID]bool, len(detail))
	for _, d := range detail {
		exists, err := s.XRange(d.ID, d.ID, 1)
		if err != nil {
			t.Fatal(err)
		}
		if len(exists) == 0 {
			t.Fatalf("ghost %v still present in PEL after final sweep", d.ID)
		}
		if seen[d.ID] {
			t.Fatalf("duplicate PEL record for %v", d.ID)
		}
		seen[d.ID] = true
	}
	if len(seen) != wantPending {
		t.Fatalf("detailed PEL size = %d, want %d", len(seen), wantPending)
	}
}

func TestConcurrentXAddMonotonic(t *testing.T) {
	clk := newFakeClock(1)
	s := NewStreamWithClock(clk.now)

	const goroutines = 16
	const perG = 100
	var wg sync.WaitGroup
	errCh := make(chan error, goroutines)
	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < perG; i++ {
				if _, err := s.XAdd("*", nil, AddOptions{}); err != nil {
					errCh <- err
					return
				}
			}
		}()
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		t.Fatal(err)
	}

	if s.Len() != goroutines*perG || s.EntriesAdded() != goroutines*perG {
		t.Fatalf("len=%d added=%d, want %d", s.Len(), s.EntriesAdded(), goroutines*perG)
	}
	entries, err := s.XRange(ZeroID, ID{Ms: 1 << 62, Seq: 1 << 62}, 0)
	if err != nil {
		t.Fatal(err)
	}
	for i := 1; i < len(entries); i++ {
		if !entries[i-1].ID.Less(entries[i].ID) {
			t.Fatalf("non-monotonic IDs at %d: %v !< %v", i, entries[i-1].ID, entries[i].ID)
		}
	}
	// With a frozen clock every ID shares the same millisecond and sequences
	// exhaust 0..N-1.
	if entries[0].ID.Ms != 1 || entries[len(entries)-1].ID.Seq != goroutines*perG-1 {
		t.Fatalf("ID spread mismatch: first=%v last=%v", entries[0].ID, entries[len(entries)-1].ID)
	}
}
