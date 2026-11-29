package ospfv3

import (
	"errors"
	"slices"
	"testing"
)

func TestLSDBInsertOrdering(t *testing.T) {
	db := NewLSDB()
	base := makeRouter(t, rid1, 0x80000010, P2PLink(1, 1, 2, rid2))

	if status, err := db.Insert(base); err != nil || status != InstallNew {
		t.Fatalf("first insert status=%v err=%v", status, err)
	}
	same := base.Clone()
	if status, err := db.Insert(same); err != nil || status != InstallUnchanged {
		t.Fatalf("same insert status=%v err=%v", status, err)
	}
	older := base.Clone()
	older.SequenceNumber = 0x8000000F
	if status, err := db.Insert(older); err != nil || status != InstallRejected {
		t.Fatalf("older insert status=%v err=%v", status, err)
	}
	newer := base.Clone()
	newer.SequenceNumber = 0x80000011
	if status, err := db.Insert(newer); err != nil || status != InstallUpdated {
		t.Fatalf("newer insert status=%v err=%v", status, err)
	}
	stored, ok := db.Get(base.Key())
	if !ok || stored.SequenceNumber != newer.SequenceNumber {
		t.Fatalf("stored sequence = 0x%08x, want 0x%08x", stored.SequenceNumber, newer.SequenceNumber)
	}
}

func TestLSDBInsertChecksumTieBreak(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	l.Checksum = 0x0100
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	higher := l.Clone()
	higher.Checksum = 0x0101
	if status, err := db.Insert(higher); err != nil || status != InstallUpdated {
		t.Fatalf("higher checksum status=%v err=%v", status, err)
	}
	lower := l.Clone()
	lower.Checksum = 0x00FF
	if status, err := db.Insert(lower); err != nil || status != InstallRejected {
		t.Fatalf("lower checksum status=%v err=%v", status, err)
	}
	stored, _ := db.Get(l.Key())
	if stored.Checksum != 0x0101 {
		t.Fatalf("stored checksum = 0x%04x", stored.Checksum)
	}
}

func TestLSDBMaxAgePrecedence(t *testing.T) {
	db := NewLSDB()
	base := makeRouter(t, rid1, InitialSequenceNumber)
	if _, err := db.Insert(base); err != nil {
		t.Fatal(err)
	}
	flushed := base.Clone()
	flushed.Age = MaxAge
	if status, err := db.Insert(flushed); err != nil || status != InstallUpdated {
		t.Fatalf("MaxAge install status=%v err=%v", status, err)
	}
	fresh := base.Clone()
	fresh.Age = 0
	if status, err := db.Insert(fresh); err != nil || status != InstallRejected {
		t.Fatalf("non-MaxAge over MaxAge status=%v err=%v", status, err)
	}
	newInstance := base.Clone()
	newInstance.SequenceNumber++
	newInstance.Age = 0
	if status, err := db.Insert(newInstance); err != nil || status != InstallUpdated {
		t.Fatalf("new sequence over MaxAge status=%v err=%v", status, err)
	}
}

func TestLSDBMaxAgeDiffBoundary(t *testing.T) {
	t.Run("difference of 900 is same", func(t *testing.T) {
		db := NewLSDB()
		stored := makeRouter(t, rid1, InitialSequenceNumber)
		stored.Age = 100
		if _, err := db.Insert(stored); err != nil {
			t.Fatal(err)
		}
		incoming := stored.Clone()
		incoming.Age = stored.Age + MaxAgeDiff
		if status, err := db.Insert(incoming); err != nil || status != InstallUnchanged {
			t.Fatalf("status=%v err=%v", status, err)
		}
		got, _ := db.Get(stored.Key())
		if got.Age != 100 {
			t.Fatalf("stored age = %d, want 100", got.Age)
		}
	})

	t.Run("difference of 901 younger wins", func(t *testing.T) {
		db := NewLSDB()
		stored := makeRouter(t, rid1, InitialSequenceNumber)
		stored.Age = 1001
		if _, err := db.Insert(stored); err != nil {
			t.Fatal(err)
		}
		incoming := stored.Clone()
		incoming.Age = 100
		if status, err := db.Insert(incoming); err != nil || status != InstallUpdated {
			t.Fatalf("status=%v err=%v", status, err)
		}
		got, _ := db.Get(stored.Key())
		if got.Age != 100 {
			t.Fatalf("stored age = %d, want 100", got.Age)
		}
	})

	t.Run("difference of 901 older loses", func(t *testing.T) {
		db := NewLSDB()
		stored := makeRouter(t, rid1, InitialSequenceNumber)
		stored.Age = 100
		if _, err := db.Insert(stored); err != nil {
			t.Fatal(err)
		}
		incoming := stored.Clone()
		incoming.Age = 1001
		if status, err := db.Insert(incoming); err != nil || status != InstallRejected {
			t.Fatalf("status=%v err=%v", status, err)
		}
	})
}

func TestLSDBMaxAgeFlush(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	l.Age = 3500
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	if expired := db.Age(99); len(expired) != 0 {
		t.Fatalf("unexpected expiration: %v", expired)
	}
	got, _ := db.Get(l.Key())
	if got.Age != 3599 {
		t.Fatalf("age = %d, want 3599", got.Age)
	}
	expired := db.Age(1)
	if !slices.Equal(expired, []LSAKey{l.Key()}) {
		t.Fatalf("expired = %v", expired)
	}
	if _, ok := db.Get(l.Key()); ok {
		t.Fatal("LSA at MaxAge was not flushed")
	}
	if db.Len() != 0 {
		t.Fatal("LSDB is not empty after MaxAge flush")
	}
}

func TestLSDBAdvanceAgeRetainsMaxAge(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	l.Age = 3500
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	expired := db.AdvanceAge(100)
	if !slices.Equal(expired, []LSAKey{l.Key()}) {
		t.Fatalf("expired = %v", expired)
	}
	got, ok := db.Get(l.Key())
	if !ok || got.Age != MaxAge {
		t.Fatalf("retained LSA = %+v ok=%v, want age MaxAge", got, ok)
	}
	if purged := db.PurgeMaxAge(); !slices.Equal(purged, []LSAKey{l.Key()}) {
		t.Fatalf("purged = %v", purged)
	}
}

func TestLSDBAgeAndPurge(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	expired := db.AgeAndPurge(5000)
	if !slices.Equal(expired, []LSAKey{l.Key()}) {
		t.Fatalf("expired = %v", expired)
	}
	if db.Len() != 0 {
		t.Fatal("LSA was not removed")
	}
}

func TestLSDBSetMaxAge(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	if !db.SetMaxAge(l.Key()) {
		t.Fatal("SetMaxAge failed")
	}
	got, _ := db.Get(l.Key())
	if got.Age != MaxAge {
		t.Fatalf("age = %d", got.Age)
	}
	if !slices.Equal(db.PurgeMaxAge(), []LSAKey{l.Key()}) {
		t.Fatal("PurgeMaxAge did not report the LSA")
	}
}

func TestLSDBStoresDeepCopy(t *testing.T) {
	db := NewLSDB()
	l := makeRouter(t, rid1, InitialSequenceNumber)
	if _, err := db.Insert(l); err != nil {
		t.Fatal(err)
	}
	original := append([]byte(nil), l.Body...)
	l.Body[0] ^= 0xFF
	got, _ := db.Get(l.Key())
	if string(got.Body) != string(original) {
		t.Fatal("stored body was mutated through the caller's slice")
	}
	got.Body[0] ^= 0x01
	again, _ := db.Get(l.Key())
	if string(again.Body) != string(original) {
		t.Fatal("stored body was mutated through Get")
	}
}

func TestLSDBRejectsInvalid(t *testing.T) {
	db := NewLSDB()
	if _, err := db.Insert(nil); !errors.Is(err, ErrNilLSA) {
		t.Fatalf("nil error = %v", err)
	}
	if _, err := db.Insert(&LSA{Header: Header{Type: LSATypeRouter, SequenceNumber: InitialSequenceNumber}}); err == nil {
		t.Fatal("malformed Router-LSA was accepted")
	}
	bad := &LSA{Header: Header{Type: LSATypeRouter, LinkStateID: uint32(rid1),
		AdvertisingRouter: rid1, SequenceNumber: InitialSequenceNumber},
		Body: []byte{0, 0, 0, 0, 0, 1, 0},
	}
	if _, err := db.Insert(bad); err == nil {
		t.Fatal("bad body length was accepted")
	}
}

func TestLSDBViewsAndRemove(t *testing.T) {
	db := NewLSDB()
	r1 := makeRouter(t, rid1, InitialSequenceNumber)
	r2frag0, err := NewRouterLSAFragment(rid2, 0, InitialSequenceNumber, &RouterLSA{})
	if err != nil {
		t.Fatal(err)
	}
	r2frag9, err := NewRouterLSAFragment(rid2, 9, InitialSequenceNumber, &RouterLSA{})
	if err != nil {
		t.Fatal(err)
	}
	net := makeNetwork(t, rid1, 100, InitialSequenceNumber, rid1)
	for _, l := range []*LSA{r2frag9, r1, net, r2frag0} {
		addLSA(t, db, l)
	}
	if db.Len() != 4 {
		t.Fatalf("Len = %d, want 4", db.Len())
	}
	keys := db.Keys()
	for i := 1; i < len(keys); i++ {
		if compareLSAKey(keys[i-1], keys[i]) >= 0 {
			t.Fatalf("keys not sorted: %v", keys)
		}
	}
	if all := db.All(); len(all) != 4 {
		t.Fatalf("All returned %d LSAs", len(all))
	}
	if got, ok := db.Lookup(LSATypeNetwork, 100, rid1); !ok || got.Type != LSATypeNetwork {
		t.Fatal("Lookup failed")
	}
	fragments := db.RouterLSAs(rid2)
	if len(fragments) != 2 || fragments[0].LinkStateID != 0 || fragments[1].LinkStateID != 9 {
		t.Fatalf("RouterLSAs = %v", fragments)
	}
	if !db.Remove(net.Key()) {
		t.Fatal("Remove failed")
	}
	if _, ok := db.Get(net.Key()); ok {
		t.Fatal("removed LSA is still present")
	}
	if db.Remove(net.Key()) {
		t.Fatal("second Remove should report false")
	}
}
