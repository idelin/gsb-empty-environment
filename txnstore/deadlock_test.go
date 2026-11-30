package txnstore

import (
	"context"
	"errors"
	"testing"
)

func TestDeadlockCycleBreak(t *testing.T) {
	ctx := context.Background()

	t.Run("lowest priority on cycle is aborted", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		// A is the lowest-priority member; it will close the cycle.
		txnA := mustBegin(t, e, "txn-a", "n1", 1)
		txnB := mustBegin(t, e, "txn-b", "n2", 3)
		txnC := mustBegin(t, e, "txn-c", "n3", 5)

		if err := txnA.Put(ctx, "ka", []byte("a")); err != nil {
			t.Fatalf("put ka: %v", err)
		}
		if err := txnB.Put(ctx, "kb", []byte("b")); err != nil {
			t.Fatalf("put kb: %v", err)
		}
		if err := txnC.Put(ctx, "kc", []byte("c")); err != nil {
			t.Fatalf("put kc: %v", err)
		}

		blocked := make(chan struct{})
		go func() {
			_, _ = txnB.Get(ctx, "ka") // B -> A
			close(blocked)
		}()
		waitUntil(t, testWaitTimeout, func() bool {
			return len(e.outgoingEdges("txn-b")) == 1
		})

		go func() {
			_, _ = txnC.Get(ctx, "kb") // C -> B
		}()
		waitUntil(t, testWaitTimeout, func() bool {
			return len(e.outgoingEdges("txn-c")) == 1
		})

		mc.advance(10 * 1e6)
		// A closes the cycle A -> C -> B -> A and is itself the victim.
		_, err := txnA.Get(ctx, "kc")
		var deadlock *DeadlockError
		if !errors.As(err, &deadlock) || deadlock.Victim != "txn-a" {
			t.Fatalf("want DeadlockError victim txn-a, got %v", err)
		}

		recA, _ := e.Record("txn-a")
		if recA.Status != ABORTED {
			t.Fatalf("txn-a not aborted: %s", recA.Status)
		}

		// The surviving higher-priority transactions remain pending.
		recB, _ := e.Record("txn-b")
		if recB.Status != PENDING {
			t.Fatalf("txn-b should survive: %s", recB.Status)
		}
		recC, _ := e.Record("txn-c")
		if recC.Status != PENDING {
			t.Fatalf("txn-c should survive: %s", recC.Status)
		}

		// Drain the surviving blocked waiters so no goroutine leaks.
		// Aborting B releases its intent on kb and unblocks C; B itself
		// unblocks once A's intent on ka is gone.
		if err := txnB.Abort(); err != nil {
			t.Fatalf("abort txn-b: %v", err)
		}
		if err := txnC.Abort(); err != nil {
			t.Fatalf("abort txn-c: %v", err)
		}
		<-blocked
	})

	t.Run("equal priority resolved by txn id order", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		txnX := mustBegin(t, e, "txn-x", "n1", 1)
		txnY := mustBegin(t, e, "txn-y", "n2", 1)

		if err := txnX.Put(ctx, "kx", []byte("x")); err != nil {
			t.Fatalf("put kx: %v", err)
		}
		if err := txnY.Put(ctx, "ky", []byte("y")); err != nil {
			t.Fatalf("put ky: %v", err)
		}

		go func() { _, _ = txnY.Get(ctx, "kx") }()
		waitUntil(t, testWaitTimeout, func() bool {
			return len(e.outgoingEdges("txn-y")) == 1
		})

		mc.advance(10 * 1e6)
		_, err := txnX.Get(ctx, "ky")
		var deadlock *DeadlockError
		if !errors.As(err, &deadlock) || deadlock.Victim != "txn-x" {
			t.Fatalf("want lexicographic victim txn-x, got %v", err)
		}

		recX, _ := e.Record("txn-x")
		if recX.Status != ABORTED {
			t.Fatalf("txn-x not aborted: %s", recX.Status)
		}
		if rec, _ := e.Record("txn-y"); rec.Status != PENDING {
			t.Fatalf("txn-y should survive: %s", rec.Status)
		}
		if err := txnY.Abort(); err != nil {
			t.Fatalf("abort txn-y: %v", err)
		}
	})
}
