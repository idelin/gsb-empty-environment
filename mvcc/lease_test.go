package mvcc

import (
	"testing"
	"time"
)

func TestLeaseRevokeCascadeSharedMainRevision(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	stream := ws.NewWatchStream()
	defer stream.Close()
	stream.Watch([]byte("/l/"), WithPrefix(), WithStartRevision(1))
	recvResponse(t, stream.Chan()) // created

	lid := ws.Store.GrantLease(time.Minute)
	if _, err := ws.Put([]byte("/l/a"), []byte("1"), lid); err != nil {
		t.Fatal(err)
	}
	if _, err := ws.Put([]byte("/l/b"), []byte("2"), lid); err != nil {
		t.Fatal(err)
	}
	if _, err := ws.Put([]byte("/l/c"), []byte("3"), NoLease); err != nil {
		t.Fatal(err)
	}
	// drain the three put events
	for i := 0; i < 3; i++ {
		recvResponse(t, stream.Chan())
	}

	rev, err := ws.RevokeLease(lid)
	if err != nil {
		t.Fatal(err)
	}

	// collect the cascade deletes: one batch, one shared main revision
	var deletes []Event
	for len(deletes) < 2 {
		resp := recvResponse(t, stream.Chan())
		for _, ev := range resp.Events {
			if ev.Type != DELETE {
				t.Fatalf("expected DELETE, got %v", ev.Type)
			}
			if ev.Kv.ModRevision != rev {
				t.Fatalf("delete rev=%d, want shared main %d", ev.Kv.ModRevision, rev)
			}
			deletes = append(deletes, ev)
		}
	}
	if string(deletes[0].Kv.Key) != "/l/a" || string(deletes[1].Kv.Key) != "/l/b" {
		t.Fatalf("cascade order: %s, %s", deletes[0].Kv.Key, deletes[1].Kv.Key)
	}
	// sub revisions are distinct and ordered within the shared main revision
	if _, ok := ws.Store.data[Revision{rev, 0}]; !ok {
		t.Fatalf("missing tombstone revision {%d,0}", rev)
	}
	if _, ok := ws.Store.data[Revision{rev, 1}]; !ok {
		t.Fatalf("missing tombstone revision {%d,1}", rev)
	}

	resp, err := ws.Store.Range([]byte("/l/"), GetPrefixRangeEnd([]byte("/l/")), 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if resp.Count != 1 || string(resp.Kvs[0].Key) != "/l/c" {
		t.Fatalf("only the lease-free key may survive: %+v", resp)
	}
	if _, err := ws.RevokeLease(lid); err != ErrLeaseNotFound {
		t.Fatalf("re-revoke should be ErrLeaseNotFound, got %v", err)
	}
}

func TestLeaseAutoExpiryCascade(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	lid := ws.Store.GrantLease(200 * time.Millisecond)
	if _, err := ws.Put([]byte("/e/a"), []byte("1"), lid); err != nil {
		t.Fatal(err)
	}
	if _, err := ws.Put([]byte("/e/b"), []byte("2"), lid); err != nil {
		t.Fatal(err)
	}

	deadline := time.Now().Add(5 * time.Second)
	for {
		resp, err := ws.Store.Range([]byte("/e/"), GetPrefixRangeEnd([]byte("/e/")), 0, 0)
		if err != nil {
			t.Fatal(err)
		}
		if resp.Count == 0 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("lease keys were not expired in time")
		}
		time.Sleep(50 * time.Millisecond)
	}
}

func TestLeaseKeepAlive(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	lid := ws.Store.GrantLease(300 * time.Millisecond)
	if _, err := ws.Put([]byte("/k/a"), []byte("1"), lid); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		time.Sleep(150 * time.Millisecond)
		if err := ws.Store.KeepAliveLease(lid); err != nil {
			t.Fatal(err)
		}
	}
	resp, err := ws.Store.Range([]byte("/k/a"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if resp.Count != 1 {
		t.Fatal("keep-alive should have prevented expiry")
	}
}

func TestLeaseOverwriteDetaches(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()

	lid := ws.Store.GrantLease(time.Minute)
	if _, err := ws.Put([]byte("k"), []byte("1"), lid); err != nil {
		t.Fatal(err)
	}
	// overwriting without a lease detaches the key from the old lease
	if _, err := ws.Put([]byte("k"), []byte("2"), NoLease); err != nil {
		t.Fatal(err)
	}
	if keys := ws.Store.LeaseKeys(lid); len(keys) != 0 {
		t.Fatalf("lease should hold no keys, got %v", keys)
	}
	if _, err := ws.RevokeLease(lid); err != nil {
		t.Fatal(err)
	}
	resp, err := ws.Store.Range([]byte("k"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if resp.Count != 1 || string(resp.Kvs[0].Value) != "2" {
		t.Fatalf("detached key must survive lease revoke: %+v", resp)
	}
}

func TestPutWithUnknownLease(t *testing.T) {
	ws := NewWatchableStore()
	defer ws.Close()
	if _, err := ws.Put([]byte("k"), []byte("v"), LeaseID(42)); err != ErrLeaseNotFound {
		t.Fatalf("expected ErrLeaseNotFound, got %v", err)
	}
}
