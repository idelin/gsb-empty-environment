package mvcc

import (
	"fmt"
	"testing"
	"time"
)

func recvResponse(t *testing.T, ch <-chan WatchResponse) WatchResponse {
	t.Helper()
	select {
	case resp := <-ch:
		return resp
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for watch response")
		return WatchResponse{}
	}
}

func expectNoResponse(t *testing.T, ch <-chan WatchResponse) {
	t.Helper()
	select {
	case resp := <-ch:
		t.Fatalf("unexpected response: %+v", resp)
	case <-time.After(100 * time.Millisecond):
	}
}

func TestWatchCatchUpThenLive(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	for i := 0; i < 5; i++ {
		if _, err := ws.Put([]byte(fmt.Sprintf("/k/%d", i)), []byte("v"), NoLease); err != nil {
			t.Fatal(err)
		}
	}

	stream := ws.NewWatchStream()
	defer stream.Close()
	id := stream.Watch([]byte("/k/"), WithPrefix(), WithStartRevision(1))

	resp := recvResponse(t, stream.Chan())
	if !resp.Created || resp.WatchID != id {
		t.Fatalf("expected created response, got %+v", resp)
	}
	// historical replay from the unsynced phase: events may arrive batched
	// in a single response, so collect the event stream.
	next := int64(1)
	for next <= 5 {
		resp = recvResponse(t, stream.Chan())
		for _, ev := range resp.Events {
			if ev.Kv.ModRevision != next {
				t.Fatalf("event rev=%d, want %d", ev.Kv.ModRevision, next)
			}
			if string(ev.Kv.Key) != fmt.Sprintf("/k/%d", next-1) {
				t.Fatalf("event key=%s", ev.Kv.Key)
			}
			next++
		}
	}
	// live events after the watcher graduated to synced
	if _, err := ws.Put([]byte("/k/5"), []byte("v"), NoLease); err != nil {
		t.Fatal(err)
	}
	resp = recvResponse(t, stream.Chan())
	if len(resp.Events) != 1 || resp.Events[0].Kv.ModRevision != 6 {
		t.Fatalf("live event: %+v", resp)
	}
	expectNoResponse(t, stream.Chan())
}

func TestWatchConcurrentNoLossNoDupOrdered(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	const total = 200
	// 50 historical writes before the watch starts
	for i := 0; i < 50; i++ {
		if _, err := ws.Put([]byte(fmt.Sprintf("/k/%03d", i)), []byte("v"), NoLease); err != nil {
			t.Fatal(err)
		}
	}

	stream := ws.NewWatchStream()
	defer stream.Close()

	// concurrent writer keeps producing while the watcher catches up
	done := make(chan struct{})
	go func() {
		defer close(done)
		for i := 50; i < total; i++ {
			ws.Put([]byte(fmt.Sprintf("/k/%03d", i)), []byte("v"), NoLease)
			time.Sleep(50 * time.Microsecond)
		}
	}()

	stream.Watch([]byte("/k/"), WithPrefix(), WithStartRevision(1))
	resp := recvResponse(t, stream.Chan())
	if !resp.Created {
		t.Fatalf("expected created response, got %+v", resp)
	}

	seen := make(map[int64]int)
	next := int64(1)
	for next <= total {
		resp = recvResponse(t, stream.Chan())
		if resp.Canceled {
			t.Fatalf("watcher canceled unexpectedly: %+v", resp)
		}
		for _, ev := range resp.Events {
			seen[ev.Kv.ModRevision]++
			if ev.Kv.ModRevision != next {
				t.Fatalf("out of order: got rev %d, want %d", ev.Kv.ModRevision, next)
			}
			next++
		}
	}
	<-done
	for rev, count := range seen {
		if count != 1 {
			t.Fatalf("rev %d delivered %d times", rev, count)
		}
	}
	expectNoResponse(t, stream.Chan())
}

func TestWatchTxnEventsShareMainInOrder(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("/t/"), WithPrefix(), WithStartRevision(1))
	recvResponse(t, stream.Chan()) // created

	_, err := ws.Txn().
		If(CompareVersion([]byte("/t/a"), CmpEqual, 0)).
		Then(
			OpPut([]byte("/t/a"), []byte("1")),
			OpPut([]byte("/t/b"), []byte("2")),
			OpDelete([]byte("/t/a")),
		).
		Commit()
	if err != nil {
		t.Fatal(err)
	}

	resp := recvResponse(t, stream.Chan())
	if len(resp.Events) != 3 {
		t.Fatalf("txn should emit 3 events in one response, got %d", len(resp.Events))
	}
	for i, ev := range resp.Events {
		if ev.Kv.ModRevision != 1 {
			t.Fatalf("event %d main rev=%d, want shared main 1", i, ev.Kv.ModRevision)
		}
	}
	if resp.Events[0].Type != PUT || resp.Events[1].Type != PUT || resp.Events[2].Type != DELETE {
		t.Fatalf("events out of statement order: %v", resp.Events)
	}
	// sub revisions are assigned 0,1,2 in statement order
	for sub := int64(0); sub < 3; sub++ {
		if _, ok := ws.Store.data[Revision{1, sub}]; !ok {
			t.Fatalf("missing revision {1,%d}", sub)
		}
	}
}

func TestWatchCompactedOnCreate(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	for i := 0; i < 3; i++ {
		if _, err := ws.Put([]byte(fmt.Sprintf("k%d", i)), []byte("v"), NoLease); err != nil {
			t.Fatal(err)
		}
	}
	if err := ws.Compact(2); err != nil {
		t.Fatal(err)
	}

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("k"), WithPrefix(), WithStartRevision(1))
	resp := recvResponse(t, stream.Chan())
	if !resp.Canceled || !resp.Compacted || resp.CompactRevision != 2 {
		t.Fatalf("expected compaction cancel, got %+v", resp)
	}
}

func TestWatchLaggingUnsyncedCanceledOnCompact(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	for i := 0; i < 5; i++ {
		if _, err := ws.Put([]byte(fmt.Sprintf("/k/%d", i)), []byte("v"), NoLease); err != nil {
			t.Fatal(err)
		}
	}

	// inject a watcher that is still unsynced and lagging at rev 2
	w := &watcher{
		id:     99,
		key:    []byte("/k/"),
		end:    GetPrefixRangeEnd([]byte("/k/")),
		minRev: 2,
		ch:     make(chan WatchResponse, 16),
		done:   make(chan struct{}),
	}
	ws.mu.Lock()
	ws.unsynced.add(w)
	ws.mu.Unlock()

	if err := ws.Compact(4); err != nil {
		t.Fatal(err)
	}
	select {
	case resp := <-w.ch:
		if !resp.Canceled || !resp.Compacted || resp.CompactRevision != 4 {
			t.Fatalf("expected compaction cancel with rev 4, got %+v", resp)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("lagging unsynced watcher was not canceled")
	}
	if ws.unsynced.size() != 0 {
		t.Fatal("canceled watcher should be removed from the unsynced group")
	}
}

func TestWatchPrevKV(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	if _, err := ws.Put([]byte("k"), []byte("a"), NoLease); err != nil { // 1
		t.Fatal(err)
	}
	if _, err := ws.Put([]byte("k"), []byte("b"), NoLease); err != nil { // 2
		t.Fatal(err)
	}
	if _, _, err := ws.DeleteRange([]byte("k"), nil); err != nil { // 3
		t.Fatal(err)
	}

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("k"), WithStartRevision(1), WithPrevKV())
	recvResponse(t, stream.Chan()) // created

	resp := recvResponse(t, stream.Chan())
	if len(resp.Events) != 3 {
		t.Fatalf("expected 3 events in one replay, got %d", len(resp.Events))
	}
	put1, put2, del := resp.Events[0], resp.Events[1], resp.Events[2]
	if put1.PrevKv != nil {
		t.Fatalf("create event should have no PrevKv")
	}
	if put2.PrevKv == nil || string(put2.PrevKv.Value) != "a" {
		t.Fatalf("update event PrevKv=%+v, want value a", put2.PrevKv)
	}
	if del.Type != DELETE || del.PrevKv == nil || string(del.PrevKv.Value) != "b" {
		t.Fatalf("delete event PrevKv=%+v, want value b", del.PrevKv)
	}
}

func TestWatchWithoutPrevKVStripsOldValues(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	if _, err := ws.Put([]byte("k"), []byte("a"), NoLease); err != nil {
		t.Fatal(err)
	}

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("k"))
	recvResponse(t, stream.Chan()) // created

	if _, err := ws.Put([]byte("k"), []byte("b"), NoLease); err != nil {
		t.Fatal(err)
	}
	resp := recvResponse(t, stream.Chan())
	if len(resp.Events) != 1 || resp.Events[0].PrevKv != nil {
		t.Fatalf("PrevKv should be stripped without WithPrevKV: %+v", resp.Events)
	}
}

func TestWatchRangeFiltering(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("/k/b"), WithRange([]byte("/k/d")))
	recvResponse(t, stream.Chan()) // created

	for _, k := range []string{"/k/a", "/k/b", "/k/c", "/k/e"} {
		if _, err := ws.Put([]byte(k), []byte("v"), NoLease); err != nil {
			t.Fatal(err)
		}
	}
	resp := recvResponse(t, stream.Chan())
	if len(resp.Events) != 1 || string(resp.Events[0].Kv.Key) != "/k/b" {
		t.Fatalf("expected only /k/b, got %+v", resp.Events)
	}
	resp = recvResponse(t, stream.Chan())
	if len(resp.Events) != 1 || string(resp.Events[0].Kv.Key) != "/k/c" {
		t.Fatalf("expected only /k/c, got %+v", resp.Events)
	}
	expectNoResponse(t, stream.Chan())
}

func TestWatchProgressNotify(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	if _, err := ws.Put([]byte("k"), []byte("v"), NoLease); err != nil {
		t.Fatal(err)
	}

	stream := ws.NewWatchStream()
	defer stream.Close()
	id := stream.Watch([]byte("k"), WithProgressNotify())
	recvResponse(t, stream.Chan()) // created

	if err := stream.RequestProgress(id); err != nil {
		t.Fatal(err)
	}
	resp := recvResponse(t, stream.Chan())
	if resp.Canceled || len(resp.Events) != 0 || resp.Revision != 1 {
		t.Fatalf("progress response: %+v", resp)
	}
	if err := stream.RequestProgress(WatchID(12345)); err != ErrWatcherNotFound {
		t.Fatalf("expected ErrWatcherNotFound, got %v", err)
	}
}

func TestWatchCancel(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	stream := ws.NewWatchStream()
	defer stream.Close()
	id := stream.Watch([]byte("k"))
	recvResponse(t, stream.Chan()) // created

	if err := stream.Cancel(id); err != nil {
		t.Fatal(err)
	}
	if err := stream.Cancel(id); err != ErrWatcherNotFound {
		t.Fatalf("expected ErrWatcherNotFound, got %v", err)
	}
	if _, err := ws.Put([]byte("k"), []byte("v"), NoLease); err != nil {
		t.Fatal(err)
	}
	expectNoResponse(t, stream.Chan())
}
