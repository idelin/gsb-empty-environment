package tailsampling

import (
	"fmt"
	"testing"
)

func testSpan(traceID, spanID, parentID string, start, end int64, domain string) Span {
	return Span{
		TraceID:      traceID,
		SpanID:       spanID,
		ParentSpanID: parentID,
		Name:         spanID,
		StartTime:    start,
		EndTime:      end,
		ClockDomain:  domain,
	}
}

func mustAdd(t *testing.T, trace *Trace, span Span) {
	t.Helper()
	if err := trace.AddSpan(span); err != nil {
		t.Fatalf("AddSpan(%s): %v", span.SpanID, err)
	}
}

func hasDiagnostic(trace *Trace, code string) bool {
	for _, diagnostic := range trace.Diagnostics() {
		if diagnostic.Code == code {
			return true
		}
	}
	return false
}

func TestOutOfOrderOrphanStitching(t *testing.T) {
	trace := NewTrace("trace-1")

	// Two branches of an orphan subtree arrive before their parent, and the
	// common parent arrives last.
	mustAdd(t, trace, testSpan("trace-1", "g1", "c1", 300, 340, "host-a"))
	mustAdd(t, trace, testSpan("trace-1", "g2", "c1", 350, 390, "host-a"))
	mustAdd(t, trace, testSpan("trace-1", "c2a", "c2", 500, 540, "host-a"))

	if pending := trace.PendingOrphans(); len(pending) != 3 {
		t.Fatalf("pending orphans = %v, want 3 branches", pending)
	}
	if _, ok := trace.RootSpan(); ok {
		t.Fatal("an orphan-only trace should not report a settled root")
	}
	if !hasDiagnostic(trace, DiagnosticOrphanPending) {
		t.Fatal("expected orphan_pending diagnostic while parents are missing")
	}

	mustAdd(t, trace, testSpan("trace-1", "c1", "root", 260, 420, "host-a"))
	mustAdd(t, trace, testSpan("trace-1", "c2", "root", 440, 560, "host-a"))
	if pending := trace.PendingOrphans(); len(pending) != 2 || pending[0] != "c1" || pending[1] != "c2" {
		t.Fatalf("pending orphans after child arrival = %v", pending)
	}

	mustAdd(t, trace, testSpan("trace-1", "root", "", 200, 600, "host-a"))
	if pending := trace.PendingOrphans(); len(pending) != 0 {
		t.Fatalf("pending orphans after root arrival = %v", pending)
	}
	if hasDiagnostic(trace, DiagnosticOrphanPending) {
		t.Fatal("orphan_pending diagnostic should disappear after attachment")
	}

	root, ok := trace.RootSpan()
	if !ok || root.SpanID != "root" {
		t.Fatalf("root = %#v, ok = %v", root, ok)
	}
	if trace.SpanCount() != 6 {
		t.Fatalf("span count = %d", trace.SpanCount())
	}
	for _, spanID := range []string{"g1", "g2", "c2a"} {
		span, ok := trace.Span(spanID)
		if !ok {
			t.Fatalf("missing span %s", spanID)
		}
		if span.Orphan {
			t.Fatalf("span %s should be attached", spanID)
		}
	}
	if !hasDiagnostic(trace, DiagnosticOrphanAttached) {
		t.Fatal("expected orphan_attached diagnostics when parents arrive")
	}
}

func TestCycleReferenceIsBrokenWithoutLooping(t *testing.T) {
	trace := NewTrace("trace-cycle")
	mustAdd(t, trace, testSpan("trace-cycle", "a", "b", 10, 20, ""))
	mustAdd(t, trace, testSpan("trace-cycle", "b", "a", 12, 18, ""))

	b, ok := trace.Span("b")
	if !ok {
		t.Fatal("missing span b")
	}
	if !b.CycleDetected {
		t.Fatal("b should be marked as a cycle reference")
	}
	if b.BrokenParentSpanID != "a" {
		t.Fatalf("broken parent = %q, want a", b.BrokenParentSpanID)
	}
	if b.ParentSpanID != "" {
		t.Fatalf("cycle edge was not detached: %q", b.ParentSpanID)
	}
	a, _ := trace.Span("a")
	if a.ParentSpanID != "b" || a.CycleDetected {
		t.Fatalf("valid edge a->b should remain: %#v", a)
	}
	root, ok := trace.RootSpan()
	if !ok || root.SpanID != "b" {
		t.Fatalf("root = %#v, ok = %v", root, ok)
	}
	if !hasDiagnostic(trace, DiagnosticCycle) {
		t.Fatal("expected cycle diagnostic")
	}
}

func TestThreeSpanCycleAndSelfParent(t *testing.T) {
	trace := NewTrace("trace-3cycle")
	mustAdd(t, trace, testSpan("trace-3cycle", "a", "c", 1, 2, ""))
	mustAdd(t, trace, testSpan("trace-3cycle", "b", "a", 2, 3, ""))
	mustAdd(t, trace, testSpan("trace-3cycle", "c", "b", 3, 4, ""))

	c, _ := trace.Span("c")
	if !c.CycleDetected || c.ParentSpanID != "" {
		t.Fatalf("newly closing edge should be broken: %#v", c)
	}
	if root, ok := trace.RootSpan(); !ok || root.SpanID != "c" {
		t.Fatalf("root = %#v, ok = %v", root, ok)
	}
	if trace.SpanCount() != 3 {
		t.Fatalf("span count = %d", trace.SpanCount())
	}
	if !hasDiagnostic(trace, DiagnosticCycle) {
		t.Fatal("expected cycle diagnostic")
	}

	self := NewTrace("trace-self")
	mustAdd(t, self, testSpan("trace-self", "s", "s", 1, 2, ""))
	s, _ := self.Span("s")
	if !s.CycleDetected || s.BrokenParentSpanID != "s" || s.ParentSpanID != "" {
		t.Fatalf("self-parent should be detached: %#v", s)
	}
}

func TestDuplicateSpanIsRejected(t *testing.T) {
	trace := NewTrace("trace-dup")
	mustAdd(t, trace, testSpan("trace-dup", "a", "", 1, 2, ""))
	if err := trace.AddSpan(testSpan("trace-dup", "a", "", 1, 2, "")); err == nil {
		t.Fatal("duplicate span should be rejected")
	}
}

func TestClockSkewMinimumCorrection(t *testing.T) {
	trace := NewTrace("trace-clock-early")
	mustAdd(t, trace, testSpan("trace-clock-early", "parent", "", 1000, 2000, "host-a"))
	mustAdd(t, trace, testSpan("trace-clock-early", "child", "parent", 100, 900, "host-b"))

	child, _ := trace.Span("child")
	parent, _ := trace.Span("parent")
	if child.ClockOffset != 900 {
		t.Fatalf("child offset = %d, want minimal +900", child.ClockOffset)
	}
	if child.CorrectedStartTime != 1000 || child.CorrectedEndTime != 1800 {
		t.Fatalf("corrected child = [%d,%d]", child.CorrectedStartTime, child.CorrectedEndTime)
	}
	if child.CorrectedStartTime < parent.CorrectedStartTime || child.CorrectedEndTime > parent.CorrectedEndTime {
		t.Fatalf("corrected child is not contained in parent")
	}
	if !hasDiagnostic(trace, DiagnosticClockSkewCorrected) {
		t.Fatal("expected clock_skew_corrected diagnostic")
	}
}

func TestClockSkewCorrectsLateEndAndKeepsSiblingOffsets(t *testing.T) {
	trace := NewTrace("trace-clock-late")
	mustAdd(t, trace, testSpan("trace-clock-late", "parent", "", 1000, 2000, "host-a"))
	mustAdd(t, trace, testSpan("trace-clock-late", "c1", "parent", 100, 500, "host-b"))
	mustAdd(t, trace, testSpan("trace-clock-late", "c2", "parent", 600, 900, "host-b"))

	c1, _ := trace.Span("c1")
	c2, _ := trace.Span("c2")
	if c1.ClockOffset != 900 || c2.ClockOffset != 900 {
		t.Fatalf("siblings should share a clock offset: c1=%d c2=%d", c1.ClockOffset, c2.ClockOffset)
	}
	if c2.CorrectedStartTime-c1.CorrectedStartTime != c2.StartTime-c1.StartTime {
		t.Fatalf("relative sibling offset changed: raw=%d corrected=%d",
			c2.StartTime-c1.StartTime, c2.CorrectedStartTime-c1.CorrectedStartTime)
	}
	if c1.CorrectedEndTime > c2.CorrectedStartTime {
		t.Fatal("ordering within the clock domain was not preserved")
	}

	late := NewTrace("trace-clock-late-end")
	mustAdd(t, late, testSpan("trace-clock-late-end", "parent", "", 1000, 2000, "host-a"))
	mustAdd(t, late, testSpan("trace-clock-late-end", "child", "parent", 1500, 2500, "host-b"))
	child, _ := late.Span("child")
	if child.ClockOffset != -500 {
		t.Fatalf("child offset = %d, want -500", child.ClockOffset)
	}
	if child.CorrectedStartTime != 1000 || child.CorrectedEndTime != 2000 {
		t.Fatalf("corrected child = [%d,%d]", child.CorrectedStartTime, child.CorrectedEndTime)
	}
}

func TestClockSkewNestedDomains(t *testing.T) {
	trace := NewTrace("trace-clock-nested")
	mustAdd(t, trace, testSpan("trace-clock-nested", "root", "", 0, 1000, "host-a"))
	mustAdd(t, trace, testSpan("trace-clock-nested", "child", "root", 400, 900, "host-b"))
	mustAdd(t, trace, testSpan("trace-clock-nested", "grandchild", "child", 10, 500, "host-c"))

	child, _ := trace.Span("child")
	grandchild, _ := trace.Span("grandchild")
	if child.ClockOffset != 0 {
		t.Fatalf("child offset = %d, want 0", child.ClockOffset)
	}
	if grandchild.ClockOffset != 390 {
		t.Fatalf("grandchild offset = %d, want 390", grandchild.ClockOffset)
	}
	if grandchild.CorrectedStartTime != 400 || grandchild.CorrectedEndTime != 890 {
		t.Fatalf("corrected grandchild = [%d,%d]", grandchild.CorrectedStartTime, grandchild.CorrectedEndTime)
	}
}

func TestRPCClientServerPairConstraints(t *testing.T) {
	trace := NewTrace("trace-rpc")
	client := testSpan("trace-rpc", "client", "", 1000, 2000, "caller")
	client.Kind = KindClient
	client.RPCID = "rpc-1"
	server := testSpan("trace-rpc", "server", "", 100, 700, "callee")
	server.Kind = KindServer
	server.RPCID = "rpc-1"
	mustAdd(t, trace, server)
	mustAdd(t, trace, client)

	clientSpan, _ := trace.Span("client")
	serverSpan, _ := trace.Span("server")
	if serverSpan.ClockOffset != 900 {
		t.Fatalf("server offset = %d, want 900", serverSpan.ClockOffset)
	}
	if serverSpan.CorrectedStartTime < clientSpan.CorrectedStartTime {
		t.Fatal("request delay became negative")
	}
	if serverSpan.CorrectedEndTime > clientSpan.CorrectedEndTime {
		t.Fatal("response delay became negative")
	}
}

func TestRPCInfeasiblePairIsDiagnosed(t *testing.T) {
	trace := NewTrace("trace-rpc-bad")
	client := testSpan("trace-rpc-bad", "client", "", 1000, 1100, "caller")
	client.Kind = KindClient
	client.RPCID = "rpc-bad"
	server := testSpan("trace-rpc-bad", "server", "", 900, 2000, "callee")
	server.Kind = KindServer
	server.RPCID = "rpc-bad"
	mustAdd(t, trace, client)
	mustAdd(t, trace, server)

	if !hasDiagnostic(trace, DiagnosticRPCInfeasible) {
		t.Fatal("expected rpc_pair_infeasible diagnostic")
	}
}

func TestLongChildRunsAreAllDiagnosed(t *testing.T) {
	trace := NewTrace("trace-long")
	mustAdd(t, trace, testSpan("trace-long", "parent", "", 1000, 2000, "host-a"))
	mustAdd(t, trace, testSpan("trace-long", "child", "parent", 800, 2400, "host-b"))
	if !hasDiagnostic(trace, DiagnosticClockSkewInfeasible) &&
		!hasDiagnostic(trace, DiagnosticContainmentViolated) {
		t.Fatal("an unfittable child should produce a diagnostic")
	}
}

func TestDiagnosticsDoNotGrowUnboundedOnRepeatedResolve(t *testing.T) {
	trace := NewTrace("trace-diag")
	parent := testSpan("trace-diag", "parent", "", 1000, 2000, "host-a")
	child := testSpan("trace-diag", "child", "parent", 800, 2400, "host-b")
	mustAdd(t, trace, parent)
	for i := 0; i < 50; i++ {
		mustAdd(t, trace, testSpan("trace-diag", fmt.Sprintf("filler-%d", i), "parent", 1100, 1200, "host-a"))
	}
	mustAdd(t, trace, child)
	count := 0
	for _, diagnostic := range trace.Diagnostics() {
		if diagnostic.Code == DiagnosticClockSkewInfeasible || diagnostic.Code == DiagnosticContainmentViolated {
			count++
		}
	}
	if count > 4 {
		t.Fatalf("diagnostics grew on repeated resolves: %d", count)
	}
}
