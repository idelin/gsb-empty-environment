package mvcc

import (
	"errors"
	"testing"
	"time"
)

// TestCompactHistoryAndReclaim 验证压缩保留最新有效值、回收历史与墓碑。
func TestCompactHistoryAndReclaim(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	// main 1,2,3：a 的三代修改。
	e.Put([]byte("a"), []byte("a1"), 0)
	e.Put([]byte("a"), []byte("a2"), 0)
	e.Put([]byte("a"), []byte("a3"), 0)
	// main 4：b 创建后删除，留下过期墓碑。
	e.Put([]byte("b"), []byte("b1"), 0)
	e.Delete([]byte("b"))
	// main 6：a 删除；main 7：a 重建（新 Generation）。
	e.Delete([]byte("a"))
	e.Put([]byte("a"), []byte("a4"), 0)

	if e.CurrentRevision() != 7 {
		t.Fatalf("current rev = %d, want 7", e.CurrentRevision())
	}

	if _, err := e.Compact(5); err != nil {
		t.Fatalf("compact(5): %v", err)
	}
	if e.CompactRevision() != 5 {
		t.Fatalf("compact rev = %d", e.CompactRevision())
	}

	// b 的墓碑随代过期被回收，b 彻底不可见。
	if r, _ := e.Range([]byte("b"), nil, 0); r.Count != 0 {
		t.Fatalf("b should be fully gone after compaction")
	}
	// 存活键的最新快照仍可读。
	checkKv(t, e, "a", 0, "a4", 7, 7, 1)

	// 被压缩的历史版本读返回 ErrCompacted。
	if _, err := e.Range([]byte("a"), nil, 3); !errors.Is(err, ErrCompacted) {
		t.Fatalf("want ErrCompacted, got %v", err)
	}

	// 压缩到 5 时 a 的旧墓碑（main 6）尚未到期：保留 rev3、墓碑 rev6、新代 rev7。
	e.mu.RLock()
	var remain []Revision
	for r := range e.backend {
		remain = append(remain, r)
	}
	e.mu.RUnlock()
	if len(remain) != 3 {
		t.Fatalf("backend should keep 3 records after compact(5), got %d: %+v", len(remain), remain)
	}

	// 再压缩到 7：a 的旧代（含墓碑）整代过期，只保留当前代 rev7。
	if _, err := e.Compact(7); err != nil {
		t.Fatalf("compact(7): %v", err)
	}
	e.mu.RLock()
	remain = remain[:0]
	for r := range e.backend {
		remain = append(remain, r)
	}
	e.mu.RUnlock()
	if len(remain) != 1 || remain[0].Main != 7 {
		t.Fatalf("backend should keep exactly rev7, got %+v", remain)
	}
	if remain[0].Main != 7 {
		t.Fatalf("surviving record = %+v, want main 7", remain[0])
	}

	// 压缩后继续写入，索引/后端正常工作。
	e.Put([]byte("a"), []byte("a5"), 0)
	checkKv(t, e, "a", 0, "a5", 7, 8, 2)
}

// TestCompactCancelsLaggingWatchers 验证压缩立即取消滞后 Watcher，
// 同时不影响已经追平的实时 Watcher。
func TestCompactCancelsLaggingWatchers(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	for i := 0; i < 5; i++ {
		if _, err := e.Put([]byte("w"), []byte(itoa(i)), 0); err != nil {
			t.Fatalf("put: %v", err)
		}
	}

	laggingID, laggingCh, err := e.Watch([]byte("w"), nil, 2)
	if err != nil {
		t.Fatalf("watch lagging: %v", err)
	}
	if r := waitFrame(t, laggingCh); !r.Created {
		t.Fatalf("want created frame")
	}

	liveID, liveCh, err := e.Watch([]byte("w"), nil, 0)
	if err != nil {
		t.Fatalf("watch live: %v", err)
	}
	if r := waitFrame(t, liveCh); !r.Created {
		t.Fatalf("want created frame")
	}

	if _, err := e.Compact(4); err != nil {
		t.Fatalf("compact: %v", err)
	}

	var canceled *WatchResponse
	deadline := time.Now()
	for {
		select {
		case frame, ok := <-laggingCh:
			if !ok {
				t.Fatalf("lagging watcher channel closed without cancel frame")
			}
			if frame.Canceled {
				canceled = frame
			}
		case <-time.After(2 * time.Second):
			t.Fatalf("did not receive compacted cancel frame")
		}
		if canceled != nil {
			break
		}
		if time.Since(deadline) > 2*time.Second {
			t.Fatalf("timed out waiting for cancel")
		}
	}
	if !canceled.Canceled || canceled.CompactRevision != 4 || canceled.WatchID != laggingID {
		t.Fatalf("lagging watcher must be canceled with compact rev: %+v", canceled)
	}
	if _, ok := <-laggingCh; ok {
		t.Fatalf("lagging watcher channel must be closed after cancel")
	}

	// 实时 Watcher 不被取消，继续收到新事件。
	if _, err := e.Put([]byte("w"), []byte("after"), 0); err != nil {
		t.Fatalf("put after compact: %v", err)
	}
	resp := waitFrame(t, liveCh)
	if resp.Canceled || len(resp.Events) != 1 || string(resp.Events[0].Kv.Value) != "after" {
		t.Fatalf("live watcher should keep working: %+v", resp)
	}
	if !e.CancelWatch(liveID) {
		t.Fatalf("cancel live watcher failed")
	}
}

// TestWatchAtCompactedStart 验证在压缩水位之下直接创建 Watch 立即收到取消帧。
func TestWatchAtCompactedStart(t *testing.T) {
	e := NewEngine()
	defer e.Close()
	for i := 0; i < 4; i++ {
		e.Put([]byte("x"), []byte("v"), 0)
	}
	if _, err := e.Compact(3); err != nil {
		t.Fatalf("compact: %v", err)
	}
	_, ch, err := e.Watch([]byte("x"), nil, 2)
	if err != nil {
		t.Fatalf("watch: %v", err)
	}
	resp := waitFrame(t, ch)
	if !resp.Canceled || resp.CompactRevision != 3 {
		t.Fatalf("want immediate compacted cancel, got %+v", resp)
	}
}
