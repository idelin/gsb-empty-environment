package rediscluster

import (
	"errors"
	"testing"
)

func TestNodeLocalReadWrite(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	key := keyForSlot(t, 100)
	src, _ := cluster.NodeByAddr(nodes[0].Addr())

	session := src.NewSession()
	if _, err := src.Execute(session, NewSet(key, "v1")); err != nil {
		t.Fatalf("SET: %v", err)
	}
	result, err := src.Execute(src.NewSession(), NewGet(key))
	if err != nil {
		t.Fatalf("GET: %v", err)
	}
	if result.Value != "v1" || !result.Found {
		t.Fatalf("GET result = %+v, want v1/found", result)
	}
}

func TestNodeMovedOnWrongOwner(t *testing.T) {
	_, nodes := newTestCluster(t)
	key := keyForSlot(t, 100) // owned by node-a
	wrong := nodes[1]

	_, err := wrong.Execute(wrong.NewSession(), NewGet(key))
	wantRedirect(t, err, RedirectMoved, 100, nodes[0].Addr())
}

func TestNodeCrossSlotInterception(t *testing.T) {
	_, nodes := newTestCluster(t)
	first, second := findCrossSlotKeys()
	_, err := nodes[0].Execute(nodes[0].NewSession(), NewMGet(first, second))
	if !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("MGET cross-slot err = %v, want ErrCrossSlot", err)
	}
	_, err = nodes[0].Execute(nodes[0].NewSession(), NewMSet(
		Item{Key: first, Value: "1"},
		Item{Key: second, Value: "2"},
	))
	if !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("MSET cross-slot err = %v, want ErrCrossSlot", err)
	}
}

func TestMigratingSingleKeyLocalThenAsk(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	local := keyForSlot(t, slot)
	moved := keysForSlot(t, slot, 2)[1]

	for _, key := range []string{local, moved} {
		if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
			t.Fatalf("seed SET %s: %v", key, err)
		}
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("BeginSlotMigration: %v", err)
	}

	// Key still local: read/write proceed normally on the source.
	if _, err := src.Execute(src.NewSession(), NewGet(local)); err != nil {
		t.Fatalf("local GET during migration: %v", err)
	}
	if _, err := src.Execute(src.NewSession(), NewSet(local, "v2")); err != nil {
		t.Fatalf("local SET during migration: %v", err)
	}

	// Move one key, then the source answers ASK for it.
	if err := cluster.MigrateKey(slot, moved, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	_, err := src.Execute(src.NewSession(), NewGet(moved))
	wantRedirect(t, err, RedirectAsk, slot, dst.Addr())

	// A never-existing key in the migrating slot also yields ASK.
	absent := absentKeyForSlot(t, slot)
	_, err = src.Execute(src.NewSession(), NewGet(absent))
	wantRedirect(t, err, RedirectAsk, slot, dst.Addr())
}

func TestMigratingMultiKeyTryAgain(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	keys := keysForSlot(t, slot, 3)
	for _, key := range keys {
		if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
			t.Fatalf("seed: %v", err)
		}
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("BeginSlotMigration: %v", err)
	}

	// Before any key moves, a multi-key command on the MIGRATING source is
	// still TRYAGAIN per Redis (partial migration window semantics).
	if _, err := src.Execute(src.NewSession(), NewMGet(keys...)); !errors.Is(err, ErrTryAgain) {
		t.Fatalf("MGET before move err = %v, want TRYAGAIN", err)
	}

	if err := cluster.MigrateKey(slot, keys[0], src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	if _, err := src.Execute(src.NewSession(), NewMGet(keys...)); !errors.Is(err, ErrTryAgain) {
		t.Fatalf("partial MGET err = %v, want TRYAGAIN", err)
	}
	if _, err := src.Execute(src.NewSession(), NewMSet(
		Item{Key: keys[1], Value: "a"},
		Item{Key: keys[2], Value: "b"},
	)); !errors.Is(err, ErrTryAgain) {
		t.Fatalf("partial MSET err = %v, want TRYAGAIN", err)
	}
}

func TestImportingRequiresAsking(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	key := keyForSlot(t, slot)

	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("BeginSlotMigration: %v", err)
	}

	// Without ASKING the import target redirects back to the owner via MOVED.
	_, err := dst.Execute(dst.NewSession(), NewGet(key))
	wantRedirect(t, err, RedirectMoved, slot, src.Addr())

	// ASKING admits exactly one command, even for a not-yet-imported key.
	session := dst.NewSession()
	session.Asking()
	if result, err := dst.Execute(session, NewGet(key)); err != nil || result.Found {
		t.Fatalf("ASKING GET err=%v result=%+v, want admitted miss", err, result)
	}

	// The one-shot flag is consumed: the next command is rejected again.
	_, err = dst.Execute(session, NewGet(key))
	wantRedirect(t, err, RedirectMoved, slot, src.Addr())

	// ASKING + SET is admitted and lands on the target.
	askSession := dst.NewSession()
	askSession.Asking()
	if _, err := dst.Execute(askSession, NewSet(key, "imported")); err != nil {
		t.Fatalf("ASKING SET: %v", err)
	}
	if value, ok := dst.LocalGet(key); !ok || value != "imported" {
		t.Fatalf("target store = (%q,%v), want imported/true", value, ok)
	}

	// ASKING sent to a node whose slot is merely owned by another node does
	// not bypass steady-state MOVED routing.
	other := nodes[2]
	otherSession := other.NewSession()
	otherSession.Asking()
	_, err = other.Execute(otherSession, NewGet(key))
	wantRedirect(t, err, RedirectMoved, slot, src.Addr())
}

func TestAskingOneShotAfterError(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("BeginSlotMigration: %v", err)
	}

	session := dst.NewSession()
	session.Asking()
	// Cross-slot error still consumes the ASKING flag.
	first, second := findCrossSlotKeys()
	if _, err := dst.Execute(session, NewMGet(first, second)); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("cross-slot err = %v", err)
	}
	key := keyForSlot(t, slot)
	_, err := dst.Execute(session, NewGet(key))
	wantRedirect(t, err, RedirectMoved, slot, src.Addr())
}

func TestUnknownSlotReturnsClusterDown(t *testing.T) {
	node := NewCluster().AddNode("lonely", "127.0.0.1:9000")
	_, err := node.Execute(node.NewSession(), NewGet("anything"))
	if !errors.Is(err, ErrClusterDown) {
		t.Fatalf("err = %v, want ErrClusterDown", err)
	}
}

func TestMigratingDelAndRedirectErrorFormat(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	present := keyForSlot(t, slot)
	gone := keysForSlot(t, slot, 2)[1]
	for _, key := range []string{present, gone} {
		if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
			t.Fatalf("seed: %v", err)
		}
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}

	// DEL of a still-local key executes on the source.
	result, err := src.Execute(src.NewSession(), NewDel(present))
	if err != nil || !result.Found {
		t.Fatalf("local DEL err=%v result=%+v", err, result)
	}
	if _, ok := src.LocalGet(present); ok {
		t.Fatalf("key still present after DEL")
	}

	// DEL of a migrated key is redirected with ASK, not silently dropped.
	if err := cluster.MigrateKey(slot, gone, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	_, err = src.Execute(src.NewSession(), NewDel(gone))
	wantRedirect(t, err, RedirectAsk, slot, dst.Addr())

	// Canonical on-wire error strings.
	moved := &RedirectError{Kind: RedirectMoved, Slot: 3999, Addr: "127.0.0.1:6381"}
	if moved.Error() != "MOVED 3999 127.0.0.1:6381" {
		t.Fatalf("MOVED format = %q", moved.Error())
	}
	ask := &RedirectError{Kind: RedirectAsk, Slot: 3999, Addr: "127.0.0.1:6382"}
	if ask.Error() != "ASK 3999 127.0.0.1:6382" {
		t.Fatalf("ASK format = %q", ask.Error())
	}
}

func TestSessionRejectsForeignNode(t *testing.T) {
	_, nodes := newTestCluster(t)
	session := nodes[0].NewSession()
	if _, err := nodes[1].Execute(session, NewGet("x")); !errors.Is(err, ErrSessionMismatch) {
		t.Fatalf("foreign session err = %v, want ErrSessionMismatch", err)
	}
}
