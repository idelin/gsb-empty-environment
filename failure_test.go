package rsvpte

import (
	"errors"
	"testing"
)

func TestLinkFailureReleasesPathAndReroutesByPriority(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 200, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "B-D", From: "B", To: "D", Capacity: 200, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "A-C", From: "A", To: "C", Capacity: 100, IGPMetric: 2, AdminGroup: 0x4})
	mustAddLink(t, e, Link{ID: "C-D", From: "C", To: "D", Capacity: 100, IGPMetric: 2, AdminGroup: 0x4})

	// Unaffected low-priority tunnel already owns 40 units of the alternate.
	l3 := basicPath("A", "D", 40, 0, 0)
	l3.AdminGroups = AdminGroupFilter{IncludeAny: 0x4}
	mustSetup(t, e, setupReq("low-unaffected", "t-low-unaffected", l3))
	mustSetup(t, e, setupReq("high", "t-high", basicPath("A", "D", 60, 0, 0)))
	mustSetup(t, e, setupReq("low", "t-low", basicPath("A", "D", 50, 5, 5)))

	before, _ := e.LSP("high")
	assertLinks(t, before.Links, "A-B", "B-D")
	abBefore := mustLedger(t, e, "A-B")
	assertBandwidth(t, abBefore.Reserved[Priority0], 60, "A-B reserved[0] before failure")
	assertBandwidth(t, abBefore.Reserved[Priority5], 50, "A-B reserved[5] before failure")
	bdBefore := mustLedger(t, e, "B-D")
	assertBandwidth(t, bdBefore.Reserved[Priority0], 60, "B-D reserved[0] before failure")
	assertBandwidth(t, bdBefore.Reserved[Priority5], 50, "B-D reserved[5] before failure")

	result, err := e.FailLink("A-B")
	if err != nil {
		t.Fatalf("FailLink: %v", err)
	}
	assertLSPIDs(t, result.Affected, "high", "low")
	assertLSPIDs(t, result.Rerouted, "high")
	if len(result.Failed) != 1 || result.Failed[0].LSPID != "low" || !errors.Is(result.Failed[0].Err, ErrNoPath) {
		t.Fatalf("failed reroutes = %+v, want low/ErrNoPath", result.Failed)
	}

	high, _ := e.LSP("high")
	assertLinks(t, high.Links, "A-C", "C-D")
	if _, ok := e.LSP("low"); ok {
		t.Fatal("low-priority LSP should not fit after high-priority reroute")
	}
	if _, ok := e.LSP("low-unaffected"); !ok {
		t.Fatal("unaffected LSP should remain")
	}

	// Both failed-path links release all bandwidth. B-D is not down and must
	// be fully reclaimed.
	ab := mustLedger(t, e, "A-B")
	if !ab.Down {
		t.Fatal("A-B should be down")
	}
	var abTotal Bandwidth
	for _, bw := range ab.Reserved {
		abTotal += bw
	}
	assertBandwidth(t, abTotal, 0, "A-B total after failure")
	var bdTotal Bandwidth
	for _, bw := range mustLedger(t, e, "B-D").Reserved {
		bdTotal += bw
	}
	assertBandwidth(t, bdTotal, 0, "B-D total after failure")
	assertBandwidth(t, mustLedger(t, e, "A-C").Reserved[Priority0], 100, "A-C after failure")
	assertBandwidth(t, mustLedger(t, e, "C-D").Reserved[Priority0], 100, "C-D after failure")

	if err := e.SetLinkUp("A-B"); err != nil {
		t.Fatalf("SetLinkUp: %v", err)
	}
	high, _ = e.LSP("high")
	assertLinks(t, high.Links, "A-C", "C-D")
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestFailureReroutePreemptsLowerPriorityOnAlternate(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 200, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "B-D", From: "B", To: "D", Capacity: 200, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "A-C", From: "A", To: "C", Capacity: 100, IGPMetric: 2, AdminGroup: 0x4})
	mustAddLink(t, e, Link{ID: "C-D", From: "C", To: "D", Capacity: 100, IGPMetric: 2, AdminGroup: 0x4})

	low := basicPath("A", "D", 60, 7, 7)
	low.AdminGroups = AdminGroupFilter{IncludeAny: 0x4}
	mustSetup(t, e, setupReq("low", "t-low", low))
	mustSetup(t, e, setupReq("high", "t-high", basicPath("A", "D", 60, 0, 0)))

	result, err := e.FailLink("A-B")
	if err != nil {
		t.Fatalf("FailLink: %v", err)
	}
	assertLSPIDs(t, result.Rerouted, "high")
	assertLSPIDs(t, result.Preempted, "low")
	if _, ok := e.LSP("low"); ok {
		t.Fatal("low-priority alternate LSP should have been preempted")
	}
	high, _ := e.LSP("high")
	assertLinks(t, high.Links, "A-C", "C-D")
	assertBandwidth(t, mustLedger(t, e, "A-C").Reserved[Priority0], 60, "A-C after preemptive reroute")
	assertBandwidth(t, mustLedger(t, e, "C-D").Reserved[Priority0], 60, "C-D after preemptive reroute")
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestFailureUnknownLinkAndIdempotentDown(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	if _, err := e.FailLink("missing"); !errors.Is(err, ErrUnknownLink) {
		t.Fatalf("missing link error = %v", err)
	}
	if _, err := e.SetLinkDown("A-B"); err != nil {
		t.Fatalf("SetLinkDown: %v", err)
	}
	res, err := e.SetLinkDown("A-B")
	if err != nil {
		t.Fatalf("second SetLinkDown: %v", err)
	}
	if len(res.Affected) != 0 {
		t.Fatalf("second SetLinkDown affected = %v, want none", res.Affected)
	}
}

func TestLinkFailureAbortsTouchingMBBTransaction(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "A-C", From: "A", To: "C", Capacity: 100, IGPMetric: 1, AdminGroup: 0x2})
	mustAddLink(t, e, Link{ID: "C-B", From: "C", To: "B", Capacity: 100, IGPMetric: 1, AdminGroup: 0x2})

	mustSetup(t, e, setupReq("old", "t1", basicPath("A", "B", 50, 2, 2)))
	newReq := basicPath("A", "B", 50, 2, 2)
	newReq.AdminGroups = AdminGroupFilter{ExcludeAny: 0x1}
	txn, err := e.BeginMBB(MBBRequest{NewLSPID: "new", TunnelID: "t1", PathRequest: newReq})
	if err != nil {
		t.Fatalf("BeginMBB: %v", err)
	}
	newLSP, _ := txn.NewLSP()
	assertLinks(t, newLSP.Links, "A-C", "C-B")

	result, err := e.FailLink("A-B")
	if err != nil {
		t.Fatalf("FailLink: %v", err)
	}
	if len(result.MBBAborted) != 1 || result.MBBAborted[0] != "t1" {
		t.Fatalf("MBBAborted = %v, want [t1]", result.MBBAborted)
	}
	assertLSPIDs(t, result.Rerouted, "old")
	if _, err := txn.Commit(); !errors.Is(err, ErrMBBFinished) {
		t.Fatalf("Commit after aborted MBB error = %v", err)
	}
	if _, ok := e.LSP("new"); ok {
		t.Fatal("signaled MBB path should be rolled back before reroute")
	}
	old, _ := e.LSP("old")
	assertLinks(t, old.Links, "A-C", "C-B")
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}
