package rsocket

import (
	"errors"
	"testing"
)

type fakeClock struct{ t int64 }

func (c *fakeClock) now() int64 { return c.t }

func TestLeaseAdmissionBudgetAndTTLBoundary(t *testing.T) {
	clk := &fakeClock{t: 1_000}
	cw := &testWriter{}
	client, err := NewSession(Options{
		Role: RoleClient, Writer: cw, LeaseEnabled: true, Clock: clk.now,
	})
	if err != nil {
		t.Fatal(err)
	}

	// No lease granted yet.
	if _, err := client.OpenRequestResponse(nil, nil); !errors.Is(err, ErrLeaseExpired) {
		t.Fatalf("missing lease: %v", err)
	}

	lease := &LeaseFrame{TTLMillis: 100, Requests: 2}
	wire, _ := EncodeFrame(lease)
	if _, err := client.Handle(wire); err != nil {
		t.Fatal(err)
	}
	if got := client.Lease().Remaining(); got != 2 {
		t.Fatalf("remaining: %d", got)
	}

	if _, err := client.OpenRequestResponse(nil, nil); err != nil {
		t.Fatalf("first admit: %v", err)
	}
	if _, err := client.OpenRequestResponse(nil, nil); err != nil {
		t.Fatalf("second admit: %v", err)
	}
	if _, err := client.OpenRequestResponse(nil, nil); !errors.Is(err, ErrLeaseExhausted) {
		t.Fatalf("budget exhausted: %v", err)
	}

	// Renewed lease replaces the budget.
	if _, err := client.Handle(mustEncode(t, &LeaseFrame{TTLMillis: 50, Requests: 3})); err != nil {
		t.Fatal(err)
	}
	if got := client.Lease().Remaining(); got != 3 {
		t.Fatalf("renewed budget: %d", got)
	}

	// Boundary: now == expiry is considered expired.
	clk.t = 1_000 + 50
	if _, err := client.OpenRequestResponse(nil, nil); !errors.Is(err, ErrLeaseExpired) {
		t.Fatalf("expiry boundary: %v", err)
	}
	if client.Lease().Remaining() != 0 {
		t.Fatal("expired lease remaining must be zero")
	}
}

func TestLeaseDisabled(t *testing.T) {
	p := newPair(t, 0, false)
	if p.client.LeaseEnabled() {
		t.Fatal("lease should default off")
	}
	if _, err := p.client.OpenRequestResponse(nil, nil); err != nil {
		t.Fatalf("no lease blocking expected: %v", err)
	}
}

func TestServerLeaseGrantDoesNotConsumeOwnBudget(t *testing.T) {
	clk := &fakeClock{}
	sw := &testWriter{}
	server, err := NewSession(Options{
		Role: RoleServer, Writer: sw, LeaseEnabled: true, Clock: clk.now,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := server.GrantLease(1_000, 5, nil); err != nil {
		t.Fatal(err)
	}
	if server.Lease().Remaining() != 0 {
		t.Fatal("granting a lease must not mutate the sender's own budget")
	}
	if sw.count() != 1 {
		t.Fatalf("lease frame written: %d", sw.count())
	}
}

func TestLeaseBudgetDeductedPerInteraction(t *testing.T) {
	clk := &fakeClock{t: 0}
	cw := &testWriter{}
	client, _ := NewSession(Options{
		Role: RoleClient, Writer: cw, LeaseEnabled: true, Clock: clk.now,
	})
	if _, err := client.Handle(mustEncode(t, &LeaseFrame{
		TTLMillis: 1000, Requests: 3,
	})); err != nil {
		t.Fatal(err)
	}
	if _, err := client.OpenRequestStream(2, nil, nil); err != nil {
		t.Fatal(err)
	}
	if _, err := client.OpenRequestChannel(2, false, nil, nil); err != nil {
		t.Fatal(err)
	}
	if got := client.Lease().Remaining(); got != 1 {
		t.Fatalf("remaining after two interactions: %d", got)
	}
}

func TestSetupEnablesLease(t *testing.T) {
	p := newPair(t, 0, false)
	setup := mustEncode(t, &SetupFrame{
		Lease:        true,
		VersionMajor: 1,
		DataMIME:     "binary",
	})
	if _, err := p.server.Handle(setup); err != nil {
		t.Fatal(err)
	}
	if !p.server.LeaseEnabled() || p.server.Setup() == nil {
		t.Fatal("setup lease flag must enable lease mode")
	}
	if _, err := p.server.OpenRequestResponse(nil, nil); !errors.Is(err, ErrLeaseExpired) {
		t.Fatalf("missing lease must block: %v", err)
	}

	state := NewLeaseState((&fakeClock{t: 0}).now)
	state.Grant(10, 1)
	state.Reset()
	if state.Remaining() != 0 {
		t.Fatal("reset must clear the granted lease")
	}
}
