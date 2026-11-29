package rsvpte

import (
	"errors"
	"testing"
)

func TestCSPFMetricSelectionAndMaxHops(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1, TEMetric: 10})
	mustAddLink(t, e, Link{ID: "B-C", From: "B", To: "C", Capacity: 100, IGPMetric: 1, TEMetric: 10})
	mustAddLink(t, e, Link{ID: "A-D", From: "A", To: "D", Capacity: 100, IGPMetric: 10, TEMetric: 1})
	mustAddLink(t, e, Link{ID: "D-C", From: "D", To: "C", Capacity: 100, IGPMetric: 10, TEMetric: 1})

	req := basicPath("A", "C", 10, 0, 0)
	igp, err := e.ComputePath(req)
	if err != nil {
		t.Fatalf("ComputePath IGP: %v", err)
	}
	assertLinks(t, igp.Links, "A-B", "B-C")
	if igp.Hops != 2 || igp.Metric != 2 {
		t.Fatalf("IGP path = %+v, want 2 hops/metric 2", igp)
	}

	req.Metric = MetricTE
	te, err := e.ComputePath(req)
	if err != nil {
		t.Fatalf("ComputePath TE: %v", err)
	}
	assertLinks(t, te.Links, "A-D", "D-C")
	if te.Hops != 2 || te.Metric != 2 {
		t.Fatalf("TE path = %+v, want 2 hops/metric 2", te)
	}

	req.MaxHops = 1
	if _, err := e.ComputePath(req); !errors.Is(err, ErrNoPath) {
		t.Fatalf("max hops 1 error = %v, want ErrNoPath", err)
	}
	req.MaxHops = 2
	if _, err := e.ComputePath(req); err != nil {
		t.Fatalf("max hops 2: %v", err)
	}
}

func TestAdminGroupFiltering(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1, AdminGroup: 0x1})
	mustAddLink(t, e, Link{ID: "B-C", From: "B", To: "C", Capacity: 100, IGPMetric: 1, AdminGroup: 0x2})
	mustAddLink(t, e, Link{ID: "A-D", From: "A", To: "D", Capacity: 100, IGPMetric: 10, AdminGroup: 0x4 | 0x8})
	mustAddLink(t, e, Link{ID: "D-C", From: "D", To: "C", Capacity: 100, IGPMetric: 10, AdminGroup: 0x4 | 0x8})

	tests := []struct {
		name   string
		filter AdminGroupFilter
		want   []LinkID
		noPath bool
	}{
		{name: "no filter", filter: AdminGroupFilter{}, want: []LinkID{"A-B", "B-C"}},
		{name: "include any", filter: AdminGroupFilter{IncludeAny: 0x4}, want: []LinkID{"A-D", "D-C"}},
		{name: "include all", filter: AdminGroupFilter{IncludeAll: 0x8}, want: []LinkID{"A-D", "D-C"}},
		{name: "exclude any", filter: AdminGroupFilter{ExcludeAny: 0x1}, want: []LinkID{"A-D", "D-C"}},
		{name: "include any covers both links", filter: AdminGroupFilter{IncludeAny: 0x3}, want: []LinkID{"A-B", "B-C"}},
		{name: "no matching color", filter: AdminGroupFilter{IncludeAny: 0x10}, noPath: true},
		{name: "include all not present", filter: AdminGroupFilter{IncludeAll: 0x3}, noPath: true},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			req := basicPath("A", "C", 10, 0, 0)
			req.AdminGroups = tt.filter
			got, err := e.ComputePath(req)
			if tt.noPath {
				if !errors.Is(err, ErrNoPath) {
					t.Fatalf("error = %v, want ErrNoPath", err)
				}
				return
			}
			if err != nil {
				t.Fatalf("ComputePath: %v", err)
			}
			assertLinks(t, got.Links, tt.want...)
		})
	}
}

func TestAdminGroupMatches(t *testing.T) {
	link := AdminGroup(0b1010)
	tests := []struct {
		filter AdminGroupFilter
		want   bool
	}{
		{AdminGroupFilter{}, true},
		{AdminGroupFilter{IncludeAny: 0b0010}, true},
		{AdminGroupFilter{IncludeAny: 0b0101}, false},
		{AdminGroupFilter{IncludeAll: 0b1010}, true},
		{AdminGroupFilter{IncludeAll: 0b1110}, false},
		{AdminGroupFilter{ExcludeAny: 0b0010}, false},
		{AdminGroupFilter{ExcludeAny: 0b0101}, true},
	}
	for _, tt := range tests {
		if got := tt.filter.Matches(link); got != tt.want {
			t.Fatalf("Matches(%+v) = %v, want %v", tt.filter, got, tt.want)
		}
	}
}

func TestSRLGExclusionAndDisjointness(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1, SRLG: []SRLGID{1}})
	mustAddLink(t, e, Link{ID: "B-C", From: "B", To: "C", Capacity: 100, IGPMetric: 1, SRLG: []SRLGID{2}})
	mustAddLink(t, e, Link{ID: "A-D", From: "A", To: "D", Capacity: 100, IGPMetric: 10, SRLG: []SRLGID{3}})
	mustAddLink(t, e, Link{ID: "D-C", From: "D", To: "C", Capacity: 100, IGPMetric: 10, SRLG: []SRLGID{4}})

	mustSetup(t, e, setupReq("protected", "t-protected", basicPath("A", "C", 10, 0, 0)))
	old, _ := e.LSP("protected")
	assertLinks(t, old.Links, "A-B", "B-C")

	for _, tt := range []struct {
		name string
		req  PathRequest
	}{
		{
			name: "direct SRLG exclusion",
			req: func() PathRequest {
				r := basicPath("A", "C", 10, 0, 0)
				r.ExcludeSRLG = NewSRLGSet(1)
				return r
			}(),
		},
		{
			name: "disjoint from LSP",
			req: func() PathRequest {
				r := basicPath("A", "C", 10, 0, 0)
				r.SRLGDisjointFrom = []LSPID{"protected"}
				return r
			}(),
		},
		{
			name: "disjoint from tunnel",
			req: func() PathRequest {
				r := basicPath("A", "C", 10, 0, 0)
				r.SRLGDisjointTunnels = []TunnelID{"t-protected"}
				return r
			}(),
		},
	} {
		t.Run(tt.name, func(t *testing.T) {
			got, err := e.ComputePath(tt.req)
			if err != nil {
				t.Fatalf("ComputePath: %v", err)
			}
			assertLinks(t, got.Links, "A-D", "D-C")
		})
	}

	unknown := basicPath("A", "C", 10, 0, 0)
	unknown.SRLGDisjointFrom = []LSPID{"missing"}
	if _, err := e.ComputePath(unknown); !errors.Is(err, ErrUnknownLSP) {
		t.Fatalf("missing disjoint LSP error = %v", err)
	}
}

func TestSRLGDisjointnessCanExhaustAllPaths(t *testing.T) {
	e := newTestEngine(t)
	mustAddLink(t, e, Link{ID: "A-B", From: "A", To: "B", Capacity: 100, IGPMetric: 1, SRLG: []SRLGID{7}})
	mustAddLink(t, e, Link{ID: "B-C", From: "B", To: "C", Capacity: 100, IGPMetric: 1, SRLG: []SRLGID{8}})
	mustAddLink(t, e, Link{ID: "A-D", From: "A", To: "D", Capacity: 100, IGPMetric: 10, SRLG: []SRLGID{7}})
	mustAddLink(t, e, Link{ID: "D-C", From: "D", To: "C", Capacity: 100, IGPMetric: 10, SRLG: []SRLGID{9}})

	req := basicPath("A", "C", 10, 0, 0)
	req.ExcludeSRLG = NewSRLGSet(7)
	if _, err := e.ComputePath(req); !errors.Is(err, ErrNoPath) {
		t.Fatalf("error = %v, want ErrNoPath", err)
	}
}
