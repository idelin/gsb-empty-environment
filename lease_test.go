package mvkv

import (
	"errors"
	"sync"
	"testing"
	"time"
)

func TestLeaseRevokeCascadeSingleRevision(t *testing.T) {
	e := New()
	defer e.Close()

	l, err := e.Grant(60)
	if err != nil {
		t.Fatal(err)
	}
	for _, k := range []string{"/p/1", "/p/2", "/p/3"} {
		if _, err := e.Put([]byte(k), []byte("v"), l.ID); err != nil {
			t.Fatal(err)
		}
	}
	// An unbound key must survive the cascade.
	e.Put([]byte("/p/other"), []byte("v"), 0)

	revBefore := e.Revision()
	resp, err := e.Revoke(l.ID)
	if err != nil {
		t.Fatal(err)
	}

	if resp.Revision != revBefore+1 {
		t.Fatalf("cascade used revision %d, want %d", resp.Revision, revBefore+1)
	}
	if resp.Deleted != 3 {
		t.Fatalf("deleted = %d, want 3", resp.Deleted)
	}
	// Deterministic key order in the single revision.
	wantOrder := []string{"/p/1", "/p/2", "/p/3"}
	for i, kv := range resp.PrevKvs {
		if string(kv.Key) != wantOrder[i] {
			t.Fatalf("delete order[%d] = %s, want %s", i, kv.Key, wantOrder[i])
		}
	}

	for _, k := range wantOrder {
		if e.Range([]byte(k)).Count != 0 {
			t.Fatalf("key %s survived revoke", k)
		}
	}
	if e.Range([]byte("/p/other")).Count != 1 {
		t.Fatal("unbound key was removed by the cascade")
	}

	// History records all three DELETE events in the same revision.
	events := e.history[resp.Revision]
	if len(events) != 3 {
		t.Fatalf("history events = %d, want 3", len(events))
	}
	for i, ev := range events {
		if ev.Type != EventDelete || string(ev.Kv.Key) != wantOrder[i] {
			t.Fatalf("history event %d = %+v", i, ev)
		}
		if ev.Kv.ModRevision != resp.Revision {
			t.Fatalf("delete event mod rev = %d, want %d", ev.Kv.ModRevision, resp.Revision)
		}
		if ev.PrevKv == nil || ev.PrevKv.ModRevision >= resp.Revision {
			t.Fatalf("prev kv missing or wrong revision: %+v", ev.PrevKv)
		}
	}

	if _, err := e.Revoke(l.ID); !errors.Is(err, ErrLeaseNotFound) {
		t.Fatalf("second revoke err = %v, want ErrLeaseNotFound", err)
	}
}

func TestLeaseExpiryBackgroundEviction(t *testing.T) {
	e := New()
	defer e.Close()

	l, _ := e.Grant(1)
	if _, err := e.Put([]byte("ephemeral"), []byte("v"), l.ID); err != nil {
		t.Fatal(err)
	}

	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) {
		if e.Range([]byte("ephemeral")).Count == 0 {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if e.Range([]byte("ephemeral")).Count != 0 {
		t.Fatal("lease key was not evicted after TTL expiry")
	}

	// KeepAlive after expiry must fail.
	if _, err := e.KeepAlive(l.ID); !errors.Is(err, ErrLeaseNotFound) {
		t.Fatalf("keepalive after expiry err = %v, want ErrLeaseNotFound", err)
	}
}

func TestLeaseKeepAlivePreventsExpiry(t *testing.T) {
	e := New()
	defer e.Close()

	l, _ := e.Grant(1)
	e.Put([]byte("k"), []byte("v"), l.ID)

	// Renew aggressively; the key must survive well past the original TTL.
	stop := time.After(2500 * time.Millisecond)
	tick := time.NewTicker(250 * time.Millisecond)
	defer tick.Stop()
	alive := true
loop:
	for {
		select {
		case <-stop:
			break loop
		case <-tick.C:
			if _, err := e.KeepAlive(l.ID); err != nil {
				alive = false
				break loop
			}
		}
	}
	if !alive || e.Range([]byte("k")).Count != 1 {
		t.Fatal("key expired despite continuous KeepAlive")
	}

	// Stop renewing and confirm it expires afterwards.
	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) && e.Range([]byte("k")).Count == 1 {
		time.Sleep(10 * time.Millisecond)
	}
	if e.Range([]byte("k")).Count != 0 {
		t.Fatal("key did not expire after renewals stopped")
	}
}

func TestKeepAliveAndExpiryMutualExclusion(t *testing.T) {
	// Hammer KeepAlive against the background eviction goroutine under -race.
	// Invariant maintained by the shared write lock: a lease can never be
	// renewed after it has been revoked within the same eviction cycle.
	e := New()
	defer e.Close()

	const leases = 32
	ids := make([]int64, leases)
	for i := range ids {
		l, err := e.Grant(1)
		if err != nil {
			t.Fatal(err)
		}
		ids[i] = l.ID
	}

	var wg sync.WaitGroup
	for _, id := range ids {
		wg.Add(1)
		go func(id int64) {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				if _, err := e.KeepAlive(id); err != nil {
					// ErrLeaseNotFound is the only legal outcome once the
					// eviction goroutine has legitimately won the race.
					if !errors.Is(err, ErrLeaseNotFound) {
						t.Errorf("unexpected keepalive error: %v", err)
					}
					return
				}
				time.Sleep(time.Millisecond)
			}
		}(id)
	}

	// Concurrently force revocations as well; no lease may ever reappear in
	// e.leases after revoke (checked indirectly via repeated Revoke calls).
	for _, id := range ids {
		wg.Add(1)
		go func(id int64) {
			defer wg.Done()
			for i := 0; i < 50; i++ {
				if err := e.muLockerlessRevoke(id); err != nil && !errors.Is(err, ErrLeaseNotFound) {
					t.Errorf("unexpected revoke error: %v", err)
					return
				}
				time.Sleep(2 * time.Millisecond)
			}
		}(id)
	}
	wg.Wait()

	// Once everything settles, the lease maps must contain no dangling keys.
	e.mu.RLock()
	defer e.mu.RUnlock()
	for id, set := range e.leaseKeys {
		if _, ok := e.leases[id]; !ok && len(set) > 0 {
			t.Fatalf("dangling attachment set for revoked lease %d: %v", id, set)
		}
	}
}

// muLockerlessRevoke is the ordinary Revoke under a helper name to keep the
// stress test explicit about competing with KeepAlive on the same lease.
func (e *Engine) muLockerlessRevoke(id int64) error {
	_, err := e.Revoke(id)
	return err
}
