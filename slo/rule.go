package slo

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"time"
)

// Severity is the alert priority. Larger values have higher priority and
// can suppress lower-severity alerts for the same service.
type Severity int

const (
	// SeverityNone is the zero value and should not be used on rules.
	SeverityNone Severity = 0
	// SeverityTicket is the low-priority (ticket) tier.
	SeverityTicket Severity = 1
	// SeverityPage is the high-priority (page) tier.
	SeverityPage Severity = 2
)

// String returns the canonical lowercase severity label used in alert
// labels and Silence Matchers.
func (s Severity) String() string {
	switch s {
	case SeverityPage:
		return "page"
	case SeverityTicket:
		return "ticket"
	default:
		return "none"
	}
}

// ParseSeverity parses "page" or "ticket" (case-insensitive).
func ParseSeverity(text string) (Severity, error) {
	switch strings.ToLower(strings.TrimSpace(text)) {
	case "page", "critical", "p1":
		return SeverityPage, nil
	case "ticket", "warning", "p2":
		return SeverityTicket, nil
	default:
		return SeverityNone, fmt.Errorf("slo: unknown severity %q", text)
	}
}

// WindowPair is one long/short dual-window burn-rate condition group.
// The pair fires only when BOTH the short and long window burn rates are
// strictly above their thresholds and the long-window sample count meets
// MinEvents (when positive).
type WindowPair struct {
	// Name identifies the pair in evaluation output, e.g. "5m/1h".
	Name string
	// Short is the short (fast-reacting) window, e.g. 5*time.Minute.
	Short time.Duration
	// Long is the long (stable) window, e.g. time.Hour. Must be > Short.
	Long time.Duration
	// ShortBurnThreshold is the strict burn-rate threshold for Short.
	ShortBurnThreshold float64
	// LongBurnThreshold is the strict burn-rate threshold for Long.
	LongBurnThreshold float64
	// MinEvents is the minimum Total event count in the Long window.
	// Zero means the rule-level Rule.MinEvents default applies; if that
	// is also zero no sample gate is enforced.
	MinEvents int64
}

func (p WindowPair) validate() error {
	if p.Short <= 0 {
		return errors.New("slo: window pair Short must be positive")
	}
	if p.Long <= p.Short {
		return fmt.Errorf("slo: window pair Long (%s) must be greater than Short (%s)", p.Long, p.Short)
	}
	if p.ShortBurnThreshold <= 0 || p.LongBurnThreshold <= 0 {
		return errors.New("slo: burn thresholds must be positive")
	}
	if p.MinEvents < 0 {
		return errors.New("slo: MinEvents must not be negative")
	}
	return nil
}

// Rule is an MWMB alert rule scoped to one service and SLO target. It may
// contain several WindowPair groups; the rule triggers when at least one
// pair fully satisfies its dual-window and sample gates.
type Rule struct {
	// ID is the unique rule identifier and fingerprint component.
	ID string
	// Service is the service the rule evaluates; suppression is scoped
	// per service.
	Service string
	// AlertName overrides the alertname label; defaults to ID.
	AlertName string
	// Severity drives page/ticket suppression.
	Severity Severity
	// Target is the SLO target fraction in (0,1), e.g. 0.999.
	Target float64
	// MinEvents is the default long-window sample gate for pairs whose
	// own MinEvents is zero.
	MinEvents int64
	// PendingFor is how long the condition must continuously hold before
	// the alert transitions Pending -> Firing (debounce). Zero fires
	// immediately on the first matching evaluation.
	PendingFor time.Duration
	// ResolveHold is how long a Firing alert stays in StateResolved after
	// the condition clears before being removed.
	ResolveHold time.Duration
	// Pairs are the dual-window groups evaluated by this rule.
	Pairs []WindowPair
	// Labels are extra alert labels. Base labels service/alertname/
	// severity/rule_id are always present and authoritative.
	Labels map[string]string
}

// Validate checks the rule configuration.
func (r *Rule) Validate() error {
	if r == nil {
		return errors.New("slo: nil rule")
	}
	if strings.TrimSpace(r.ID) == "" {
		return errors.New("slo: rule ID is required")
	}
	if strings.TrimSpace(r.Service) == "" {
		return fmt.Errorf("slo: rule %q: service is required", r.ID)
	}
	if r.Severity != SeverityPage && r.Severity != SeverityTicket {
		return fmt.Errorf("slo: rule %q: severity must be Page or Ticket", r.ID)
	}
	if r.Target <= 0 || r.Target >= 1 {
		return fmt.Errorf("slo: rule %q: Target must be in (0,1), got %v", r.ID, r.Target)
	}
	if r.MinEvents < 0 {
		return fmt.Errorf("slo: rule %q: MinEvents must not be negative", r.ID)
	}
	if r.PendingFor < 0 || r.ResolveHold < 0 {
		return fmt.Errorf("slo: rule %q: durations must not be negative", r.ID)
	}
	if len(r.Pairs) == 0 {
		return fmt.Errorf("slo: rule %q: at least one window pair is required", r.ID)
	}
	for i, pair := range r.Pairs {
		if err := pair.validate(); err != nil {
			return fmt.Errorf("slo: rule %q pair %d: %w", r.ID, i, err)
		}
	}
	return nil
}

// Name returns the alertname label value.
func (r *Rule) Name() string {
	if r.AlertName != "" {
		return r.AlertName
	}
	return r.ID
}

// Fingerprint returns the stable identity of the alert instance produced
// by this rule for its service.
func (r *Rule) Fingerprint() string {
	return r.Service + "\x00" + r.ID
}

// EffectiveMinEvents returns the pair-specific gate or the rule default.
func (r *Rule) EffectiveMinEvents(pair WindowPair) int64 {
	if pair.MinEvents > 0 {
		return pair.MinEvents
	}
	return r.MinEvents
}

// LabelSet returns the authoritative label set for alerts of this rule.
func (r *Rule) LabelSet() map[string]string {
	labels := make(map[string]string, len(r.Labels)+4)
	for key, value := range r.Labels {
		labels[key] = value
	}
	labels["service"] = r.Service
	labels["alertname"] = r.Name()
	labels["severity"] = r.Severity.String()
	labels["rule_id"] = r.ID
	return labels
}

// PairEvaluation is the full evaluation of one WindowPair at one instant.
type PairEvaluation struct {
	Pair  WindowPair
	Short WindowResult
	Long  WindowResult
	// MinEvents is the effective sample gate used.
	MinEvents int64
	// LongEnough reports Long.Total >= MinEvents (gate disabled when
	// MinEvents == 0).
	LongEnough bool
	// ShortExceeded reports Short.BurnRate > Pair.ShortBurnThreshold.
	ShortExceeded bool
	// LongExceeded reports Long.BurnRate > Pair.LongBurnThreshold.
	LongExceeded bool
	// Fired is true iff the sample gate and both strict burn thresholds
	// are satisfied.
	Fired bool
	// NotFiringReason is the first failed gate code, or "" when Fired.
	NotFiringReason string
}

// Reason codes for PairEvaluation.NotFiringReason.
const (
	ReasonMinEvents = "min_events"
	ReasonShortBurn = "short_burn_threshold"
	ReasonLongBurn  = "long_burn_threshold"
)

// RuleEvaluation is the evaluation of all pairs of a rule.
type RuleEvaluation struct {
	Rule      *Rule
	At        time.Time
	Pairs     []PairEvaluation
	Triggered bool
	// Matched contains the pairs that fully fired, in rule order.
	Matched []PairEvaluation
}

// EvaluateRule evaluates every pair of r against store at now.
func EvaluateRule(rule *Rule, store *Store, now time.Time) RuleEvaluation {
	evaluation := RuleEvaluation{Rule: rule, At: now}
	for _, pair := range rule.Pairs {
		pe := PairEvaluation{Pair: pair}
		pe.Short = EvaluateWindow(store, now, pair.Short, rule.Target)
		pe.Long = EvaluateWindow(store, now, pair.Long, rule.Target)
		pe.MinEvents = rule.EffectiveMinEvents(pair)
		pe.LongEnough = pe.MinEvents <= 0 || pe.Long.Total >= pe.MinEvents
		// Strict "exceeds": equality with the threshold does not fire.
		pe.ShortExceeded = pe.Short.BurnRate > pair.ShortBurnThreshold
		pe.LongExceeded = pe.Long.BurnRate > pair.LongBurnThreshold
		switch {
		case !pe.LongEnough:
			pe.NotFiringReason = ReasonMinEvents
		case !pe.ShortExceeded:
			pe.NotFiringReason = ReasonShortBurn
		case !pe.LongExceeded:
			pe.NotFiringReason = ReasonLongBurn
		default:
			pe.Fired = true
			evaluation.Triggered = true
			evaluation.Matched = append(evaluation.Matched, pe)
		}
		evaluation.Pairs = append(evaluation.Pairs, pe)
	}
	return evaluation
}

// MatchedPairNames returns the names of fired pairs in rule order.
func (e RuleEvaluation) MatchedPairNames() []string {
	names := make([]string, 0, len(e.Matched))
	for _, matched := range e.Matched {
		names = append(names, matched.Pair.Name)
	}
	sort.Strings(names)
	return names
}

// ClassicMultiWindowPairs returns the three documented example dual-window
// groups with Google-SRE-style burn thresholds for a 99.9% SLO. The
// thresholds are configurable per pair; callers may override Target and
// MinEvents on the containing Rule.
func ClassicMultiWindowPairs() []WindowPair {
	return []WindowPair{
		{
			Name:               "5m/1h-fast-page",
			Short:              5 * time.Minute,
			Long:               time.Hour,
			ShortBurnThreshold: 14.4,
			LongBurnThreshold:  14.4,
		},
		{
			Name:               "30m/6h-slow-page",
			Short:              30 * time.Minute,
			Long:               6 * time.Hour,
			ShortBurnThreshold: 6,
			LongBurnThreshold:  6,
		},
		{
			Name:               "6h/3d-budget-ticket",
			Short:              6 * time.Hour,
			Long:               72 * time.Hour,
			ShortBurnThreshold: 1,
			LongBurnThreshold:  1,
		},
	}
}
