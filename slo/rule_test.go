package slo_test

import (
	"math"
	"testing"
	"time"

	"prescreen.local/ps-d69247a44e/slo"
)

// fillOffsets fills buckets at eval+offset minutes with {total,good}.
func fillOffsets(t *testing.T, store *slo.Store, eval time.Time, counts map[int][2]int64) {
	t.Helper()
	for offset, counters := range counts {
		minute := eval.Add(time.Duration(offset) * time.Minute)
		if report := store.Ingest(minute, counters[0], counters[1]); !report.Accepted {
			t.Fatalf("ingest offset %d (%v) rejected: %+v", offset, minute, report)
		}
	}
}

func bulkStore(eval time.Time) *slo.Store {
	return slo.NewStore(slo.NewVirtualClock(eval), slo.WithGrace(30*24*time.Hour), slo.WithRingCapacity(20000))
}

func dualPair(short, long time.Duration, shortThreshold, longThreshold float64, minEvents int64) slo.WindowPair {
	return slo.WindowPair{
		Name:               "dual",
		Short:              short,
		Long:               long,
		ShortBurnThreshold: shortThreshold,
		LongBurnThreshold:  longThreshold,
		MinEvents:          minEvents,
	}
}

func TestDualWindowBothMustExceedThresholds(t *testing.T) {
	eval := utcDate(2026, 1, 15, 12, 5)
	rule := &slo.Rule{
		ID:       "mwmb",
		Service:  "checkout",
		Severity: slo.SeverityPage,
		Target:   0.5, // budget 0.5 keeps boundary math exact
		Pairs:    []slo.WindowPair{dualPair(5*time.Minute, time.Hour, 1, 1, 1000)},
	}
	if err := rule.Validate(); err != nil {
		t.Fatalf("rule invalid: %v", err)
	}

	// Scenario A: the 5m short window is hot (80% errors -> burn 1.6)
	// but the 1h long window is diluted by 55 healthy minutes
	// (long burn ~0.152). The rule must NOT trigger.
	storeA := bulkStore(eval)
	dataA := make(map[int][2]int64)
	for offset := -5; offset <= -1; offset++ {
		dataA[offset] = [2]int64{100, 20} // 80 errors
	}
	for offset := -60; offset <= -6; offset++ {
		dataA[offset] = [2]int64{100, 99} // 1 error
	}
	fillOffsets(t, storeA, eval, dataA)
	evalA := slo.EvaluateRule(rule, storeA, eval)
	pairA := evalA.Pairs[0]
	if evalA.Triggered || pairA.Fired {
		t.Fatalf("long window not exceeding must block firing: %+v", pairA)
	}
	if pairA.NotFiringReason != slo.ReasonLongBurn {
		t.Fatalf("reason = %q, want %q", pairA.NotFiringReason, slo.ReasonLongBurn)
	}
	if !pairA.ShortExceeded || pairA.LongExceeded {
		t.Fatalf("expected short exceeded / long not: short=%v long=%v", pairA.ShortExceeded, pairA.LongExceeded)
	}
	if math.Abs(pairA.Short.BurnRate-1.6) > 1e-12 {
		t.Fatalf("short burn = %v want 1.6", pairA.Short.BurnRate)
	}
	wantLongBurn := 910.0 / 6000.0 // (455 errors / 6000 total) / 0.5 budget
	if math.Abs(pairA.Long.BurnRate-wantLongBurn) > 1e-12 {
		t.Fatalf("long burn = %v want %v", pairA.Long.BurnRate, wantLongBurn)
	}
	if !pairA.LongEnough {
		t.Fatalf("long total 6000 must meet MinEvents 1000")
	}

	// Scenario B: every long-window minute is hot -> both windows exceed
	// and the sample gate passes -> rule triggers with matched pair.
	storeB := bulkStore(eval)
	dataB := make(map[int][2]int64)
	for offset := -60; offset <= -1; offset++ {
		dataB[offset] = [2]int64{100, 20}
	}
	fillOffsets(t, storeB, eval, dataB)
	evalB := slo.EvaluateRule(rule, storeB, eval)
	if !evalB.Triggered || !evalB.Pairs[0].Fired {
		t.Fatalf("both windows hot must trigger: %+v", evalB.Pairs[0])
	}
	names := evalB.MatchedPairNames()
	if len(names) != 1 || names[0] != "dual" {
		t.Fatalf("matched pairs = %v, want [dual]", names)
	}
}

func TestStrictThresholdEqualityBoundary(t *testing.T) {
	eval := utcDate(2026, 1, 15, 12, 2)
	rule := &slo.Rule{
		ID:       "boundary",
		Service:  "svc",
		Severity: slo.SeverityTicket,
		Target:   0.5,
		Pairs:    []slo.WindowPair{dualPair(time.Minute, 2*time.Minute, 0.5, 0.5, 100)},
	}
	store := bulkStore(eval)
	// offset -1 (12:01): 100 total, 75 good -> ER 0.25 -> burn exactly 0.5.
	fillOffsets(t, store, eval, map[int][2]int64{-1: {100, 75}})

	result := slo.EvaluateRule(rule, store, eval)
	pair := result.Pairs[0]
	if pair.Short.BurnRate != 0.5 || pair.Long.BurnRate != 0.5 {
		t.Fatalf("burns must be exactly 0.5: short=%v long=%v", pair.Short.BurnRate, pair.Long.BurnRate)
	}
	if pair.Fired || result.Triggered {
		t.Fatal("burn exactly equal to threshold must NOT fire (strict exceed)")
	}
	if pair.NotFiringReason != slo.ReasonShortBurn {
		t.Fatalf("reason = %q want short_burn_threshold", pair.NotFiringReason)
	}
	// MinEvents equality (long total == 100) passes the >= gate; prove the
	// only blocker was the strict burn comparison.
	if !pair.LongEnough {
		t.Fatal("MinEvents equality must satisfy the sample gate")
	}

	// Threshold one ULP below the exact burn -> strict comparison passes.
	below := math.Nextafter(0.5, 0)
	rule.Pairs[0].ShortBurnThreshold = below
	rule.Pairs[0].LongBurnThreshold = below
	result = slo.EvaluateRule(rule, store, eval)
	if !result.Triggered {
		t.Fatalf("threshold %v just below burn 0.5 must fire: %+v", below, result.Pairs[0])
	}
}

func TestMinEventsSampleGate(t *testing.T) {
	eval := utcDate(2026, 1, 15, 12, 2)
	rule := &slo.Rule{
		ID:        "min-events",
		Service:   "svc",
		Severity:  slo.SeverityPage,
		Target:    0.5,
		MinEvents: 10000, // rule-level default gate
		Pairs:     []slo.WindowPair{dualPair(time.Minute, 2*time.Minute, 0.1, 0.1, 0)},
	}
	store := bulkStore(eval)
	fillOffsets(t, store, eval, map[int][2]int64{
		-2: {100, 20},
		-1: {100, 20}, // long total = 200, burn 1.6
	})

	result := slo.EvaluateRule(rule, store, eval)
	if result.Triggered {
		t.Fatal("traffic below rule MinEvents must not trigger despite high burn")
	}
	if result.Pairs[0].NotFiringReason != slo.ReasonMinEvents || result.Pairs[0].LongEnough {
		t.Fatalf("expected min_events gate failure: %+v", result.Pairs[0])
	}

	// Pair-level override at exactly the long total passes (>= semantics).
	rule.MinEvents = 0
	rule.Pairs[0].MinEvents = 200
	if result := slo.EvaluateRule(rule, store, eval); !result.Triggered {
		t.Fatal("pair MinEvents == long total must pass the gate")
	}

	// One more event required blocks again.
	rule.Pairs[0].MinEvents = 201
	result = slo.EvaluateRule(rule, store, eval)
	if result.Triggered || result.Pairs[0].NotFiringReason != slo.ReasonMinEvents {
		t.Fatalf("pair MinEvents 201 > 200 must block: %+v", result.Pairs[0])
	}
}

func TestMultiplePairsRuleTriggersOnAnySatisfiedPair(t *testing.T) {
	eval := utcDate(2026, 1, 15, 12, 10)
	rule := &slo.Rule{
		ID:       "multi-pair",
		Service:  "svc",
		Severity: slo.SeverityPage,
		Target:   0.5,
		Pairs: []slo.WindowPair{
			dualPair(time.Minute, 2*time.Minute, 1, 1, 100),  // fast: hot
			dualPair(5*time.Minute, time.Hour, 1, 1, 100000), // slow: impossible gate
		},
	}
	store := bulkStore(eval)
	fillOffsets(t, store, eval, map[int][2]int64{
		-2: {100, 20},
		-1: {100, 20},
	})
	result := slo.EvaluateRule(rule, store, eval)
	if !result.Triggered || len(result.Matched) != 1 || result.Matched[0].Pair.Name != "dual" {
		t.Fatalf("exactly the fast pair should match: triggered=%v matched=%+v", result.Triggered, result.Matched)
	}
	if result.Pairs[1].NotFiringReason != slo.ReasonMinEvents {
		t.Fatalf("slow pair should fail min_events, got %q", result.Pairs[1].NotFiringReason)
	}
}

func TestRuleValidationAndClassicPresets(t *testing.T) {
	for _, pair := range slo.ClassicMultiWindowPairs() {
		rule := &slo.Rule{
			ID:       "preset-" + pair.Name,
			Service:  "checkout",
			Severity: slo.SeverityPage,
			Target:   0.999,
			Pairs:    []slo.WindowPair{pair},
		}
		if err := rule.Validate(); err != nil {
			t.Fatalf("classic pair %q must validate: %v", pair.Name, err)
		}
		if pair.Short >= pair.Long {
			t.Fatalf("preset %q must have short<long", pair.Name)
		}
	}

	validPair := dualPair(time.Minute, 2*time.Minute, 1, 1, 0)
	badRules := []*slo.Rule{
		{ID: "", Service: "s", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{validPair}},
		{ID: "r", Service: "", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{validPair}},
		{ID: "r", Service: "s", Severity: slo.SeverityNone, Target: 0.9, Pairs: []slo.WindowPair{validPair}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 1, Pairs: []slo.WindowPair{validPair}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 0, Pairs: []slo.WindowPair{validPair}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{{Name: "x", Short: 2 * time.Minute, Long: time.Minute, ShortBurnThreshold: 1, LongBurnThreshold: 1}}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{{Name: "x", Short: time.Minute, Long: 2 * time.Minute, ShortBurnThreshold: 0, LongBurnThreshold: 1}}},
		{ID: "r", Service: "s", Severity: slo.SeverityPage, Target: 0.9, Pairs: []slo.WindowPair{{Name: "x", Short: time.Minute, Long: 2 * time.Minute, ShortBurnThreshold: 1, LongBurnThreshold: -2}}},
	}
	for index, rule := range badRules {
		if err := rule.Validate(); err == nil {
			t.Fatalf("bad rule #%d should fail validation: %+v", index, rule)
		}
	}

	if severity, err := slo.ParseSeverity("PAGE"); err != nil || severity != slo.SeverityPage {
		t.Fatalf("ParseSeverity(PAGE) = %v, %v", severity, err)
	}
	if _, err := slo.ParseSeverity("critical-ish"); err == nil {
		t.Fatal("unknown severity must error")
	}
	if slo.SeverityTicket.String() != "ticket" || slo.SeverityPage.String() != "page" {
		t.Fatal("severity strings wrong")
	}
}

func TestParseMatcher(t *testing.T) {
	cases := []struct {
		expr   string
		labels map[string]string
		want   bool
	}{
		{"service=pay", map[string]string{"service": "pay"}, true},
		{"service=pay", map[string]string{"service": "other"}, false},
		{"severity!=page", map[string]string{"severity": "ticket"}, true},
		{"severity!=page", map[string]string{"severity": "page"}, false},
		{"severity!=page", map[string]string{}, true}, // absent != value matches
		{`service=~pay|billing`, map[string]string{"service": "billing"}, true},
		{`service=~pay|billing`, map[string]string{"service": "search"}, false},
		{`alertname!~test.*`, map[string]string{"alertname": "real"}, true},
		{`alertname!~test.*`, map[string]string{"alertname": "test-x"}, false},
	}
	for _, tc := range cases {
		matcher, err := slo.ParseMatcher(tc.expr)
		if err != nil {
			t.Fatalf("ParseMatcher(%q): %v", tc.expr, err)
		}
		if got := matcher.Matches(tc.labels); got != tc.want {
			t.Fatalf("matcher %q on %v = %v, want %v", tc.expr, tc.labels, got, tc.want)
		}
	}
	if _, err := slo.ParseMatcher("no-operator"); err == nil {
		t.Fatal("matcher without operator must fail")
	}
	if _, err := slo.NewMatcher("x", "[", slo.OpRegex); err == nil {
		t.Fatal("invalid regex must fail")
	}
}
