package rsvpte

import (
	"errors"
	"testing"
)

func TestMBBOverlapUsesMaxNotSum(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 250)
	addBoth(t, e, "B", "C", 250)
	addBoth(t, e, "B", "D", 250)

	mustSetup(t, e, setupReq("old", "t1", basicPath("A", "C", 100, 3, 3)))
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 100, "A-B before MBB")
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority3], 100, "B-C before MBB")

	txn, err := e.BeginMBB(MBBRequest{
		NewLSPID:    "new",
		TunnelID:    "t1",
		PathRequest: basicPath("A", "D", 200, 3, 3),
	})
	if err != nil {
		t.Fatalf("BeginMBB: %v", err)
	}

	// A-B is shared by old and new. It must be charged 200, not 300.
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 200, "A-B during MBB")
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority3], 100, "B-C during MBB")
	assertBandwidth(t, mustLedger(t, e, "B-D").Reserved[Priority3], 200, "B-D during MBB")

	newLSP, ok := txn.NewLSP()
	if !ok || newLSP.State != LSPStateSignaled {
		t.Fatalf("new LSP state = %v, want signaled", newLSP.State)
	}
	plan := txn.Plan()
	assertLinks(t, plan.OverlapLinks, "A-B")
	assertLSPIDs(t, plan.OldLSPIDs, "old")

	result, err := txn.Commit()
	if err != nil {
		t.Fatalf("Commit: %v", err)
	}
	assertLinks(t, result.OverlapLinks, "A-B")
	assertLinks(t, result.OldOnlyLinks, "B-C")
	assertLSPIDs(t, result.OldLSPIDs, "old")
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 200, "A-B after commit")
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority3], 0, "B-C after commit")
	assertBandwidth(t, mustLedger(t, e, "B-D").Reserved[Priority3], 200, "B-D after commit")
	if _, ok := e.LSP("old"); ok {
		t.Fatal("old LSP should be removed after commit")
	}
	ids, ok := e.Tunnel("t1")
	if !ok || len(ids) != 1 || ids[0] != "new" {
		t.Fatalf("tunnel members = %v, want [new]", ids)
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestMBBPathComputationChargesOnlyDelta(t *testing.T) {
	t.Run("bandwidth increase fits by sharing", func(t *testing.T) {
		e := newTestEngine(t)
		addBoth(t, e, "A", "B", 150)
		mustSetup(t, e, setupReq("old", "t1", basicPath("A", "B", 100, 3, 3)))

		req := basicPath("A", "B", 120, 3, 3)
		if _, err := e.ComputeTunnelPath("t1", req); err != nil {
			t.Fatalf("ComputeTunnelPath: %v", err)
		}
		txn, err := e.BeginMBB(MBBRequest{NewLSPID: "new", TunnelID: "t1", PathRequest: req})
		if err != nil {
			t.Fatalf("BeginMBB: %v", err)
		}
		// max(100, 120), not 100 + 120.
		assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 120, "A-B during MBB")
		if _, err := txn.Commit(); err != nil {
			t.Fatalf("Commit: %v", err)
		}
		assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 120, "A-B after commit")
	})

	t.Run("bandwidth increase beyond capacity leaves old path untouched", func(t *testing.T) {
		e := newTestEngine(t)
		addBoth(t, e, "A", "B", 150)
		mustSetup(t, e, setupReq("old", "t1", basicPath("A", "B", 100, 3, 3)))

		req := basicPath("A", "B", 200, 3, 3)
		if _, err := e.ComputeTunnelPath("t1", req); !errors.Is(err, ErrNoPath) {
			t.Fatalf("ComputeTunnelPath error = %v, want ErrNoPath", err)
		}
		if _, err := e.BeginMBB(MBBRequest{NewLSPID: "new", TunnelID: "t1", PathRequest: req}); !errors.Is(err, ErrNoPath) {
			t.Fatalf("BeginMBB error = %v, want ErrNoPath", err)
		}
		assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 100, "A-B after failed MBB")
		if _, ok := e.LSP("old"); !ok {
			t.Fatal("old LSP must remain after failed MBB")
		}
		if _, ok := e.LSP("new"); ok {
			t.Fatal("new LSP must not exist after failed MBB")
		}
	})
}

func TestMBBRollbackRestoresPreemptedVictim(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 300)
	addBoth(t, e, "B", "C", 300)
	addBoth(t, e, "B", "D", 100)

	mustSetup(t, e, setupReq("old", "t1", basicPath("A", "C", 100, 3, 3)))
	mustSetup(t, e, setupReq("victim", "t-victim", basicPath("B", "D", 50, 7, 7)))

	txn, err := e.BeginMBB(MBBRequest{
		NewLSPID:    "new",
		TunnelID:    "t1",
		PathRequest: basicPath("A", "D", 80, 3, 3),
	})
	if err != nil {
		t.Fatalf("BeginMBB: %v", err)
	}
	assertLSPIDs(t, txn.Plan().Preempted, "victim")
	if _, ok := e.LSP("victim"); ok {
		t.Fatal("victim should be preempted during BeginMBB")
	}
	assertBandwidth(t, mustLedger(t, e, "B-D").Reserved[Priority3], 80, "B-D during MBB")

	if err := txn.Rollback(); err != nil {
		t.Fatalf("Rollback: %v", err)
	}
	if _, ok := e.LSP("new"); ok {
		t.Fatal("new LSP should be gone after rollback")
	}
	if _, ok := e.LSP("victim"); !ok {
		t.Fatal("preempted victim should be restored after rollback")
	}
	if _, ok := e.LSP("old"); !ok {
		t.Fatal("old LSP must remain after rollback")
	}
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 100, "A-B after rollback")
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority3], 100, "B-C after rollback")
	assertBandwidth(t, mustLedger(t, e, "B-D").Reserved[Priority7], 50, "B-D after rollback")
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestMBBTransactionErrorsAndReoptimize(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 200)
	addBoth(t, e, "B", "C", 200)
	mustSetup(t, e, setupReq("old", "t1", basicPath("A", "C", 100, 3, 3)))

	if _, err := e.BeginMBB(MBBRequest{
		NewLSPID: "bad-hold", TunnelID: "t1",
		PathRequest: basicPath("A", "C", 100, 4, 4),
	}); !errors.Is(err, ErrPriorityMismatch) {
		t.Fatalf("holding mismatch error = %v", err)
	}
	if _, err := e.BeginMBB(MBBRequest{
		NewLSPID: "old", TunnelID: "t1",
		PathRequest: basicPath("A", "C", 100, 3, 3),
	}); !errors.Is(err, ErrDuplicateLSP) {
		t.Fatalf("duplicate new LSP error = %v", err)
	}

	txn, err := e.BeginMBB(MBBRequest{
		NewLSPID: "new", TunnelID: "t1",
		PathRequest: basicPath("A", "C", 100, 3, 3),
	})
	if err != nil {
		t.Fatalf("BeginMBB: %v", err)
	}
	if _, err := e.BeginMBB(MBBRequest{
		NewLSPID: "new2", TunnelID: "t1",
		PathRequest: basicPath("A", "C", 100, 3, 3),
	}); !errors.Is(err, ErrMBBInProgress) {
		t.Fatalf("second BeginMBB error = %v", err)
	}
	if err := txn.Rollback(); err != nil {
		t.Fatalf("Rollback: %v", err)
	}
	if _, err := txn.Commit(); !errors.Is(err, ErrMBBFinished) {
		t.Fatalf("Commit after rollback error = %v", err)
	}
	if err := txn.Rollback(); !errors.Is(err, ErrMBBFinished) {
		t.Fatalf("second Rollback error = %v", err)
	}

	result, err := e.Reoptimize(MBBRequest{
		NewLSPID: "new3", TunnelID: "t1",
		PathRequest: basicPath("A", "C", 120, 3, 3),
	})
	if err != nil {
		t.Fatalf("Reoptimize: %v", err)
	}
	if result.LSP.ID != "new3" || result.LSP.State != LSPStateEstablished {
		t.Fatalf("result LSP = %+v, want new3 established", result.LSP)
	}
	if _, ok := e.LSP("old"); ok {
		t.Fatal("old LSP should be removed by Reoptimize")
	}
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority3], 120, "A-B after Reoptimize")
}
