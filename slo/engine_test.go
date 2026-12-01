package slo_test

import (
	"testing"
	"time"

	"prescreen.local/ps-d69247a44e/slo"
)

func findAlert(report *slo.Report, fingerprint string) *slo.Alert {
	for _, alert := range report.Alerts {
		if alert.Fingerprint == fingerprint {
			return alert
		}
	}
	return nil
}

func groupByKey(groups []*slo.RouteGroup, key string) *slo.RouteGroup {
	for _, group := range groups {
		if group.GroupKey == key {
			return group
		}
	}
	return nil
}

func engineDualRule(id, service string, severity slo.Severity, pending, hold time.Duration, threshold float64, minEvents int64) *slo.Rule {
	return &slo.Rule{
		ID:          id,
		Service:     service,
		Severity:    severity,
		Target:      0.5,
		PendingFor:  pending,
		ResolveHold: hold,
		Pairs: []slo.WindowPair{{
			Name:               "1m/2m",
			Short:              time.Minute,
			Long:               2 * time.Minute,
			ShortBurnThreshold: threshold,
			LongBurnThreshold:  threshold,
			MinEvents:          minEvents,
		}},
	}
}

// feedAt ingests a minute bucket at the clock's current minute and then
// advances one minute; returns the evaluation report at the new time.
func tickFeed(t *testing.T, clock *slo.VirtualClock, engine *slo.Engine, service string, total, good int64) *slo.Report {
	t.Helper()
	minute := clock.Now().Truncate(time.Minute)
	if report := engine.Ingest(service, minute, total, good); !report.Accepted {
		t.Fatalf("tickFeed ingest %s %v: %+v", service, minute, report)
	}
	clock.Advance(time.Minute)
	return engine.Evaluate()
}

func TestPendingDebounceLifecycle(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	engine := slo.NewEngine(clock)
	rule := engineDualRule("page-pending", "pay", slo.SeverityPage, 2*time.Minute, 5*time.Minute, 1, 100)
	if err := engine.AddRule(rule); err != nil {
		t.Fatal(err)
	}
	fingerprint := rule.Fingerprint()

	// Bucket B0 at 10:00; evaluation at the same boundary excludes the
	// in-progress minute, so no alert yet.
	if report := engine.Evaluate(); len(report.Alerts) != 0 {
		t.Fatalf("boundary evaluation must not see current bucket: %d alerts", len(report.Alerts))
	}
	engine.Ingest("pay", base, 100, 20) // 80 errors -> burn 1.6

	// 10:01: condition holds -> Pending (age 0).
	clock.Advance(time.Minute)
	report := engine.Evaluate()
	alert := findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StatePending {
		t.Fatalf("10:01 expected Pending, got %+v", alert)
	}
	if !alert.StartedAt.Equal(base.Add(time.Minute)) || !alert.FiredAt.IsZero() {
		t.Fatalf("pending timing wrong: started=%v fired=%v", alert.StartedAt, alert.FiredAt)
	}
	if len(report.Groups) != 0 {
		t.Fatalf("pending alert must not be routed: %d groups", len(report.Groups))
	}

	// 10:02: another hot bucket; pending age 1m < 2m -> still pending.
	report = tickFeed(t, clock, engine, "pay", 100, 20)
	alert = findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StatePending {
		t.Fatalf("10:02 expected still Pending, got %+v", alert)
	}

	// 10:03: pending age reaches exactly 2m -> Firing and routed.
	report = tickFeed(t, clock, engine, "pay", 100, 20)
	alert = findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StateFiring {
		t.Fatalf("10:03 expected Firing, got %+v", alert)
	}
	if !alert.FiredAt.Equal(base.Add(3 * time.Minute)) {
		t.Fatalf("FiredAt = %v, want %v", alert.FiredAt, base.Add(3*time.Minute))
	}
	if len(report.Groups) != 1 || report.Groups[0].Count != 1 {
		t.Fatalf("firing alert must produce one group: %+v", report.Groups)
	}
}

func TestPendingResetOnShortBlip(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	engine := slo.NewEngine(clock)
	rule := engineDualRule("blip", "pay", slo.SeverityPage, 2*time.Minute, 5*time.Minute, 1, 100)
	if err := engine.AddRule(rule); err != nil {
		t.Fatal(err)
	}
	fingerprint := rule.Fingerprint()

	engine.Ingest("pay", base, 100, 20) // hot B0
	clock.Advance(time.Minute)          // 10:01 -> Pending
	report := engine.Evaluate()
	if alert := findAlert(report, fingerprint); alert == nil || alert.State != slo.StatePending {
		t.Fatalf("expected pending: %+v", alert)
	}

	// B1 is fully healthy: the 1m short window goes cold and the 2m long
	// window is diluted below threshold -> condition clears before the
	// 2m debounce elapses -> pending alert is removed.
	report = tickFeed(t, clock, engine, "pay", 100, 100)
	if alert := engine.Alert(fingerprint); alert != nil {
		t.Fatalf("pending blip must reset, alert still tracked: %+v", alert)
	}
	if engine.Metrics().PendingReset != 1 {
		t.Fatalf("PendingReset = %d, want 1", engine.Metrics().PendingReset)
	}
	if len(report.Alerts) != 0 {
		t.Fatalf("report should have no alerts after reset: %d", len(report.Alerts))
	}
}

func TestResolvedHoldRefireAndCloseBoundary(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	engine := slo.NewEngine(clock)
	rule := engineDualRule("resolve", "pay", slo.SeverityPage, 0, 3*time.Minute, 1, 100)
	if err := engine.AddRule(rule); err != nil {
		t.Fatal(err)
	}
	fingerprint := rule.Fingerprint()

	// 10:01 fires immediately (PendingFor=0).
	engine.Ingest("pay", base, 100, 20)
	clock.Advance(time.Minute)
	report := engine.Evaluate()
	alert := findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StateFiring {
		t.Fatalf("10:01 expected Firing: %+v", alert)
	}

	// 10:02 mildly-bad B1: long burn 0.9 < 1 and short burn 0.2 -> clear,
	// enter Resolved with hold until 10:05.
	report = tickFeed(t, clock, engine, "pay", 100, 90)
	alert = findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StateResolved {
		t.Fatalf("10:02 expected Resolved: %+v", alert)
	}
	if !alert.ResolvedAt.Equal(base.Add(2*time.Minute)) || !alert.ResolvedUntil.Equal(base.Add(5*time.Minute)) {
		t.Fatalf("resolve timing wrong: at=%v until=%v", alert.ResolvedAt, alert.ResolvedUntil)
	}

	// 10:03 all-error B2: long (B1+B2) burn 1.1 > 1 -> re-fire inside hold.
	report = tickFeed(t, clock, engine, "pay", 100, 0)
	alert = findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StateFiring {
		t.Fatalf("10:03 expected refired Firing: %+v", alert)
	}
	if !alert.FiredAt.Equal(base.Add(3*time.Minute)) || !alert.ResolvedUntil.IsZero() {
		t.Fatalf("refire timing/state wrong: fired=%v until=%v", alert.FiredAt, alert.ResolvedUntil)
	}

	// 10:04 cold B3: long (B2+B3) burn exactly 1.0 -> strict failure ->
	// Resolved again, hold until 10:07.
	report = tickFeed(t, clock, engine, "pay", 100, 100)
	alert = findAlert(report, fingerprint)
	if alert == nil || alert.State != slo.StateResolved || !alert.ResolvedUntil.Equal(base.Add(7*time.Minute)) {
		t.Fatalf("10:04 expected Resolved until 10:07: %+v", alert)
	}

	// 10:05 and 10:06 still inside the hold -> retained.
	for _, minuteOffset := range []int{5, 6} {
		report = tickFeed(t, clock, engine, "pay", 100, 100)
		alert = findAlert(report, fingerprint)
		if alert == nil || alert.State != slo.StateResolved {
			t.Fatalf("10:%02d expected retained Resolved: %+v", minuteOffset, alert)
		}
	}

	// 10:07 == ResolvedUntil -> hold elapses at the boundary -> closed.
	report = tickFeed(t, clock, engine, "pay", 100, 100)
	if alert := engine.Alert(fingerprint); alert != nil {
		t.Fatalf("alert should be closed at hold boundary, got %+v", alert)
	}
	metrics := engine.Metrics()
	if metrics.AlertsResolved != 2 || metrics.AlertsClosed != 1 || metrics.AlertsFired < 2 {
		t.Fatalf("lifecycle counters wrong: %+v", metrics)
	}
}

func TestSeveritySuppressionTimingAcrossServices(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	engine := slo.NewEngine(clock)

	page := engineDualRule("pay-page", "pay", slo.SeverityPage, 2*time.Minute, 5*time.Minute, 1, 100)
	ticket := engineDualRule("pay-ticket", "pay", slo.SeverityTicket, 0, 5*time.Minute, 0.5, 100)
	searchTicket := engineDualRule("search-ticket", "search", slo.SeverityTicket, 0, 5*time.Minute, 1, 100)
	for _, rule := range []*slo.Rule{page, ticket, searchTicket} {
		if err := engine.AddRule(rule); err != nil {
			t.Fatal(err)
		}
	}

	engine.Ingest("pay", base, 100, 20)
	engine.Ingest("search", base, 100, 20)

	// 10:01: Page is Pending; both Ticket alerts are Firing. No higher
	// Firing alert exists yet -> pay ticket is NOT suppressed and routes.
	clock.Advance(time.Minute)
	report := engine.Evaluate()
	pageAlert := findAlert(report, page.Fingerprint())
	payTicket := findAlert(report, ticket.Fingerprint())
	searchAlert := findAlert(report, searchTicket.Fingerprint())
	if pageAlert.State != slo.StatePending {
		t.Fatalf("page should be pending: %+v", pageAlert)
	}
	if payTicket.State != slo.StateFiring || payTicket.Suppressed {
		t.Fatalf("pay ticket should fire unsuppressed while page pending: %+v", payTicket)
	}
	if searchAlert.Suppressed {
		t.Fatal("ticket on another service must not be suppressed")
	}
	if len(report.Groups) != 2 {
		t.Fatalf("expected pay+search groups, got %d: %+v", len(report.Groups), report.Groups)
	}
	if groupByKey(report.Groups, "default|service=pay") == nil {
		t.Fatal("pay group missing while page pending")
	}

	// step records the current minute bucket for every service, advances
	// one minute and evaluates at the new boundary.
	step := func() *slo.Report {
		t.Helper()
		minute := clock.Now().Truncate(time.Minute)
		if report := engine.Ingest("pay", minute, 100, 20); !report.Accepted {
			t.Fatalf("pay ingest: %+v", report)
		}
		if report := engine.Ingest("search", minute, 100, 20); !report.Accepted {
			t.Fatalf("search ingest: %+v", report)
		}
		clock.Advance(time.Minute)
		return engine.Evaluate()
	}

	// 10:02: page still pending (age exactly 1m < 2m); ticket stays open.
	report = step()
	pageAlert = findAlert(report, page.Fingerprint())
	payTicket = findAlert(report, ticket.Fingerprint())
	if pageAlert.State != slo.StatePending {
		t.Fatalf("10:02 page still pending: %+v", pageAlert)
	}
	if payTicket.Suppressed {
		t.Fatal("page pending must not suppress yet")
	}

	// 10:03: page pending age reaches 2m -> Page Firing -> pay Ticket is
	// suppressed by the page fingerprint; search ticket unaffected.
	report = step()
	pageAlert = findAlert(report, page.Fingerprint())
	payTicket = findAlert(report, ticket.Fingerprint())
	searchAlert = findAlert(report, searchTicket.Fingerprint())
	if pageAlert.State != slo.StateFiring {
		t.Fatalf("10:03 page should fire: %+v", pageAlert)
	}
	if !payTicket.Suppressed || payTicket.SuppressedBy != page.Fingerprint() {
		t.Fatalf("pay ticket must be suppressed by page: %+v", payTicket)
	}
	if searchAlert.Suppressed {
		t.Fatal("cross-service suppression must not happen")
	}
	payGroup := groupByKey(report.Groups, "default|service=pay")
	if payGroup == nil || payGroup.Count != 1 || payGroup.Alerts[0].RuleID != "pay-page" {
		t.Fatalf("pay group must contain only the page alert: %+v", payGroup)
	}
	searchGroup := groupByKey(report.Groups, "default|service=search")
	if searchGroup == nil || searchGroup.Count != 1 || searchGroup.Alerts[0].RuleID != "search-ticket" {
		t.Fatalf("search group wrong: %+v", searchGroup)
	}
	if len(report.Suppressed) != 1 || report.Suppressed[0].RuleID != "pay-ticket" {
		t.Fatalf("suppressed list wrong: %+v", report.Suppressed)
	}
}

func TestSuppressionDisabledRoutesAllFiring(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	engine := slo.NewEngine(clock, slo.WithSuppression(false))
	page := engineDualRule("page", "pay", slo.SeverityPage, 0, time.Minute, 1, 100)
	ticket := engineDualRule("ticket", "pay", slo.SeverityTicket, 0, time.Minute, 0.5, 100)
	if err := engine.AddRule(page); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddRule(ticket); err != nil {
		t.Fatal(err)
	}
	engine.Ingest("pay", base, 100, 20)
	clock.Advance(time.Minute)
	report := engine.Evaluate()
	if findAlert(report, page.Fingerprint()).Suppressed || findAlert(report, ticket.Fingerprint()).Suppressed {
		t.Fatal("suppression disabled: no alert may be suppressed")
	}
	payGroup := groupByKey(report.Groups, "default|service=pay")
	if payGroup == nil || payGroup.Count != 2 {
		t.Fatalf("both severities must route when suppression off: %+v", payGroup)
	}
}

func TestSuppressionAndSilencePreciseInteraction(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	book := slo.NewSilenceBook()
	engine := slo.NewEngine(clock, slo.WithSilenceBook(book))
	page := engineDualRule("page", "pay", slo.SeverityPage, 0, time.Hour, 1, 100)
	ticket := engineDualRule("ticket", "pay", slo.SeverityTicket, 0, time.Hour, 0.5, 100)
	if err := engine.AddRule(page); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddRule(ticket); err != nil {
		t.Fatal(err)
	}
	engine.Ingest("pay", base, 100, 20)
	clock.Advance(time.Minute) // freeze evaluation time at 10:01

	// Baseline: page routes, ticket suppressed.
	report := engine.Evaluate()
	pageAlert := engine.Alert(page.Fingerprint())
	ticketAlert := engine.Alert(ticket.Fingerprint())
	if pageAlert.State != slo.StateFiring || ticketAlert.State != slo.StateFiring {
		t.Fatalf("both should be firing: page=%v ticket=%v", pageAlert.State, ticketAlert.State)
	}
	if !ticketAlert.Suppressed || pageAlert.Silenced || ticketAlert.Silenced {
		t.Fatalf("baseline dispositions wrong: page=%+v ticket=%+v", pageAlert, ticketAlert)
	}
	if len(report.Groups) != 1 || report.Groups[0].Alerts[0].RuleID != "page" {
		t.Fatalf("baseline groups should be page only: %+v", report.Groups)
	}

	// Ticket-only silence: ticket is BOTH silenced and suppressed; page
	// still routes.
	if err := book.Add(slo.Silence{
		ID: "ticket-maint", StartsAt: base, EndsAt: base.Add(2 * time.Hour),
		Matchers: []slo.Matcher{slo.MustParseMatcher("severity=ticket")},
	}); err != nil {
		t.Fatal(err)
	}
	report = engine.Evaluate()
	pageAlert = engine.Alert(page.Fingerprint())
	ticketAlert = engine.Alert(ticket.Fingerprint())
	if !ticketAlert.Silenced || ticketAlert.SilencedBy != "ticket-maint" || !ticketAlert.Suppressed {
		t.Fatalf("ticket should be silenced+suppressed: %+v", ticketAlert)
	}
	if pageAlert.Silenced {
		t.Fatal("page must not match ticket-only silence")
	}
	if len(report.Groups) != 1 || report.Groups[0].Alerts[0].RuleID != "page" {
		t.Fatalf("page still routed: %+v", report.Groups)
	}

	// Page-only silence: the page is muted (but remains Firing) and still
	// suppresses the ticket; the ticket is not itself silenced. Neither
	// alert is routed -> empty groups. This pins the precedence design.
	if !book.Remove("ticket-maint") {
		t.Fatal("remove ticket silence")
	}
	if err := book.Add(slo.Silence{
		ID: "page-maint", StartsAt: base, EndsAt: base.Add(2 * time.Hour),
		Matchers: []slo.Matcher{slo.MustParseMatcher("severity=page")},
	}); err != nil {
		t.Fatal(err)
	}
	report = engine.Evaluate()
	pageAlert = engine.Alert(page.Fingerprint())
	ticketAlert = engine.Alert(ticket.Fingerprint())
	if !pageAlert.Silenced || pageAlert.SilencedBy != "page-maint" || pageAlert.State != slo.StateFiring {
		t.Fatalf("page should stay firing but silenced: %+v", pageAlert)
	}
	if !ticketAlert.Suppressed || ticketAlert.SuppressedBy != page.Fingerprint() {
		t.Fatalf("silenced page must still suppress ticket: %+v", ticketAlert)
	}
	if ticketAlert.Silenced {
		t.Fatal("ticket must not match page-only silence")
	}
	if len(report.Groups) != 0 {
		t.Fatalf("no alert eligible for routing: %+v", report.Groups)
	}
	if len(report.Silenced) != 1 || report.Silenced[0].RuleID != "page" {
		t.Fatalf("silenced list wrong: %+v", report.Silenced)
	}
	if len(report.Suppressed) != 1 || report.Suppressed[0].RuleID != "ticket" {
		t.Fatalf("suppressed list wrong: %+v", report.Suppressed)
	}

	// Future silence has no effect.
	book.Remove("page-maint")
	if err := book.Add(slo.Silence{
		ID: "future", StartsAt: base.Add(2 * time.Hour), EndsAt: base.Add(3 * time.Hour),
		Matchers: []slo.Matcher{slo.MustParseMatcher("service=pay")},
	}); err != nil {
		t.Fatal(err)
	}
	report = engine.Evaluate()
	if engine.Alert(page.Fingerprint()).Silenced || engine.Alert(ticket.Fingerprint()).Silenced {
		t.Fatal("future silence must not match")
	}
	if len(report.Groups) != 1 {
		t.Fatalf("page should route again: %+v", report.Groups)
	}

	// Expired silence has no effect.
	book.Remove("future")
	if err := book.Add(slo.Silence{
		ID: "expired", StartsAt: base.Add(-2 * time.Hour), EndsAt: base.Add(-time.Hour),
		Matchers: []slo.Matcher{slo.MustParseMatcher("service=pay")},
	}); err != nil {
		t.Fatal(err)
	}
	report = engine.Evaluate()
	if engine.Alert(page.Fingerprint()).Silenced || engine.Alert(ticket.Fingerprint()).Silenced {
		t.Fatal("expired silence must not match")
	}
	if !engine.Alert(ticket.Fingerprint()).Suppressed || len(report.Groups) != 1 {
		t.Fatal("suppression/routing baseline must be restored")
	}
}

func TestSilenceBookTimeBoundariesAndMatcherOperators(t *testing.T) {
	now := utcDate(2026, 1, 15, 12, 0)
	book := slo.NewSilenceBook()
	silence := slo.Silence{
		ID:       "maint",
		StartsAt: now.Add(10 * time.Minute),
		EndsAt:   now.Add(20 * time.Minute),
		Matchers: []slo.Matcher{slo.MustParseMatcher("service=pay")},
	}
	if err := book.Add(silence); err != nil {
		t.Fatal(err)
	}
	labels := map[string]string{"service": "pay", "severity": "page"}
	if _, ok := book.FindMatch(labels, now.Add(9*time.Minute)); ok {
		t.Fatal("silence not started must not match")
	}
	if _, ok := book.FindMatch(labels, now.Add(10*time.Minute)); !ok {
		t.Fatal("silence start boundary must be inclusive")
	}
	if _, ok := book.FindMatch(labels, now.Add(19*time.Minute+59*time.Second)); !ok {
		t.Fatal("silence active just before end must match")
	}
	if _, ok := book.FindMatch(labels, now.Add(20*time.Minute)); ok {
		t.Fatal("silence end boundary must be exclusive")
	}
	if _, ok := book.FindMatch(map[string]string{"service": "search"}, now.Add(15*time.Minute)); ok {
		t.Fatal("non-matching service must not be silenced")
	}
	if !book.Remove("maint") || book.List() == nil && len(book.List()) != 0 {
		t.Fatal("remove failed")
	}
	if _, ok := book.FindMatch(labels, now.Add(15*time.Minute)); ok {
		t.Fatal("removed silence must not match")
	}

	regexBook := slo.NewSilenceBook()
	if err := regexBook.Add(slo.Silence{
		ID:       "regex",
		StartsAt: now.Add(-time.Hour),
		EndsAt:   now.Add(time.Hour),
		Matchers: []slo.Matcher{
			slo.MustParseMatcher(`service=~pay|billing`),
			slo.MustParseMatcher(`alertname!~test.*`),
		},
	}); err != nil {
		t.Fatal(err)
	}
	if _, ok := regexBook.FindMatch(map[string]string{"service": "billing", "alertname": "page-x"}, now); !ok {
		t.Fatal("combined regex matchers should match")
	}
	if _, ok := regexBook.FindMatch(map[string]string{"service": "pay", "alertname": "test-1"}, now); ok {
		t.Fatal("negated regex matcher should reject")
	}
	if err := regexBook.Add(slo.Silence{ID: "bad-time", StartsAt: now, EndsAt: now}); err == nil {
		t.Fatal("zero-length silence must be rejected")
	}
	if err := regexBook.Add(slo.Silence{ID: "", StartsAt: now, EndsAt: now.Add(time.Minute)}); err == nil {
		t.Fatal("empty silence ID must be rejected")
	}
}

func TestRouterTreeMatchingAndGroupAggregation(t *testing.T) {
	router := slo.NewRouter(
		slo.NewRoute("ops", []slo.Matcher{slo.MustParseMatcher("service=pay")}, []string{"service"},
			slo.NewRoute("pay-page", []slo.Matcher{slo.MustParseMatcher("severity=page")}, []string{"service", "alertname"}),
		),
		slo.NewRoute("ticket-recv", []slo.Matcher{slo.MustParseMatcher("severity=ticket")}, []string{"service"}),
		slo.NewRoute("page-recv", []slo.Matcher{slo.MustParseMatcher("severity=page")}, []string{"service", "severity"}),
		slo.NewRoute("default", nil, []string{"service"}),
	)
	mkAlert := func(fp, name, service string, severity slo.Severity) *slo.Alert {
		return &slo.Alert{
			Fingerprint: fp, RuleID: fp, AlertName: name, Service: service,
			Severity: severity, State: slo.StateFiring,
			Labels: map[string]string{
				"service": service, "severity": severity.String(), "alertname": name,
			},
		}
	}
	alerts := []*slo.Alert{
		mkAlert("a1", "page-a", "pay", slo.SeverityPage),
		mkAlert("a2", "ticket-a", "pay", slo.SeverityTicket),
		mkAlert("a3", "ticket-b", "search", slo.SeverityTicket),
		mkAlert("a4", "ticket-c", "search", slo.SeverityTicket),
		mkAlert("a5", "page-b", "billing", slo.SeverityPage),
	}
	groups := router.Route(alerts)
	if len(groups) != 4 {
		t.Fatalf("expected 4 groups, got %d: %+v", len(groups), groups)
	}
	payPage := groupByKey(groups, "pay-page|service=pay,alertname=page-a")
	if payPage == nil || payPage.Receiver != "pay-page" || payPage.Count != 1 {
		t.Fatalf("tree child route should win for pay page: %+v", payPage)
	}
	payTicket := groupByKey(groups, "ops|service=pay")
	if payTicket == nil || payTicket.Count != 1 || payTicket.Alerts[0].Fingerprint != "a2" {
		t.Fatalf("pay ticket should fall back to parent ops route: %+v", payTicket)
	}
	searchTickets := groupByKey(groups, "ticket-recv|service=search")
	if searchTickets == nil || searchTickets.Count != 2 || searchTickets.MaxSeverity != slo.SeverityTicket {
		t.Fatalf("search tickets must aggregate: %+v", searchTickets)
	}
	if names := searchTickets.AlertNames(); len(names) != 2 || names[0] != "ticket-b" || names[1] != "ticket-c" {
		t.Fatalf("aggregated alerts not sorted: %v", names)
	}
	billingPage := groupByKey(groups, "page-recv|service=billing,severity=page")
	if billingPage == nil || billingPage.Count != 1 {
		t.Fatalf("billing page should match page-recv: %+v", billingPage)
	}

	notifier := &slo.MemoryNotifier{}
	notifier.Notify(groups)
	if last := notifier.Last(); len(last) != 4 {
		t.Fatalf("notifier recorded %d groups, want 4", len(last))
	}
}

func TestEngineDispatchAndAccessorSurface(t *testing.T) {
	base := utcDate(2026, 1, 15, 10, 0)
	clock := slo.NewVirtualClock(base)
	notifier := &slo.MemoryNotifier{}
	router := slo.NewRouter(slo.NewRoute("ops", nil, []string{"service"}))
	engine := slo.NewEngine(clock,
		slo.WithRouter(router),
		slo.WithStoreGrace(7*time.Minute),
		slo.WithStoreRingCapacity(5000),
	)

	rule := engineDualRule("dispatch", "svc", slo.SeverityPage, 0, time.Minute, 1, 100)
	if err := engine.AddRule(rule); err != nil {
		t.Fatal(err)
	}
	if rules := engine.Rules(); len(rules) != 1 || rules[0].ID != "dispatch" {
		t.Fatalf("Rules() wrong: %+v", rules)
	}

	store := engine.Store("svc")
	if store.Grace() != 7*time.Minute || store.Capacity() != 5000 {
		t.Fatalf("engine store options not applied: grace=%s cap=%d", store.Grace(), store.Capacity())
	}

	if err := engine.AddSilence(slo.Silence{
		ID: "book-silence", StartsAt: base, EndsAt: base.Add(time.Hour),
		Matchers: []slo.Matcher{slo.MustMatcher("service", "other", slo.OpEqual)},
	}); err != nil {
		t.Fatal(err)
	}
	if active := engine.SilenceBook().ActiveAt(base.Add(time.Minute)); len(active) != 1 || active[0].ID != "book-silence" {
		t.Fatalf("ActiveAt wrong: %+v", active)
	}
	engine.SetRouter(slo.DefaultRouter())

	// SystemClock is the production Clock and must return a real time.
	if (slo.SystemClock{}).Now().IsZero() {
		t.Fatal("SystemClock.Now returned zero")
	}

	engine.Ingest("svc", base, 100, 20)
	clock.Advance(time.Minute)
	report := engine.Dispatch(notifier)
	if !report.At.Equal(base.Add(time.Minute)) {
		t.Fatalf("report.At = %v, want %v", report.At, base.Add(time.Minute))
	}
	last := notifier.Last()
	if len(last) != 1 || last[0].Receiver != "default" || last[0].Count != 1 {
		t.Fatalf("Dispatch must deliver one aggregated group: %+v", last)
	}
	if batches := notifier.Snapshot(); len(batches) != 1 {
		t.Fatalf("notifier batches = %d, want 1", len(batches))
	}
	if got := engine.Metrics().Evaluations; got != 1 {
		t.Fatalf("Dispatch should run exactly one evaluation, got %d", got)
	}
}
