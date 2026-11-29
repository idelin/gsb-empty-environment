package rsvpte

import (
	"errors"
	"fmt"
	"testing"
)

func TestEightPriorityPreemptionMatrix(t *testing.T) {
	for s := Priority0; s <= Priority7; s++ {
		t.Run(fmt.Sprintf("setup_priority_%d", s), func(t *testing.T) {
			e := newTestEngine(t)
			addBoth(t, e, "A", "B", 100)
			for h := 0; h < 8; h++ {
				p := Priority(h)
				mustSetup(t, e, setupReq(
					LSPID(fmt.Sprintf("h%d", h)),
					TunnelID(fmt.Sprintf("t-h%d", h)),
					basicPath("A", "B", 10, p, p),
				))
			}

			res, err := e.Setup(setupReq(
				"new", "t-new",
				basicPath("A", "B", 30, s, s),
			))
			if s == Priority7 {
				if !errors.Is(err, ErrNoPath) {
					t.Fatalf("setup priority 7 error = %v, want ErrNoPath", err)
				}
				for h := 0; h < 8; h++ {
					if _, ok := e.LSP(LSPID(fmt.Sprintf("h%d", h))); !ok {
						t.Fatalf("h%d unexpectedly removed", h)
					}
				}
				return
			}
			if err != nil {
				t.Fatalf("Setup: %v", err)
			}
			// The free pool is 20 and the new LSP needs 30. Exactly 10 must
			// be reclaimed, and the weakest (h7) LSP is the precise choice.
			assertLSPIDs(t, res.Preempted, "h7")
			if _, ok := e.LSP("h7"); ok {
				t.Fatal("h7 should have been preempted")
			}
			for h := 0; h < 7; h++ {
				if _, ok := e.LSP(LSPID(fmt.Sprintf("h%d", h))); !ok {
					t.Fatalf("h%d should remain", h)
				}
			}
			ledger := mustLedger(t, e, "A-B")
			var total Bandwidth
			for _, bw := range ledger.Reserved {
				total += bw
			}
			assertBandwidth(t, total, 100, "total reserved after preemption")
			if err := e.Validate(); err != nil {
				t.Fatalf("Validate: %v", err)
			}
		})
	}
}

func TestPreemptionSelectsWeakestThenSmallestBandwidth(t *testing.T) {
	t.Run("weakest priority wins over smaller stronger victim", func(t *testing.T) {
		e := newTestEngine(t)
		addBoth(t, e, "A", "B", 200)
		mustSetup(t, e, setupReq("h7-big", "t-h7-big", basicPath("A", "B", 100, 7, 7)))
		mustSetup(t, e, setupReq("h6-small", "t-h6-small", basicPath("A", "B", 20, 6, 6)))

		res, err := e.Setup(setupReq("new", "t-new", basicPath("A", "B", 100, 5, 5)))
		if err != nil {
			t.Fatalf("Setup: %v", err)
		}
		// Preempting h6-small would need less total bandwidth, but the policy
		// explicitly chooses the weaker holding priority first.
		assertLSPIDs(t, res.Preempted, "h7-big")
	})

	t.Run("smallest sufficient bandwidth within a priority", func(t *testing.T) {
		e := newTestEngine(t)
		addBoth(t, e, "A", "B", 200)
		mustSetup(t, e, setupReq("h7-a", "t-a", basicPath("A", "B", 40, 7, 7)))
		mustSetup(t, e, setupReq("h7-b", "t-b", basicPath("A", "B", 30, 7, 7)))
		mustSetup(t, e, setupReq("h7-c", "t-c", basicPath("A", "B", 30, 7, 7)))
		mustSetup(t, e, setupReq("h6-x", "t-x", basicPath("A", "B", 20, 6, 6)))

		res, err := e.Setup(setupReq("new", "t-new", basicPath("A", "B", 100, 5, 5)))
		if err != nil {
			t.Fatalf("Setup: %v", err)
		}
		// Shortfall is 20. h7-b/h7-c release 30 each, h7-a releases 40,
		// h6-x releases 20 but belongs to a stronger priority. The exact
		// choice is one 30-unit h7 victim (lowest LSP ID among equals).
		assertLSPIDs(t, res.Preempted, "h7-b")
	})

	t.Run("minimize total then count within same priority", func(t *testing.T) {
		e := newTestEngine(t)
		addBoth(t, e, "A", "B", 300)
		mustSetup(t, e, setupReq("h7-a", "t-a", basicPath("A", "B", 60, 7, 7)))
		mustSetup(t, e, setupReq("h7-b", "t-b", basicPath("A", "B", 40, 7, 7)))
		mustSetup(t, e, setupReq("h7-c", "t-c", basicPath("A", "B", 40, 7, 7)))

		res, err := e.Setup(setupReq("new", "t-new", basicPath("A", "B", 230, 5, 5)))
		if err != nil {
			t.Fatalf("Setup: %v", err)
		}
		// Shortfall is 70. h7-a + one 40 is 100; h7-b + h7-c is 80, which is
		// the minimum total and has two victims.
		assertLSPIDs(t, res.Preempted, "h7-b", "h7-c")
	})
}

func TestPreemptionCannotExceedSetupPriority(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	mustSetup(t, e, setupReq("h5", "t-h5", basicPath("A", "B", 60, 5, 5)))

	if _, err := e.Setup(setupReq("s5", "t-s5", basicPath("A", "B", 50, 5, 5))); !errors.Is(err, ErrNoPath) {
		t.Fatalf("equal priority setup error = %v, want ErrNoPath", err)
	}
	if _, ok := e.LSP("h5"); !ok {
		t.Fatal("h5 must not be preempted by an equal priority setup")
	}

	if _, err := e.Setup(setupReq("s4", "t-s4", basicPath("A", "B", 50, 4, 4))); err != nil {
		t.Fatalf("stronger setup failed: %v", err)
	}
	if _, ok := e.LSP("h5"); ok {
		t.Fatal("h5 should have been preempted by a stronger setup priority")
	}
}

func TestPathFailureDoesNotPreemptEarlierHops(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	addBoth(t, e, "B", "C", 100)

	mustSetup(t, e, setupReq("victim", "t-victim", basicPath("A", "B", 100, 7, 7)))
	mustSetup(t, e, setupReq("nonpre", "t-nonpre", basicPath("B", "C", 100, 0, 0)))

	_, err := e.Setup(setupReq("new", "t-new", basicPath("A", "C", 100, 0, 0)))
	if !errors.Is(err, ErrNoPath) {
		t.Fatalf("Setup error = %v, want ErrNoPath", err)
	}

	if _, ok := e.LSP("victim"); !ok {
		t.Fatal("victim on the feasible first hop was incorrectly preempted")
	}
	if _, ok := e.LSP("new"); ok {
		t.Fatal("new LSP should not exist after path failure")
	}
	ab := mustLedger(t, e, "A-B")
	bc := mustLedger(t, e, "B-C")
	assertBandwidth(t, ab.Reserved[Priority7], 100, "A-B reserved[7]")
	assertBandwidth(t, bc.Reserved[Priority0], 100, "B-C reserved[0]")
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestGlobalPreemptionReleasesVictimOnceAcrossHops(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	addBoth(t, e, "B", "C", 100)

	mustSetup(t, e, setupReq("nonpre-ab", "t-ab", basicPath("A", "B", 80, 0, 0)))
	mustSetup(t, e, setupReq("nonpre-bc", "t-bc", basicPath("B", "C", 80, 0, 0)))
	mustSetup(t, e, setupReq("spanning", "t-spanning", basicPath("A", "C", 20, 7, 7)))

	res, err := e.Setup(setupReq("new", "t-new", basicPath("A", "C", 20, 3, 3)))
	if err != nil {
		t.Fatalf("Setup: %v", err)
	}
	assertLSPIDs(t, res.Preempted, "spanning")
	if _, ok := e.LSP("spanning"); ok {
		t.Fatal("spanning victim should have its entire path released")
	}
	for _, lid := range []LinkID{"A-B", "B-C"} {
		ledger := mustLedger(t, e, lid)
		assertBandwidth(t, ledger.Reserved[Priority0], 80, string(lid)+" reserved[0]")
		assertBandwidth(t, ledger.Reserved[Priority3], 20, string(lid)+" reserved[3]")
		var total Bandwidth
		for _, bw := range ledger.Reserved {
			total += bw
		}
		assertBandwidth(t, total, 100, string(lid)+" total")
	}
}

func TestGlobalPreemptionPrefersSingleSpanningVictim(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	addBoth(t, e, "B", "C", 100)

	mustSetup(t, e, setupReq("nonpre-ab", "t-ab", basicPath("A", "B", 70, 0, 0)))
	mustSetup(t, e, setupReq("nonpre-bc", "t-bc", basicPath("B", "C", 70, 0, 0)))
	mustSetup(t, e, setupReq("spanning", "t-spanning", basicPath("A", "C", 20, 7, 7)))
	mustSetup(t, e, setupReq("ab-only", "t-ab-only", basicPath("A", "B", 10, 7, 7)))
	mustSetup(t, e, setupReq("bc-only", "t-bc-only", basicPath("B", "C", 10, 7, 7)))

	res, err := e.Setup(setupReq("new", "t-new", basicPath("A", "C", 10, 3, 3)))
	if err != nil {
		t.Fatalf("Setup: %v", err)
	}
	// The spanning victim releases 20 on both links for one LSP. The two
	// single-hop victims also release 20 in total, but require two LSPs.
	assertLSPIDs(t, res.Preempted, "spanning")
	if _, ok := e.LSP("spanning"); ok {
		t.Fatal("spanning victim should be removed")
	}
	if _, ok := e.LSP("ab-only"); !ok {
		t.Fatal("ab-only should remain")
	}
	if _, ok := e.LSP("bc-only"); !ok {
		t.Fatal("bc-only should remain")
	}
	for _, lid := range []LinkID{"A-B", "B-C"} {
		ledger := mustLedger(t, e, lid)
		assertBandwidth(t, ledger.Reserved[Priority0], 70, string(lid)+" reserved[0]")
		assertBandwidth(t, ledger.Reserved[Priority7], 10, string(lid)+" reserved[7]")
		assertBandwidth(t, ledger.Reserved[Priority3], 10, string(lid)+" reserved[3]")
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}
