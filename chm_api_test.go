package chm_test

import (
	"testing"

	chm "formal.local/w03-1607a116db"
)

// TestExportedAPISurface exercises the public API exactly as an importing
// gateway package would.
func TestExportedAPISurface(t *testing.T) {
	policy := chm.DefaultPolicy()
	if policy.MaxInflationRatio <= 0 || policy.MaxPathBytes <= 0 {
		t.Fatalf("DefaultPolicy not populated: %+v", policy)
	}

	rep, err := chm.InspectChm(nil, chm.ChmPolicy{})
	if err != nil {
		t.Fatalf("InspectChm(nil) error: %v", err)
	}
	if rep == nil {
		t.Fatal("nil report")
	}
	var _ *chm.ChmReport = rep
	var _ chm.ChmPolicy = policy
	var _ chm.ChmFinding = chm.ChmFinding{Code: chm.CodeItsfMagicMismatch}

	if !rep.HasCode(chm.CodeItsfHeaderTruncated) {
		t.Fatalf("nil input should report ITSF_HEADER_TRUNCATED, got %+v", rep.Findings)
	}
	if got := rep.FindingsWithCode(chm.CodeItsfHeaderTruncated); len(got) != 1 {
		t.Fatalf("FindingsWithCode returned %d", len(got))
	}
	if rep.MaxSeverity() != chm.SeverityCritical {
		t.Fatalf("nil input max severity=%s want critical", rep.MaxSeverity())
	}
	if !rep.Blocked {
		t.Fatal("critical findings should mark report blocked")
	}

	// A non-CHM blob must still produce a structured report, not an error.
	garbage := make([]byte, 128)
	for i := range garbage {
		garbage[i] = 'Z'
	}
	rep2, err := chm.InspectChm(garbage, policy)
	if err != nil || rep2 == nil {
		t.Fatalf("garbage input: rep=%v err=%v", rep2, err)
	}
	if !rep2.HasCode(chm.CodeItsfMagicMismatch) {
		t.Fatalf("garbage should report magic mismatch, codes=%v", rep2.Summary.ByCode)
	}
}

func TestSeverityString(t *testing.T) {
	cases := map[chm.Severity]string{
		chm.SeverityInfo:     "info",
		chm.SeverityLow:      "low",
		chm.SeverityMedium:   "medium",
		chm.SeverityHigh:     "high",
		chm.SeverityCritical: "critical",
	}
	for sev, want := range cases {
		if got := sev.String(); got != want {
			t.Errorf("severity %d string=%q want %q", sev, got, want)
		}
	}
}
