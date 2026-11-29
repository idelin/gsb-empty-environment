package rsvpte

import (
	"errors"
	"testing"
)

func TestEightLevelUnreservedBandwidthLedger(t *testing.T) {
	e := newTestEngine(t)
	ab, _ := addBoth(t, e, "A", "B", 100)

	mustSetup(t, e, setupReq("h2", "t-h2", basicPath("A", "B", 10, Priority2, Priority2)))
	mustSetup(t, e, setupReq("h5", "t-h5", basicPath("A", "B", 20, Priority5, Priority5)))
	mustSetup(t, e, setupReq("h7", "t-h7", basicPath("A", "B", 30, Priority7, Priority7)))

	ledger := mustLedger(t, e, ab)
	assertBandwidth(t, ledger.Reserved[Priority2], 10, "reserved[2]")
	assertBandwidth(t, ledger.Reserved[Priority5], 20, "reserved[5]")
	assertBandwidth(t, ledger.Reserved[Priority7], 30, "reserved[7]")
	assertUnreserved(t, e, ab, [8]Bandwidth{
		100, 100, 90, 90, 90, 70, 70, 40,
	})

	if err := e.Teardown("h5"); err != nil {
		t.Fatalf("Teardown: %v", err)
	}
	assertUnreserved(t, e, ab, [8]Bandwidth{
		100, 100, 90, 90, 90, 90, 90, 60,
	})

	if _, err := e.TeardownTunnel("t-h2"); err != nil {
		t.Fatalf("TeardownTunnel: %v", err)
	}
	if _, ok := e.LSP("h2"); ok {
		t.Fatal("h2 should be gone")
	}
	assertUnreserved(t, e, ab, [8]Bandwidth{
		100, 100, 100, 100, 100, 100, 100, 70,
	})
	if err := e.Refresh(); err != nil {
		t.Fatalf("Refresh: %v", err)
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestPriorityAndRequestValidation(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)

	tests := []struct {
		name string
		req  SetupRequest
		want error
	}{
		{
			name: "setup weaker than holding",
			req:  setupReq("bad1", "t1", basicPath("A", "B", 10, Priority6, Priority7)),
			want: ErrPriority,
		},
		{
			name: "setup priority out of range",
			req:  setupReq("bad2", "t2", basicPath("A", "B", 10, Priority(8), Priority7)),
			want: ErrPriority,
		},
		{
			name: "holding priority out of range",
			req:  setupReq("bad3", "t3", basicPath("A", "B", 10, Priority7, Priority(8))),
			want: ErrPriority,
		},
		{
			name: "zero bandwidth",
			req:  setupReq("bad4", "t4", basicPath("A", "B", 0, Priority0, Priority0)),
			want: ErrBandwidth,
		},
		{
			name: "same endpoint",
			req:  setupReq("bad5", "t5", basicPath("A", "A", 10, Priority0, Priority0)),
			want: ErrSameEndpoint,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if _, err := e.Setup(tt.req); !errors.Is(err, tt.want) {
				t.Fatalf("Setup error = %v, want %v", err, tt.want)
			}
		})
	}

	if _, err := e.ComputePath(PathRequest{
		Source: "A", Destination: "B", Bandwidth: 10,
		SetupPriority: 0, HoldingPriority: 0, MaxHops: -1, Metric: MetricIGP,
	}); !errors.Is(err, ErrInvalidRequest) {
		t.Fatalf("negative max hops error = %v", err)
	}
}

func TestDuplicateTunnelAndLSPRejected(t *testing.T) {
	e := newTestEngine(t)
	addBoth(t, e, "A", "B", 100)
	mustSetup(t, e, setupReq("l1", "t1", basicPath("A", "B", 10, 0, 0)))

	if _, err := e.Setup(setupReq("l2", "t1", basicPath("A", "B", 10, 0, 0))); !errors.Is(err, ErrTunnelExists) {
		t.Fatalf("duplicate tunnel error = %v", err)
	}
	if _, err := e.Setup(setupReq("l1", "t2", basicPath("A", "B", 10, 0, 0))); !errors.Is(err, ErrDuplicateLSP) {
		t.Fatalf("duplicate LSP error = %v", err)
	}
}
