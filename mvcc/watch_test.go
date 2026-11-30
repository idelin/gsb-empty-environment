package mvcc

import (
	"testing"
	"time"
)

func waitFrame(t *testing.T, ch <-chan *WatchResponse) *WatchResponse {
	t.Helper()
	select {
	case resp, ok := <-ch:
		if !ok {
			t.Fatalf("watch channel closed")
		}
		return resp
	case <-time.After(2 * time.Second):
		t.Fatalf("timed out waiting for watch frame")
		return nil
	}
}

// TestWatchSingleKeyReplayAndLive 验证从任意 startRev 回放并平滑切入实时流，
// 单事务事件严格按 (Main, Sub) 有序且不丢不重。
func TestWatchSingleKeyReplayAndLive(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	e.Put([]byte("s"), []byte("r1"), 0) // main 1
	e.Put([]byte("other"), []byte("noise"), 0)
	e.Put([]byte("s"), []byte("r2"), 0) // main 3
	e.Delete([]byte("s"))               // main 4
	e.Put([]byte("s"), []byte("r3"), 0) // main 5

	_, ch, err := e.Watch([]byte("s"), nil, 3)
	if err != nil {
		t.Fatalf("watch: %v", err)
	}
	if frame := waitFrame(t, ch); !frame.Created {
		t.Fatalf("first frame must be created: %+v", frame)
	}

	// 回放 main 3 PUT、main 4 DELETE、main 5 PUT。
	frame := waitFrame(t, ch)
	if len(frame.Events) != 1 || frame.Events[0].Type != EventTypePut ||
		string(frame.Events[0].Kv.Value) != "r2" {
		t.Fatalf("replay frame 1 mismatch: %+v", frame)
	}
	frame = waitFrame(t, ch)
	if len(frame.Events) != 1 || frame.Events[0].Type != EventTypeDelete ||
		frame.Events[0].PrevKv == nil || string(frame.Events[0].PrevKv.Value) != "r2" {
		t.Fatalf("replay delete frame mismatch: %+v", frame)
	}
	frame = waitFrame(t, ch)
	if len(frame.Events) != 1 || frame.Events[0].Type != EventTypePut ||
		string(frame.Events[0].Kv.Value) != "r3" {
		t.Fatalf("replay frame 3 mismatch: %+v", frame)
	}

	// 追平后写入，必须通过 synced 实时组收到且不与回放重复。
	e.Put([]byte("s"), []byte("r4"), 0) // main 6
	frame = waitFrame(t, ch)
	if frame.Canceled || len(frame.Events) != 1 ||
		string(frame.Events[0].Kv.Value) != "r4" || frame.Events[0].Rev.Main != 6 {
		t.Fatalf("live frame after catchup mismatch: %+v", frame)
	}

	// 无关键事件不应投递。
	e.Put([]byte("other"), []byte("noise2"), 0)
	select {
	case frame := <-ch:
		if !frame.Created {
			t.Fatalf("unexpected frame for out-of-range key: %+v", frame)
		}
	case <-time.After(60 * time.Millisecond):
	}
}

// TestWatchRangeCatchupSeamless 验证区间 Watch 的历史回放、单事务多事件
// 按 Sub 有序，以及追赶后无缝切换到实时流。
func TestWatchRangeCatchupSeamless(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	// main 1：区间外；main 2：区间内两个键同事务修改。
	e.Put([]byte("z-out"), []byte("x"), 0)
	if _, err := e.Txn(nil, []Op{
		NewPutOp([]byte("p1"), []byte("old1"), 0),
		NewPutOp([]byte("p2"), []byte("old2"), 0),
	}, nil); err != nil {
		t.Fatalf("seed txn: %v", err)
	}

	_, ch, err := e.Watch([]byte("p1"), []byte("p9"), 2)
	if err != nil {
		t.Fatalf("range watch: %v", err)
	}
	if frame := waitFrame(t, ch); !frame.Created {
		t.Fatalf("created frame: %+v", frame)
	}

	// 先消费回放 main 2 的两个事件，Sub 必须严格 1、2 且在同一帧。
	frame := waitFrame(t, ch)
	if frame.Header.Revision != 2 || len(frame.Events) != 2 {
		t.Fatalf("replay txn frame mismatch: %+v", frame)
	}
	for i, ev := range frame.Events {
		if ev.Rev.Main != 2 || ev.Rev.Sub != int64(i+1) {
			t.Fatalf("replay event order broken: %+v", ev)
		}
	}

	// 回放追平期间持续制造实时事务，验证不丢不重。
	for i := 0; i < 5; i++ {
		e.Put([]byte("p1"), []byte("live-"+itoa(i)), 0)
	}
	var liveMains []int64
	deadline := time.After(3 * time.Second)
	for len(liveMains) < 5 {
		select {
		case frame := <-ch:
			if frame.Canceled {
				t.Fatalf("watcher unexpectedly canceled: %+v", frame)
			}
			for _, ev := range frame.Events {
				liveMains = append(liveMains, ev.Rev.Main)
			}
		case <-deadline:
			t.Fatalf("did not receive all live events, got %v", liveMains)
		}
	}
	// main 3..7 严格递增、无重复。
	for i, m := range liveMains {
		if m != int64(3+i) {
			t.Fatalf("live event sequence broken at %d: %v", i, liveMains)
		}
	}

	// 区间外键不触发事件。
	e.Put([]byte("z-out"), []byte("y"), 0)
	select {
	case frame := <-ch:
		t.Fatalf("out-of-range event delivered: %+v", frame)
	case <-time.After(60 * time.Millisecond):
	}
}

// TestWatchFromCurrentOnlyReceivesNew 验证 startRev=0 只收实时新事件。
func TestWatchFromCurrentOnlyReceivesNew(t *testing.T) {
	e := NewEngine()
	defer e.Close()
	e.Put([]byte("n"), []byte("history"), 0)

	_, ch, err := e.Watch([]byte("n"), nil, 0)
	if err != nil {
		t.Fatalf("watch: %v", err)
	}
	if frame := waitFrame(t, ch); !frame.Created {
		t.Fatalf("created frame: %+v", frame)
	}
	e.Put([]byte("n"), []byte("future"), 0)
	frame := waitFrame(t, ch)
	if len(frame.Events) != 1 || string(frame.Events[0].Kv.Value) != "future" {
		t.Fatalf("should only receive new event: %+v", frame)
	}
}
