package rsvpte

import "testing"

func newTestEngine(t *testing.T) *Engine {
	t.Helper()
	e := NewEngine()
	if err := e.AddNode("A"); err != nil {
		t.Fatalf("AddNode: %v", err)
	}
	if err := e.AddNode("B"); err != nil {
		t.Fatalf("AddNode: %v", err)
	}
	if err := e.AddNode("C"); err != nil {
		t.Fatalf("AddNode: %v", err)
	}
	if err := e.AddNode("D"); err != nil {
		t.Fatalf("AddNode: %v", err)
	}
	return e
}

func mustAddLink(t *testing.T, e *Engine, l Link) {
	t.Helper()
	if err := e.AddLink(l); err != nil {
		t.Fatalf("AddLink(%s): %v", l.ID, err)
	}
}

func addBoth(t *testing.T, e *Engine, a, b NodeID, capacity Bandwidth) (LinkID, LinkID) {
	t.Helper()
	ab := LinkID(string(a) + "-" + string(b))
	ba := LinkID(string(b) + "-" + string(a))
	mustAddLink(t, e, Link{ID: ab, From: a, To: b, Capacity: capacity, IGPMetric: 1})
	mustAddLink(t, e, Link{ID: ba, From: b, To: a, Capacity: capacity, IGPMetric: 1})
	return ab, ba
}

func addBothWith(t *testing.T, e *Engine, a, b NodeID, capacity Bandwidth, igp, te float64, admin AdminGroup, srlg ...SRLGID) (LinkID, LinkID) {
	t.Helper()
	ab := LinkID(string(a) + "-" + string(b))
	ba := LinkID(string(b) + "-" + string(a))
	mustAddLink(t, e, Link{
		ID: ab, From: a, To: b, Capacity: capacity,
		IGPMetric: igp, TEMetric: te, AdminGroup: admin,
		SRLG: append([]SRLGID(nil), srlg...),
	})
	mustAddLink(t, e, Link{
		ID: ba, From: b, To: a, Capacity: capacity,
		IGPMetric: igp, TEMetric: te, AdminGroup: admin,
		SRLG: append([]SRLGID(nil), srlg...),
	})
	return ab, ba
}

func basicPath(src, dst NodeID, bw Bandwidth, setup, holding Priority) PathRequest {
	return PathRequest{
		Source:          src,
		Destination:     dst,
		Bandwidth:       bw,
		SetupPriority:   setup,
		HoldingPriority: holding,
		Metric:          MetricIGP,
	}
}

func setupReq(id LSPID, tunnel TunnelID, req PathRequest) SetupRequest {
	return SetupRequest{ID: id, TunnelID: tunnel, PathRequest: req}
}

func mustSetup(t *testing.T, e *Engine, req SetupRequest) *SetupResult {
	t.Helper()
	res, err := e.Setup(req)
	if err != nil {
		t.Fatalf("Setup(%s): %v", req.ID, err)
	}
	return res
}

func mustLedger(t *testing.T, e *Engine, id LinkID) Ledger {
	t.Helper()
	l, ok := e.Ledger(id)
	if !ok {
		t.Fatalf("missing ledger for %s", id)
	}
	return l
}

func assertBandwidth(t *testing.T, got, want Bandwidth, what string) {
	t.Helper()
	if !bandwidthEQ(got, want) {
		t.Fatalf("%s = %s, want %s", what, got, want)
	}
}

func assertUnreserved(t *testing.T, e *Engine, id LinkID, want [8]Bandwidth) {
	t.Helper()
	got := mustLedger(t, e, id)
	for p := 0; p < 8; p++ {
		if !bandwidthEQ(got.UnreservedBandwidth[p], want[p]) {
			t.Fatalf("%s unreserved[%d] = %s, want %s", id, p, got.UnreservedBandwidth[p], want[p])
		}
	}
}

func assertLinks(t *testing.T, got []LinkID, want ...LinkID) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("links = %v, want %v", got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("links = %v, want %v", got, want)
		}
	}
}

func assertLSPIDs(t *testing.T, got []LSPID, want ...LSPID) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("LSP IDs = %v, want %v", got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("LSP IDs = %v, want %v", got, want)
		}
	}
}
