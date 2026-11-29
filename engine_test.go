package rsvpte

import (
	"errors"
	"testing"
)

func TestTopologyBuilderAndUnknownEndpoints(t *testing.T) {
	topo := NewTopology()
	topo.AddNode("A")
	if err := topo.AddLink(Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1}); err != nil {
		t.Fatalf("AddLink: %v", err)
	}
	if err := topo.AddLink(Link{ID: "A-B", From: "A", To: "B", Capacity: 100}); !errors.Is(err, ErrDuplicateLink) {
		t.Fatalf("duplicate link error = %v", err)
	}
	if err := topo.AddLink(Link{ID: "bad", From: "A", To: "A", Capacity: 100}); !errors.Is(err, ErrInvalidLink) {
		t.Fatalf("self-loop error = %v", err)
	}
	if err := topo.AddLink(Link{ID: "zero", From: "A", To: "B", Capacity: 0}); !errors.Is(err, ErrInvalidLink) {
		t.Fatalf("zero capacity error = %v", err)
	}

	e, err := NewEngineFromTopology(topo)
	if err != nil {
		t.Fatalf("NewEngineFromTopology: %v", err)
	}
	if _, err := e.ComputePath(basicPath("A", "X", 10, 0, 0)); !errors.Is(err, ErrUnknownNode) {
		t.Fatalf("unknown destination error = %v", err)
	}
	if err := e.AddLink(Link{ID: "A-B", From: "A", To: "B", Capacity: 100}); !errors.Is(err, ErrDuplicateLink) {
		t.Fatalf("engine duplicate link error = %v", err)
	}

	var zero Topology
	zero.AddNode("Z")
	if err := zero.AddLink(Link{ID: "Z-Q", From: "Z", To: "Q", Capacity: 10, IGPMetric: 1}); err != nil {
		t.Fatalf("zero-value topology AddLink: %v", err)
	}
	if len(zero.Links()) != 1 {
		t.Fatalf("zero-value topology links = %d, want 1", len(zero.Links()))
	}
}

func TestSharedExplicitMultipleLSPsSameTunnel(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 200)
	addBoth(t, e, "B", "C", 200)

	// Internally enabled shared reservation is exercised by MBB; this test
	// verifies the ledger invariant directly through a transaction.
	mustSetup(t, e, setupReq("old", "t1", basicPath("A", "B", 80, 2, 2)))
	txn, err := e.BeginMBB(MBBRequest{
		NewLSPID:    "new",
		TunnelID:    "t1",
		PathRequest: basicPath("A", "C", 120, 2, 2),
	})
	if err != nil {
		t.Fatalf("BeginMBB: %v", err)
	}
	// A-B carries both members of t1: max(80, 120) = 120.
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority2], 120, "A-B shared reservation")
	// B-C carries only the new member.
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority2], 120, "B-C new reservation")
	if err := txn.Rollback(); err != nil {
		t.Fatalf("Rollback: %v", err)
	}
	assertBandwidth(t, mustLedger(t, e, "A-B").Reserved[Priority2], 80, "A-B after rollback")
	assertBandwidth(t, mustLedger(t, e, "B-C").Reserved[Priority2], 0, "B-C after rollback")
}
