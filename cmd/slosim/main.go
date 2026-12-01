// Command slosim runs a deterministic minute-by-minute Multi-Window
// Multi-Burn-Rate SLO alerting simulation against an injectable virtual
// clock. It is a usage example for the prescreen.local/ps-d69247a44e/slo
// package and requires no external dependencies.
//
// Run:
//
//	go run ./cmd/slosim
package main

import (
	"fmt"
	"strings"
	"time"

	"prescreen.local/ps-d69247a44e/slo"
)

func main() {
	base := time.Date(2026, 12, 1, 10, 0, 0, 0, time.UTC)
	clock := slo.NewVirtualClock(base)
	book := slo.NewSilenceBook()
	engine := slo.NewEngine(clock, slo.WithSilenceBook(book))

	page := &slo.Rule{
		ID: "checkout-page", Service: "checkout", Severity: slo.SeverityPage,
		Target: 0.5, PendingFor: 2 * time.Minute, ResolveHold: 3 * time.Minute,
		MinEvents: 300,
		Pairs: []slo.WindowPair{{
			Name: "1m/3m", Short: time.Minute, Long: 3 * time.Minute,
			ShortBurnThreshold: 1, LongBurnThreshold: 1,
		}},
	}
	ticket := &slo.Rule{
		ID: "checkout-ticket", Service: "checkout", Severity: slo.SeverityTicket,
		Target: 0.5, PendingFor: time.Minute, ResolveHold: 2 * time.Minute,
		MinEvents: 300,
		Pairs: []slo.WindowPair{{
			Name: "1m/3m", Short: time.Minute, Long: 3 * time.Minute,
			ShortBurnThreshold: 0.5, LongBurnThreshold: 0.5,
		}},
	}
	if err := engine.AddRule(page); err != nil {
		panic(err)
	}
	if err := engine.AddRule(ticket); err != nil {
		panic(err)
	}

	healthy := [2]int64{1000, 1000}
	hot := [2]int64{1000, 200}

	step := func(label string, counts [2]int64) {
		minute := clock.Now().Truncate(time.Minute)
		if report := engine.Ingest("checkout", minute, counts[0], counts[1]); !report.Accepted {
			panic(fmt.Sprintf("ingest rejected: %+v", report))
		}
		clock.Advance(time.Minute)
		report := engine.Evaluate()
		fmt.Printf("[%s] eval@%s\n", label, clock.Now().Format("15:04"))
		for _, alert := range report.Alerts {
			flags := ""
			if alert.Suppressed {
				flags += " SUPPRESSED(" + strings.ReplaceAll(alert.SuppressedBy, "\x00", "/") + ")"
			}
			if alert.Silenced {
				flags += " SILENCED(" + alert.SilencedBy + ")"
			}
			fmt.Printf("  - %-18s %-7s severity=%-6s matched=%v%s\n",
				alert.RuleID, alert.State, alert.Severity, alert.MatchedPairs, flags)
		}
		for _, group := range report.Groups {
			names := make([]string, 0, len(group.Alerts))
			for _, alert := range group.Alerts {
				names = append(names, alert.RuleID)
			}
			fmt.Printf("  -> route receiver=%s group=%s alerts=%v maxSeverity=%s\n",
				group.Receiver, group.GroupKey, names, group.MaxSeverity)
		}
		if len(report.Alerts) == 0 && len(report.Groups) == 0 {
			fmt.Println("  (no alerts, no routed groups)")
		}
	}

	step("healthy-1", healthy)
	step("healthy-2", healthy)
	step("burst-start", hot)
	step("burst-spread", hot)
	step("page-debounce", hot)
	step("page-fires", hot)

	if err := book.Add(slo.Silence{
		ID: "maint-checkout", Comment: "planned maintenance",
		StartsAt: clock.Now(), EndsAt: clock.Now().Add(30 * time.Minute),
		Matchers: []slo.Matcher{slo.MustParseMatcher("service=checkout")},
	}); err != nil {
		panic(err)
	}
	fmt.Println("[maintenance] silence added for checkout")
	report := engine.Evaluate()
	for _, group := range report.Groups {
		fmt.Printf("  -> route receiver=%s group=%s\n", group.Receiver, group.GroupKey)
	}
	for _, alert := range report.Alerts {
		fmt.Printf("  - %-18s %-7s silenced=%v by=%s suppressed=%v\n",
			alert.RuleID, alert.State, alert.Silenced, alert.SilencedBy, alert.Suppressed)
	}

	book.Remove("maint-checkout")
	for i := 0; i < 4; i++ {
		step(fmt.Sprintf("recovery-%d", i+1), healthy)
	}

	fmt.Printf("final engine metrics: %+v\n", engine.Metrics())
}
