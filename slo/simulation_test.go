package slo_test

import (
	"testing"
	"time"

	"prescreen.local/ps-d69247a44e/slo"
)

// TestEndToEndMinuteSimulation drives the full lifecycle with an injected
// virtual clock: healthy baseline -> ramp -> Ticket pending/firing ->
// Page debounce -> severity suppression handoff -> maintenance silence
// interaction -> cold recovery -> resolved hold -> boundary close.
func TestEndToEndMinuteSimulation(t *testing.T) {
	base := utcDate(2026, 12, 1, 10, 0)
	clock := slo.NewVirtualClock(base)
	book := slo.NewSilenceBook()
	engine := slo.NewEngine(clock, slo.WithSilenceBook(book))

	page := engineDualRule("checkout-page", "checkout", slo.SeverityPage, 2*time.Minute, 3*time.Minute, 1, 300)
	ticket := engineDualRule("checkout-ticket", "checkout", slo.SeverityTicket, 1*time.Minute, 2*time.Minute, 0.5, 300)
	search := engineDualRule("search-ticket", "search", slo.SeverityTicket, 0, 2*time.Minute, 1, 300)
	for _, rule := range []*slo.Rule{page, ticket, search} {
		if err := engine.AddRule(rule); err != nil {
			t.Fatal(err)
		}
	}

	// step records the current clock minute for each service, advances one
	// minute and evaluates. counters maps service -> {total, good}.
	step := func(counters map[string][2]int64) *slo.Report {
		t.Helper()
		minute := clock.Now().Truncate(time.Minute)
		for service, counts := range counters {
			if report := engine.Ingest(service, minute, counts[0], counts[1]); !report.Accepted {
				t.Fatalf("step ingest %s @%v: %+v", service, minute, report)
			}
		}
		clock.Advance(time.Minute)
		return engine.Evaluate()
	}

	healthy := [2]int64{1000, 1000}
	hot := [2]int64{1000, 200} // 80% errors -> burn 1.6 against target 0.5

	// k=0,1 (eval 10:01, 10:02): all healthy, no alerts.
	for k := 0; k < 2; k++ {
		report := step(map[string][2]int64{"checkout": healthy, "search": healthy})
		if len(report.Alerts) != 0 {
			t.Fatalf("k=%d healthy baseline produced alerts: %+v", k, report.Alerts)
		}
	}

	// k=2 (eval 10:03): burst starts. The 3m long window is still diluted
	// by two healthy minutes (long burn ~0.533): Page blocked by its
	// threshold 1; Ticket threshold 0.5 passes -> Ticket Pending.
	report := step(map[string][2]int64{"checkout": hot, "search": hot})
	checkoutTicket := findAlert(report, ticket.Fingerprint())
	if checkoutTicket == nil || checkoutTicket.State != slo.StatePending {
		t.Fatalf("10:03 checkout ticket should be Pending: %+v", checkoutTicket)
	}
	if findAlert(report, page.Fingerprint()) != nil {
		t.Fatal("10:03 page long window must still block")
	}
	if findAlert(report, search.Fingerprint()) != nil {
		t.Fatal("10:03 search long burn below threshold 1")
	}
	if len(report.Groups) != 0 {
		t.Fatal("pending alerts must not route")
	}

	// k=3 (eval 10:04): long windows cross thresholds. Page created
	// Pending (2m debounce); checkout Ticket debounce (1m) elapses and
	// fires while Page is still pending -> Ticket routes unsuppressed.
	// Search Ticket fires immediately (PendingFor=0).
	report = step(map[string][2]int64{"checkout": hot, "search": hot})
	if pageAlert := findAlert(report, page.Fingerprint()); pageAlert == nil || pageAlert.State != slo.StatePending {
		t.Fatalf("10:04 page should be Pending: %+v", pageAlert)
	}
	checkoutTicket = findAlert(report, ticket.Fingerprint())
	if checkoutTicket.State != slo.StateFiring || checkoutTicket.Suppressed {
		t.Fatalf("10:04 checkout ticket fires unsuppressed: %+v", checkoutTicket)
	}
	searchAlert := findAlert(report, search.Fingerprint())
	if searchAlert == nil || searchAlert.State != slo.StateFiring {
		t.Fatalf("10:04 search ticket should fire: %+v", searchAlert)
	}
	if len(report.Groups) != 2 {
		t.Fatalf("expected checkout+search groups at 10:04, got %+v", report.Groups)
	}
	checkoutGroup := groupByKey(report.Groups, "default|service=checkout")
	if checkoutGroup == nil || checkoutGroup.Alerts[0].RuleID != "checkout-ticket" {
		t.Fatalf("checkout group should carry ticket while page pending: %+v", checkoutGroup)
	}

	// k=4 (eval 10:05): Page pending age 1m; routing unchanged.
	report = step(map[string][2]int64{"checkout": hot, "search": hot})
	if findAlert(report, page.Fingerprint()).State != slo.StatePending {
		t.Fatal("10:05 page still pending")
	}
	if findAlert(report, ticket.Fingerprint()).Suppressed {
		t.Fatal("suppression must wait for Page Firing")
	}

	// k=5 (eval 10:06): Page debounce reaches exactly 2m -> Page Firing;
	// checkout Ticket is suppressed by the Page fingerprint.
	report = step(map[string][2]int64{"checkout": hot, "search": hot})
	pageAlert := findAlert(report, page.Fingerprint())
	checkoutTicket = findAlert(report, ticket.Fingerprint())
	searchAlert = findAlert(report, search.Fingerprint())
	if pageAlert.State != slo.StateFiring || !pageAlert.FiredAt.Equal(base.Add(6*time.Minute)) {
		t.Fatalf("10:06 page should fire at boundary: %+v", pageAlert)
	}
	if !checkoutTicket.Suppressed || checkoutTicket.SuppressedBy != page.Fingerprint() {
		t.Fatalf("checkout ticket must be suppressed by page: %+v", checkoutTicket)
	}
	if searchAlert.Suppressed {
		t.Fatal("search unaffected by checkout suppression")
	}
	if len(report.Groups) != 2 {
		t.Fatalf("groups after suppression: %+v", report.Groups)
	}
	checkoutGroup = groupByKey(report.Groups, "default|service=checkout")
	if checkoutGroup == nil || checkoutGroup.Count != 1 || checkoutGroup.Alerts[0].RuleID != "checkout-page" {
		t.Fatalf("checkout group must aggregate only the page: %+v", checkoutGroup)
	}

	// Maintenance silence scoped to checkout starts exactly now: both
	// checkout alerts are silenced; the silenced Page still suppresses the
	// Ticket; only the search group remains routed.
	if err := book.Add(slo.Silence{
		ID: "maint-checkout", Comment: "release maintenance",
		StartsAt: base.Add(6 * time.Minute), EndsAt: base.Add(30 * time.Minute),
		Matchers: []slo.Matcher{slo.MustParseMatcher("service=checkout")},
	}); err != nil {
		t.Fatal(err)
	}
	report = engine.Evaluate() // still virtual 10:06
	pageAlert = engine.Alert(page.Fingerprint())
	checkoutTicket = engine.Alert(ticket.Fingerprint())
	if !pageAlert.Silenced || pageAlert.SilencedBy != "maint-checkout" || pageAlert.State != slo.StateFiring {
		t.Fatalf("page silenced but still firing: %+v", pageAlert)
	}
	if !checkoutTicket.Silenced || !checkoutTicket.Suppressed {
		t.Fatalf("ticket silenced+suppressed: %+v", checkoutTicket)
	}
	if len(report.Groups) != 1 || report.Groups[0].Labels["service"] != "search" {
		t.Fatalf("only search group may route during checkout silence: %+v", report.Groups)
	}

	// Silence removed -> baseline dispositions restored at the same clock.
	if !book.Remove("maint-checkout") {
		t.Fatal("remove maintenance silence")
	}
	report = engine.Evaluate()
	if engine.Alert(page.Fingerprint()).Silenced || engine.Alert(ticket.Fingerprint()).Silenced {
		t.Fatal("silence flags must clear after removal")
	}
	if len(report.Groups) != 2 {
		t.Fatalf("routing restored to two groups: %+v", report.Groups)
	}

	// Recovery k=6 (eval 10:07): cold buckets make every condition clear.
	// Page enters Resolved hold until 10:10 (3m); checkout Ticket until
	// 10:09 (2m); search Ticket until 10:09.
	report = step(map[string][2]int64{"checkout": healthy, "search": healthy})
	pageAlert = findAlert(report, page.Fingerprint())
	checkoutTicket = findAlert(report, ticket.Fingerprint())
	searchAlert = findAlert(report, search.Fingerprint())
	if pageAlert.State != slo.StateResolved || !pageAlert.ResolvedUntil.Equal(base.Add(10*time.Minute)) {
		t.Fatalf("page resolved hold until 10:10: %+v", pageAlert)
	}
	if checkoutTicket.State != slo.StateResolved || !checkoutTicket.ResolvedUntil.Equal(base.Add(9*time.Minute)) {
		t.Fatalf("checkout ticket resolved hold until 10:09: %+v", checkoutTicket)
	}
	if searchAlert.State != slo.StateResolved || !searchAlert.ResolvedUntil.Equal(base.Add(9*time.Minute)) {
		t.Fatalf("search resolved hold until 10:09: %+v", searchAlert)
	}
	if len(report.Groups) != 0 || len(report.Resolved) != 3 {
		t.Fatalf("all three alerts resolved and unrouted: groups=%d resolved=%d", len(report.Groups), len(report.Resolved))
	}

	// k=7 (eval 10:08): holds not yet elapsed.
	report = step(map[string][2]int64{"checkout": healthy, "search": healthy})
	if engine.Alert(ticket.Fingerprint()) == nil || engine.Alert(page.Fingerprint()) == nil {
		t.Fatal("resolved alerts must be retained inside hold")
	}

	// k=8 (eval 10:09): checkout Ticket and search Ticket hit their hold
	// boundary and close; Page (3m hold) remains resolved until 10:10.
	report = step(map[string][2]int64{"checkout": healthy, "search": healthy})
	if engine.Alert(ticket.Fingerprint()) != nil {
		t.Fatal("checkout ticket must close at ResolvedUntil boundary 10:09")
	}
	if engine.Alert(search.Fingerprint()) != nil {
		t.Fatal("search ticket must close at 10:09")
	}
	pageAlert = engine.Alert(page.Fingerprint())
	if pageAlert == nil || pageAlert.State != slo.StateResolved {
		t.Fatalf("page must remain resolved until 10:10: %+v", pageAlert)
	}

	// k=9 (eval 10:10): page hold elapses -> engine empty.
	report = step(map[string][2]int64{"checkout": healthy, "search": healthy})
	if len(engine.Alerts()) != 0 || len(report.Alerts) != 0 {
		t.Fatalf("all alerts closed after holds: engine=%d report=%d", len(engine.Alerts()), len(report.Alerts))
	}

	metrics := engine.Metrics()
	if metrics.AlertsCreated != 3 || metrics.AlertsFired != 3 ||
		metrics.AlertsResolved != 3 || metrics.AlertsClosed != 3 || metrics.PendingReset != 0 {
		t.Fatalf("lifecycle counters mismatch: %+v", metrics)
	}
	if storeMetrics := report.StoreMetrics["checkout"]; storeMetrics.PointsDroppedExpired != 0 || storeMetrics.PointsAccepted != 10 {
		t.Fatalf("checkout store metrics wrong: %+v", storeMetrics)
	}
}

// TestClassicMultiWindowPresetsAtScale fills three days of minute buckets
// and verifies the documented 5m/1h, 30m/6h and 6h/3d groups evaluate with
// the classic thresholds and react to a recent burst.
func TestClassicMultiWindowPresetsAtScale(t *testing.T) {
	eval := utcDate(2026, 12, 2, 12, 0)
	store := slo.NewStore(slo.NewVirtualClock(eval), slo.WithGrace(30*24*time.Hour), slo.WithRingCapacity(20000))

	// 4320 healthy minutes (3d): 1000 total, 1 good? Use 999 good ->
	// exactly one error per minute -> error rate 0.001 = SLO budget for
	// target 0.999 -> burn ~= 1, the slow pair's threshold.
	for offset := -4320; offset <= -1; offset++ {
		minute := eval.Add(time.Duration(offset) * time.Minute)
		if report := store.Ingest(minute, 1000, 999); !report.Accepted {
			t.Fatalf("baseline ingest offset %d: %+v", offset, report)
		}
	}

	rule := &slo.Rule{
		ID:       "classic-mwmb",
		Service:  "checkout",
		Severity: slo.SeverityPage,
		Target:   0.999,
		Pairs:    slo.ClassicMultiWindowPairs(),
	}
	if err := rule.Validate(); err != nil {
		t.Fatal(err)
	}

	baseline := slo.EvaluateRule(rule, store, eval)
	if baseline.Triggered {
		t.Fatalf("budget-rate baseline must not cross strict thresholds: %+v", baseline.Pairs)
	}
	for _, pair := range baseline.Pairs {
		if pair.Fired {
			t.Fatalf("pair %s fired at exact budget burn", pair.Pair.Name)
		}
	}

	// Severe burst in the last 5 minutes: supplement each recent bucket
	// with 1000 events of which only 100 are good (900 extra errors).
	for offset := -5; offset <= -1; offset++ {
		minute := eval.Add(time.Duration(offset) * time.Minute)
		if report := store.Ingest(minute, 1000, 100); !report.Accepted {
			t.Fatalf("burst ingest offset %d: %+v", offset, report)
		}
	}

	burst := slo.EvaluateRule(rule, store, eval)
	if !burst.Triggered {
		for _, pair := range burst.Pairs {
			t.Logf("pair %s: short burn %.4f (>%.1f:%v) long burn %.4f (>%.1f:%v) reason=%s",
				pair.Pair.Name, pair.Short.BurnRate, pair.Pair.ShortBurnThreshold, pair.ShortExceeded,
				pair.Long.BurnRate, pair.Pair.LongBurnThreshold, pair.LongExceeded, pair.NotFiringReason)
		}
		t.Fatal("recent severe burst must trigger the classic multi-window rule")
	}
	names := burst.MatchedPairNames()
	foundFast := false
	for _, name := range names {
		if name == "5m/1h-fast-page" {
			foundFast = true
		}
	}
	if !foundFast {
		t.Fatalf("expected the 5m/1h fast pair to match, got %v", names)
	}
	fast := burst.Pairs[0]
	if fast.Short.Total != 10000 || fast.Long.Total != 65000 {
		t.Fatalf("fast pair counts wrong: short=%d long=%d", fast.Short.Total, fast.Long.Total)
	}
	if fast.Short.BurnRate <= 14.4 || fast.Long.BurnRate <= 14.4 {
		t.Fatalf("fast pair burns must clear 14.4: short=%v long=%v", fast.Short.BurnRate, fast.Long.BurnRate)
	}
}
