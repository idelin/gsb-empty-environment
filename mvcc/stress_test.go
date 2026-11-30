package mvcc

import (
	"sync"
	"testing"
	"time"
)

// TestConcurrentStress 并发写入、Watch、压缩与租约操作，验证无死锁、无数据竞争，
// 且每个 Watcher 收到的事件 (Main, Sub) 严格单调。
func TestConcurrentStress(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	const watchers = 8
	chs := make([]<-chan *WatchResponse, watchers)
	ids := make([]WatchID, watchers)
	for i := 0; i < watchers; i++ {
		id, ch, err := e.Watch([]byte("k"), []byte("kz"), 1)
		if err != nil {
			t.Fatalf("watch %d: %v", i, err)
		}
		ids[i], chs[i] = id, ch
	}

	var wg sync.WaitGroup
	stop := make(chan struct{})

	for w := 0; w < 4; w++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			for i := 0; ; i++ {
				select {
				case <-stop:
					return
				default:
				}
				_, _ = e.Put([]byte("k-"+itoa(worker%4)), []byte(itoa(i)), 0)
			}
		}(w)
	}

	wg.Add(1)
	go func() {
		defer wg.Done()
		ticker := time.NewTicker(time.Millisecond * 5)
		defer ticker.Stop()
		for {
			select {
			case <-stop:
				return
			case <-ticker.C:
				cur := e.CurrentRevision()
				compactTo := cur - 2
				if compactTo > e.CompactRevision() {
					_, _ = e.Compact(compactTo)
				}
			}
		}
	}()

	wg.Add(1)
	go func() {
		defer wg.Done()
		for {
			select {
			case <-stop:
				return
			default:
			}
			lease, err := e.GrantLease(1)
			if err != nil {
				return
			}
			_, _ = e.Put([]byte("leased"), []byte("v"), lease.ID)
			time.Sleep(time.Millisecond * 2)
		}
	}()

	// 消费侧：校验每个 Watcher 的事件版本严格单调（不重不乱序）。
	var consumerWg sync.WaitGroup
	for i := 0; i < watchers; i++ {
		consumerWg.Add(1)
		go func(ch <-chan *WatchResponse) {
			defer consumerWg.Done()
			last := Revision{}
			for {
				select {
				case <-stop:
					return
				case resp, ok := <-ch:
					if !ok {
						// 被压缩取消是合法终态。
						return
					}
					if resp.Canceled || resp.Created {
						continue
					}
					for _, ev := range resp.Events {
						if !ev.Rev.GreaterThan(last) {
							t.Errorf("non-monotonic event: last=%+v rev=%+v", last, ev.Rev)
							return
						}
						last = ev.Rev
					}
				}
			}
		}(chs[i])
	}

	time.Sleep(400 * time.Millisecond)
	close(stop)
	wg.Wait()

	// 给消费者一个排空窗口，然后取消残留 Watcher。
	time.Sleep(50 * time.Millisecond)
	for _, id := range ids {
		e.CancelWatch(id)
	}
	consumerWg.Wait()

	resp, err := e.Range([]byte("k-0"), nil, 0)
	if err != nil {
		t.Fatalf("final range: %v", err)
	}
	if resp.Count > 1 {
		t.Fatalf("range invariant broken: count=%d", resp.Count)
	}
}
