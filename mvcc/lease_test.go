package mvcc

import (
	"testing"
	"time"
)

// TestLeaseExpiryCascadeDelete 验证 TTL 到期触发原子级联删除并产生 DELETE 事件。
func TestLeaseExpiryCascadeDelete(t *testing.T) {
	e := newEngine(20 * time.Millisecond)
	defer e.Close()

	lease, err := e.GrantLease(1)
	if err != nil {
		t.Fatalf("grant lease: %v", err)
	}

	_, ch, err := e.Watch([]byte("lease-1"), []byte("lease-9"), 0)
	if err != nil {
		t.Fatalf("watch: %v", err)
	}
	if frame := waitFrame(t, ch); !frame.Created {
		t.Fatalf("created frame: %+v", frame)
	}

	if _, err := e.Put([]byte("lease-1"), []byte("a"), lease.ID); err != nil {
		t.Fatalf("put lease-1: %v", err)
	}
	if _, err := e.Put([]byte("lease-2"), []byte("b"), lease.ID); err != nil {
		t.Fatalf("put lease-2: %v", err)
	}
	// 无租约键作为对照组。
	if _, err := e.Put([]byte("lease-9"), []byte("keep"), 0); err != nil {
		t.Fatalf("put control key: %v", err)
	}
	if got := len(lease.Keys()); got != 2 {
		t.Fatalf("lease should bind 2 keys, got %d", got)
	}

	// 先消费两个 PUT 实时事件。
	for i := 0; i < 2; i++ {
		frame := waitFrame(t, ch)
		if len(frame.Events) != 1 || frame.Events[0].Type != EventTypePut {
			t.Fatalf("expect put event, got %+v", frame)
		}
	}

	deadline := time.Now().Add(3 * time.Second)
	var deletes []*Event
	for time.Now().Before(deadline) && len(deletes) < 2 {
		select {
		case frame, ok := <-ch:
			if !ok {
				t.Fatalf("watch channel closed")
			}
			if frame.Canceled {
				t.Fatalf("watcher should not be canceled: %+v", frame)
			}
			for _, ev := range frame.Events {
				if ev.Type == EventTypeDelete {
					deletes = append(deletes, ev)
				}
			}
		case <-time.After(100 * time.Millisecond):
		}
	}
	if len(deletes) != 2 {
		t.Fatalf("want 2 cascade delete events, got %d", len(deletes))
	}
	// 同一租约的级联删除在一个事务中完成：共享 Main、Sub 递增。
	mainRev := deletes[0].Rev.Main
	if deletes[1].Rev.Main != mainRev {
		t.Fatalf("cascade deletes must share main rev: %+v %+v", deletes[0].Rev, deletes[1].Rev)
	}
	if deletes[0].Rev.Sub == deletes[1].Rev.Sub {
		t.Fatalf("cascade deletes need distinct sub revs")
	}

	for _, key := range []string{"lease-1", "lease-2"} {
		if r, _ := e.Range([]byte(key), nil, 0); r.Count != 0 {
			t.Fatalf("%s should be cascade-deleted", key)
		}
	}
	if r, _ := e.Range([]byte("lease-9"), nil, 0); r.Count != 1 {
		t.Fatalf("control key must survive lease expiry")
	}
	if e.leases.exists(lease.ID) {
		t.Fatalf("expired lease must be removed")
	}
}

// TestLeaseRevokeAndKeepAlive 验证主动回收与续租语义。
func TestLeaseRevokeAndKeepAlive(t *testing.T) {
	e := newEngine(20 * time.Millisecond)
	defer e.Close()

	lease, err := e.GrantLease(60)
	if err != nil {
		t.Fatalf("grant: %v", err)
	}
	e.Put([]byte("k1"), []byte("v"), lease.ID)
	e.Put([]byte("k2"), []byte("v"), lease.ID)

	if _, err := e.KeepAlive(lease.ID); err != nil {
		t.Fatalf("keepalive: %v", err)
	}
	if lease.Remaining() <= 0 {
		t.Fatalf("lease should remain alive after keepalive")
	}

	deleted, err := e.RevokeLease(lease.ID)
	if err != nil || deleted != 2 {
		t.Fatalf("revoke: deleted=%d err=%v", deleted, err)
	}
	for _, key := range []string{"k1", "k2"} {
		if r, _ := e.Range([]byte(key), nil, 0); r.Count != 0 {
			t.Fatalf("%s should be deleted after revoke", key)
		}
	}
	if _, err := e.RevokeLease(lease.ID); err != ErrLeaseNotFound {
		t.Fatalf("double revoke should return ErrLeaseNotFound, got %v", err)
	}
	if _, err := e.Put([]byte("x"), []byte("y"), lease.ID); err != ErrLeaseNotFound {
		t.Fatalf("put with missing lease should fail, got %v", err)
	}
	if _, err := e.GrantLease(0); err != ErrInvalidTTL {
		t.Fatalf("invalid ttl should fail, got %v", err)
	}
}
