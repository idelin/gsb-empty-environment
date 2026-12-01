package mvkv

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"
)

// drain collects watch responses until timeout, returning everything received
// before the quiet period.
func drain(ch WatchChan, quiet time.Duration) []*WatchResponse {
	out := make([]*WatchResponse, 0)
	for {
		select {
		case resp, ok := <-ch:
			if !ok {
				return out
			}
			out = append(out, resp)
		case <-time.After(quiet):
			return out
		}
	}
}

func eventSummary(resps []*WatchResponse) []string {
	out := make([]string, 0)
	for _, r := range resps {
		for _, ev := range r.Events {
			out = append(out, fmt.Sprintf("%d:%s:%s", r.Revision, ev.Type, ev.Kv.Key))
		}
	}
	return out
}

func TestWatchPrefixLiveAndReplay(t *testing.T) {
	e := New()
	defer e.Close()

	// Build history: two prefixes interleaved.
	for i := 0; i < 6; i++ {
		e.Put([]byte(fmt.Sprintf("/ns/a/%d", i)), []byte("v"), 0)
		e.Put([]byte(fmt.Sprintf("/ns/b/%d", i)), []byte("v"), 0)
	}
	current := e.Revision()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	ch, id, err := e.Watch(ctx, []byte("/ns/a/"), WithPrefix(), WithStartRevision(1))
	if err != nil || id == 0 {
		t.Fatalf("watch err = %v id = %d", err, id)
	}

	// Replay must contain exactly the six /ns/a/ puts, in revision order.
	replay := drain(ch, 200*time.Millisecond)
	if len(replay) != 6 {
		t.Fatalf("replay responses = %d, want 6: %v", len(replay), eventSummary(replay))
	}
	for i, r := range replay {
		if len(r.Events) != 1 || r.Events[0].Type != EventPut {
			t.Fatalf("replay[%d] = %+v", i, r)
		}
		wantKey := fmt.Sprintf("/ns/a/%d", i)
		if string(r.Events[0].Kv.Key) != wantKey {
			t.Fatalf("replay[%d] key = %s, want %s", i, r.Events[0].Kv.Key, wantKey)
		}
		if r.Revision != int64(2*i+1) {
			t.Fatalf("replay[%d] revision = %d", i, r.Revision)
		}
	}

	// Live handoff: new writes must arrive without gaps or duplicates.
	e.Put([]byte("/ns/a/9"), []byte("v"), 0)
	e.Delete([]byte("/ns/a/9"))
	e.Put([]byte("/ns/b/9"), []byte("v"), 0) // filtered out

	live := drain(ch, 300*time.Millisecond)
	if len(live) != 2 {
		t.Fatalf("live responses = %d, want 2: %v", len(live), eventSummary(live))
	}
	if live[0].Events[0].Type != EventPut || string(live[0].Events[0].Kv.Key) != "/ns/a/9" {
		t.Fatalf("live[0] = %+v", live[0])
	}
	if live[1].Events[0].Type != EventDelete || string(live[1].Events[0].Kv.Key) != "/ns/a/9" {
		t.Fatalf("live[1] = %+v", live[1])
	}
	if live[0].Revision <= current || live[1].Revision != live[0].Revision+1 {
		t.Fatalf("live revisions not strictly after replay: %d then %d (current %d)",
			live[0].Revision, live[1].Revision, current)
	}

	// DELETE event carries the dead key with the deletion revision.
	if live[1].Events[0].Kv.ModRevision != live[1].Revision {
		t.Fatal("delete event kv mod revision mismatch")
	}
}

func TestWatchReplayThenLiveNoLossNoDuplicate(t *testing.T) {
	e := New()
	defer e.Close()

	const writers = 8
	const perWriter = 40

	// Phase 1: pre-watch history.
	var wg sync.WaitGroup
	for w := 0; w < writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < perWriter; i++ {
				e.Put([]byte(fmt.Sprintf("/data/w%d/k%d", w, i)), []byte("v"), 0)
			}
		}(w)
	}
	wg.Wait()
	revAtWatch := e.Revision()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ch, _, err := e.Watch(ctx, []byte("/data/"), WithPrefix(), WithStartRevision(1))
	if err != nil {
		t.Fatal(err)
	}

	// Phase 2: keep mutating while the watcher drains replay and live events.
	for w := 0; w < writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := perWriter; i < perWriter*2; i++ {
				e.Put([]byte(fmt.Sprintf("/data/w%d/k%d", w, i)), []byte("v"), 0)
			}
		}(w)
	}

	seen := make(map[string]int64) // "rev|key" -> count
	var maxRev int64
	done := make(chan struct{})
	go func() {
		wg.Wait()
		close(done)
	}()

	deadline := time.NewTimer(10 * time.Second)
	defer deadline.Stop()
	for {
		select {
		case resp, ok := <-ch:
			if !ok {
				t.Fatal("watch channel closed early")
			}
			for _, ev := range resp.Events {
				key := fmt.Sprintf("%d|%s", resp.Revision, ev.Kv.Key)
				seen[key]++
				if resp.Revision > maxRev {
					maxRev = resp.Revision
				}
			}
		case <-done:
			// Give the pump a final quiet window, then validate.
			tail := drain(ch, 400*time.Millisecond)
			for _, resp := range tail {
				for _, ev := range resp.Events {
					seen[fmt.Sprintf("%d|%s", resp.Revision, ev.Kv.Key)]++
					if resp.Revision > maxRev {
						maxRev = resp.Revision
					}
				}
			}
			goto validate
		case <-deadline.C:
			t.Fatalf("timed out; collected %d events, max rev %d", len(seen), maxRev)
		}
	}
validate:

	expected := writers * perWriter * 2
	if len(seen) != expected {
		t.Fatalf("unique events = %d, want %d (replay boundary rev %d, final %d)",
			len(seen), expected, revAtWatch, e.Revision())
	}
	for key, count := range seen {
		if count != 1 {
			t.Fatalf("event %s delivered %d times, want exactly 1", key, count)
		}
	}

	// Cross-check against retained history: every /data/ PUT must appear.
	e.mu.RLock()
	historyCount := 0
	for rev := int64(1); rev <= e.rev; rev++ {
		for _, ev := range e.history[rev] {
			if ev.Type == EventPut && hasPrefix(string(ev.Kv.Key), "/data/") {
				historyCount++
			}
		}
	}
	e.mu.RUnlock()
	if historyCount != expected {
		t.Fatalf("history holds %d /data events, want %d", historyCount, expected)
	}
}

func TestWatchLeaseCascadeEventOrder(t *testing.T) {
	e := New()
	defer e.Close()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ch, _, err := e.Watch(ctx, []byte("/lease/"), WithPrefix())
	if err != nil {
		t.Fatal(err)
	}
	// Drain the created marker.
	drain(ch, 100*time.Millisecond)

	l, _ := e.Grant(60)
	for _, k := range []string{"/lease/c", "/lease/a", "/lease/b"} {
		e.Put([]byte(k), []byte("v"), l.ID)
	}
	drain(ch, 200*time.Millisecond) // consume the puts

	resp, _ := e.Revoke(l.ID)
	got := drain(ch, 300*time.Millisecond)
	if len(got) != 1 {
		t.Fatalf("cascade produced %d responses, want 1 revision response", len(got))
	}
	wr := got[0]
	if wr.Revision != resp.Revision {
		t.Fatalf("watch revision %d != revoke revision %d", wr.Revision, resp.Revision)
	}
	if len(wr.Events) != 3 {
		t.Fatalf("cascade events = %d, want 3", len(wr.Events))
	}
	want := []string{"/lease/a", "/lease/b", "/lease/c"}
	for i, ev := range wr.Events {
		if ev.Type != EventDelete || string(ev.Kv.Key) != want[i] {
			t.Fatalf("cascade event[%d] = %+v, want DELETE %s", i, ev, want[i])
		}
	}
}

func TestWatchReplayLiveBoundaryUnderConcurrentWrites(t *testing.T) {
	// Start a historical watch while writes never stop. Every key must be
	// delivered exactly once across the replay/live boundary.
	e := New()
	defer e.Close()

	const total = 500
	for i := 0; i < 50; i++ {
		e.Put([]byte(fmt.Sprintf("/c/k%04d", i)), []byte("v"), 0)
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var writerWg sync.WaitGroup
	writerWg.Add(1)
	go func() {
		defer writerWg.Done()
		for i := 50; i < total; i++ {
			e.Put([]byte(fmt.Sprintf("/c/k%04d", i)), []byte("v"), 0)
			if i%7 == 0 {
				time.Sleep(time.Microsecond)
			}
		}
	}()

	ch, _, err := e.Watch(ctx, []byte("/c/"), WithPrefix(), WithStartRevision(1))
	if err != nil {
		t.Fatal(err)
	}

	seen := make(map[string]int)
	deadline := time.NewTimer(10 * time.Second)
	defer deadline.Stop()
	for len(seen) < total {
		select {
		case resp := <-ch:
			for _, ev := range resp.Events {
				seen[string(ev.Kv.Key)]++
			}
		case <-deadline.C:
			t.Fatalf("timed out with %d/%d unique events", len(seen), total)
		}
	}
	writerWg.Wait()

	if len(seen) != total {
		t.Fatalf("unique keys = %d, want %d", len(seen), total)
	}
	for key, count := range seen {
		if count != 1 {
			t.Fatalf("key %s delivered %d times, want 1", key, count)
		}
	}

	// Revisions on the channel must be non-decreasing.
	var prev int64
	drainAll := drain(ch, 300*time.Millisecond)
	for _, resp := range drainAll {
		if resp.Revision < prev {
			t.Fatalf("revision went backwards: %d after %d", resp.Revision, prev)
		}
		prev = resp.Revision
	}
}

func TestWatchExactMatchAndCancel(t *testing.T) {
	e := New()
	defer e.Close()

	ctx, cancel := context.WithCancel(context.Background())
	ch, _, err := e.Watch(ctx, []byte("exact"))
	if err != nil {
		t.Fatal(err)
	}
	drain(ch, 100*time.Millisecond)

	e.Put([]byte("exact"), []byte("1"), 0)
	e.Put([]byte("exact-child"), []byte("1"), 0)
	e.Put([]byte("exact"), []byte("2"), 0)

	resps := drain(ch, 300*time.Millisecond)
	if len(resps) != 2 {
		t.Fatalf("exact watch got %d responses, want 2: %v", len(resps), eventSummary(resps))
	}

	cancel()
	deadline := time.Now().Add(2 * time.Second)
	sawCanceled := false
	for time.Now().Before(deadline) {
		resp, ok := <-ch
		if !ok {
			sawCanceled = true
			break
		}
		if resp.Canceled {
			sawCanceled = true
			break
		}
	}
	if !sawCanceled {
		t.Fatal("watch did not terminate after context cancel")
	}
}

func TestWatchCompactionRejectionAndLiveCancel(t *testing.T) {
	e := New()
	defer e.Close()

	for i := 0; i < 5; i++ {
		e.Put([]byte("k"), []byte(fmt.Sprintf("v%d", i)), 0)
	}
	if _, err := e.Compact(3); err != nil {
		t.Fatal(err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	// startRevision at or below the watermark is rejected immediately.
	_, _, err := e.Watch(ctx, []byte("k"), WithStartRevision(3))
	var ce *CompactionError
	if !errors.As(err, &ce) || !errors.Is(err, ErrCompacted) {
		t.Fatalf("err = %v, want CompactionError wrapping ErrCompacted", err)
	}
	if ce.CompactRevision != 3 || ce.RequestedRevision != 3 {
		t.Fatalf("compaction error = %+v", ce)
	}

	// A start revision above the watermark still replays retained history.
	ch, _, err := e.Watch(ctx, []byte("k"), WithStartRevision(4))
	if err != nil {
		t.Fatal(err)
	}
	resps := drain(ch, 300*time.Millisecond)
	if len(resps) != 2 { // revisions 4 and 5
		t.Fatalf("post-compact replay = %d responses, want 2", len(resps))
	}
	for _, r := range resps {
		if r.Revision < 4 {
			t.Fatalf("replayed compacted revision %d", r.Revision)
		}
	}

	// Advancing the watermark past a live watcher cancels it with the marker.
	if _, err := e.Compact(5); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(2 * time.Second)
	gotMarker := false
	for time.Now().Before(deadline) {
		resp, ok := <-ch
		if !ok {
			break
		}
		if resp.Compacted != nil {
			gotMarker = true
			if resp.Compacted.CompactRevision != 5 {
				t.Fatalf("marker watermark = %d, want 5", resp.Compacted.CompactRevision)
			}
			break
		}
	}
	if !gotMarker {
		t.Fatal("live watcher was not cancelled by compaction")
	}
}
