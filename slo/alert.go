package slo

import (
	"sort"
	"sync"
	"time"
)

// AlertState is the lifecycle state of one rule instance.
type AlertState string

const (
	// StatePending means the condition currently holds but the PendingFor
	// debounce duration has not elapsed.
	StatePending AlertState = "pending"
	// StateFiring means the condition holds and debounce elapsed; the
	// alert is eligible for routing subject to suppression/silence.
	StateFiring AlertState = "firing"
	// StateResolved means the condition cleared and the alert is retained
	// for the ResolveHold window before removal.
	StateResolved AlertState = "resolved"
)

// Alert is the tracked lifecycle instance of one rule on one service.
type Alert struct {
	Fingerprint string
	RuleID      string
	AlertName   string
	Service     string
	Severity    Severity
	State       AlertState
	Labels      map[string]string

	StartedAt       time.Time
	FiredAt         time.Time
	ResolvedAt      time.Time
	ResolvedUntil   time.Time
	LastEvaluatedAt time.Time

	// MatchedPairs lists the pair names that satisfied the rule on the
	// latest evaluation.
	MatchedPairs []string
	// LastEval is the full latest rule evaluation.
	LastEval RuleEvaluation

	// Suppressed is true when a higher-severity Firing alert exists for
	// the same service. Suppression is independent of silence.
	Suppressed bool
	// SuppressedBy is the fingerprint of the suppressing alert.
	SuppressedBy string
	// Silenced is true when an active SilenceMatcher matches the labels.
	Silenced bool
	// SilencedBy is the ID of the matching silence.
	SilencedBy string
}

// EngineMetrics holds cumulative engine counters.
type EngineMetrics struct {
	Evaluations    int64
	RulesEvaluated int64
	AlertsCreated  int64
	AlertsFired    int64
	AlertsResolved int64
	AlertsClosed   int64
	PendingReset   int64
}

// Report is the deterministic result of one Engine.Evaluate call.
type Report struct {
	At time.Time
	// Evaluations maps rule ID to its latest evaluation.
	Evaluations map[string]RuleEvaluation
	// Alerts contains every tracked alert sorted by fingerprint.
	Alerts   []*Alert
	Pending  []*Alert
	Firing   []*Alert
	Resolved []*Alert
	// Suppressed contains Firing alerts currently suppressed.
	Suppressed []*Alert
	// Silenced contains alerts currently matched by an active silence.
	Silenced []*Alert
	// Groups are the routed, notify-eligible groups (Firing and neither
	// suppressed nor silenced).
	Groups []*RouteGroup
	// StoreMetrics snapshots per service store counters.
	StoreMetrics map[string]StoreMetrics
	Metrics      EngineMetrics
}

// EngineOption configures an Engine.
type EngineOption func(*Engine)

// WithSuppression enables or disables severity-based same-service
// suppression (enabled by default).
func WithSuppression(enabled bool) EngineOption {
	return func(e *Engine) { e.suppressionEnabled = enabled }
}

// WithRouter installs the routing tree used for group aggregation.
func WithRouter(router *Router) EngineOption {
	return func(e *Engine) {
		if router != nil {
			e.router = router
		}
	}
}

// WithSilenceBook installs the silence book (a fresh empty book is used
// by default).
func WithSilenceBook(book *SilenceBook) EngineOption {
	return func(e *Engine) {
		if book != nil {
			e.silences = book
		}
	}
}

// WithStoreGrace sets the late-arrival grace for per-service stores
// created lazily by the engine.
func WithStoreGrace(grace time.Duration) EngineOption {
	return func(e *Engine) { e.storeOptions = append(e.storeOptions, WithGrace(grace)) }
}

// WithRingCapacity sets the ring capacity for per-service stores created
// lazily by the engine.
func WithStoreRingCapacity(minutes int) EngineOption {
	return func(e *Engine) { e.storeOptions = append(e.storeOptions, WithRingCapacity(minutes)) }
}

// Engine evaluates rules against per-service ring stores and maintains the
// alert lifecycle, suppression, silences and routing groups. All time is
// read from the injected Clock.
type Engine struct {
	clk Clock
	mu  sync.Mutex

	rules []*Rule

	stores             map[string]*Store
	storeOptions       []StoreOption
	silences           *SilenceBook
	router             *Router
	suppressionEnabled bool

	alerts  map[string]*Alert
	metrics EngineMetrics
}

// NewEngine creates an engine driven by clk.
func NewEngine(clk Clock, opts ...EngineOption) *Engine {
	engine := &Engine{
		clk:                clk,
		stores:             make(map[string]*Store),
		silences:           NewSilenceBook(),
		router:             DefaultRouter(),
		suppressionEnabled: true,
		alerts:             make(map[string]*Alert),
	}
	for _, opt := range opts {
		opt(engine)
	}
	return engine
}

// AddRule validates and registers a rule. Rules are kept sorted by ID so
// evaluation and report ordering are deterministic.
func (e *Engine) AddRule(rule *Rule) error {
	if err := rule.Validate(); err != nil {
		return err
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	e.rules = append(e.rules, rule)
	sort.Slice(e.rules, func(i, j int) bool { return e.rules[i].ID < e.rules[j].ID })
	return nil
}

// Rules returns the registered rules sorted by ID.
func (e *Engine) Rules() []*Rule {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]*Rule, len(e.rules))
	copy(out, e.rules)
	return out
}

// SilenceBook returns the engine's silence book.
func (e *Engine) SilenceBook() *SilenceBook { return e.silences }

// AddSilence adds a maintenance silence to the engine book.
func (e *Engine) AddSilence(silence Silence) error {
	return e.silences.Add(silence)
}

// SetRouter replaces the routing tree.
func (e *Engine) SetRouter(router *Router) {
	if router == nil {
		return
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	e.router = router
}

// Store returns the ring store for service, creating it with the engine
// store options on first use.
func (e *Engine) Store(service string) *Store {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.storeLocked(service)
}

func (e *Engine) storeLocked(service string) *Store {
	store, ok := e.stores[service]
	if !ok {
		store = NewStore(e.clk, e.storeOptions...)
		e.stores[service] = store
	}
	return store
}

// RegisterStore attaches a caller-owned store for service (for custom
// ring configuration or shared stores).
func (e *Engine) RegisterStore(service string, store *Store) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.stores[service] = store
}

// Ingest merges a metric point into the service's minute ring store.
func (e *Engine) Ingest(service string, ts time.Time, total, good int64) IngestReport {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.storeLocked(service).Ingest(ts, total, good)
}

// Alert returns the tracked alert with fingerprint, or nil.
func (e *Engine) Alert(fingerprint string) *Alert {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.alerts[fingerprint]
}

// Alerts returns all tracked alerts sorted by fingerprint.
func (e *Engine) Alerts() []*Alert {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]*Alert, 0, len(e.alerts))
	for _, alert := range e.alerts {
		out = append(out, alert)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Fingerprint < out[j].Fingerprint })
	return out
}

// Metrics returns a copy of engine cumulative metrics.
func (e *Engine) Metrics() EngineMetrics {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.metrics
}

// Evaluate runs one evaluation at the current clock time.
func (e *Engine) Evaluate() *Report {
	return e.evaluate(e.clk.Now())
}

// Dispatch evaluates and delivers the routed groups to notifier.
func (e *Engine) Dispatch(notifier Notifier) *Report {
	report := e.Evaluate()
	if notifier != nil {
		notifier.Notify(report.Groups)
	}
	return report
}

func (e *Engine) evaluate(now time.Time) *Report {
	e.mu.Lock()
	defer e.mu.Unlock()

	e.metrics.Evaluations++
	evaluations := make(map[string]RuleEvaluation, len(e.rules))

	for _, rule := range e.rules {
		e.metrics.RulesEvaluated++
		store := e.storeLocked(rule.Service)
		evaluation := EvaluateRule(rule, store, now)
		evaluations[rule.ID] = evaluation
		e.reconcileLocked(rule, evaluation, now)
	}

	e.applyDispositionsLocked(now)
	return e.buildReportLocked(now, evaluations)
}

// reconcileLocked updates the lifecycle state machine for one rule.
func (e *Engine) reconcileLocked(rule *Rule, evaluation RuleEvaluation, now time.Time) {
	fingerprint := rule.Fingerprint()
	alert := e.alerts[fingerprint]

	if evaluation.Triggered {
		matched := evaluation.MatchedPairNames()
		if alert == nil {
			alert = &Alert{
				Fingerprint:     fingerprint,
				RuleID:          rule.ID,
				AlertName:       rule.Name(),
				Service:         rule.Service,
				Severity:        rule.Severity,
				Labels:          rule.LabelSet(),
				State:           StatePending,
				StartedAt:       now,
				LastEvaluatedAt: now,
				MatchedPairs:    matched,
				LastEval:        evaluation,
			}
			e.alerts[fingerprint] = alert
			e.metrics.AlertsCreated++
			if rule.PendingFor <= 0 {
				alert.State = StateFiring
				alert.FiredAt = now
				e.metrics.AlertsFired++
			}
			return
		}

		alert.Labels = rule.LabelSet()
		alert.LastEvaluatedAt = now
		alert.MatchedPairs = matched
		alert.LastEval = evaluation

		switch alert.State {
		case StatePending:
			// Debounce: fire only once the condition has continuously
			// held for PendingFor. Boundary is inclusive (>=).
			if now.Sub(alert.StartedAt) >= rule.PendingFor {
				alert.State = StateFiring
				alert.FiredAt = now
				e.metrics.AlertsFired++
			}
		case StateResolved:
			// Condition returned inside the resolve hold window: the
			// alert goes straight back to Firing.
			alert.State = StateFiring
			alert.FiredAt = now
			alert.ResolvedAt = time.Time{}
			alert.ResolvedUntil = time.Time{}
			e.metrics.AlertsFired++
		case StateFiring:
			// Stay firing.
		}
		return
	}

	// Condition is currently false.
	if alert == nil {
		return
	}
	alert.LastEvaluatedAt = now
	alert.MatchedPairs = nil
	alert.LastEval = evaluation

	switch alert.State {
	case StatePending:
		// A blip before debounce completes cancels the pending alert.
		delete(e.alerts, fingerprint)
		e.metrics.PendingReset++
	case StateFiring:
		alert.State = StateResolved
		alert.ResolvedAt = now
		alert.ResolvedUntil = now.Add(rule.ResolveHold)
		e.metrics.AlertsResolved++
	case StateResolved:
		// The hold window is half-open: at ResolvedUntil the alert is
		// closed and removed.
		if !now.Before(alert.ResolvedUntil) {
			delete(e.alerts, fingerprint)
			e.metrics.AlertsClosed++
		}
	}
}

// applyDispositionsLocked computes suppression and silence flags for every
// tracked alert. Suppression source is any Firing alert of strictly
// higher severity for the same service; silenced high-priority alerts
// still act as suppression sources (silence is a notification-level
// mute, independent of evaluation/suppression).
func (e *Engine) applyDispositionsLocked(now time.Time) {
	topSeverity := make(map[string]Severity)
	topFingerprint := make(map[string]string)
	for _, alert := range e.alerts {
		if alert.State != StateFiring {
			continue
		}
		if current, ok := topSeverity[alert.Service]; !ok || alert.Severity > current {
			topSeverity[alert.Service] = alert.Severity
			topFingerprint[alert.Service] = alert.Fingerprint
		}
	}

	for _, alert := range e.alerts {
		alert.Suppressed = false
		alert.SuppressedBy = ""
		alert.Silenced = false
		alert.SilencedBy = ""

		if e.suppressionEnabled && alert.State == StateFiring {
			if top, ok := topSeverity[alert.Service]; ok && top > alert.Severity {
				alert.Suppressed = true
				alert.SuppressedBy = topFingerprint[alert.Service]
			}
		}
		if silence, ok := e.silences.FindMatch(alert.Labels, now); ok {
			alert.Silenced = true
			alert.SilencedBy = silence.ID
		}
	}
}

func (e *Engine) buildReportLocked(now time.Time, evaluations map[string]RuleEvaluation) *Report {
	report := &Report{
		At:           now,
		Evaluations:  evaluations,
		StoreMetrics: make(map[string]StoreMetrics, len(e.stores)),
		Metrics:      e.metrics,
	}

	for _, alert := range e.alerts {
		report.Alerts = append(report.Alerts, alert)
		switch alert.State {
		case StatePending:
			report.Pending = append(report.Pending, alert)
		case StateFiring:
			report.Firing = append(report.Firing, alert)
		case StateResolved:
			report.Resolved = append(report.Resolved, alert)
		}
		if alert.Suppressed {
			report.Suppressed = append(report.Suppressed, alert)
		}
		if alert.Silenced {
			report.Silenced = append(report.Silenced, alert)
		}
	}

	sortAlerts := func(alerts []*Alert) {
		sort.Slice(alerts, func(i, j int) bool {
			return alerts[i].Fingerprint < alerts[j].Fingerprint
		})
	}
	sortAlerts(report.Alerts)
	sortAlerts(report.Pending)
	sortAlerts(report.Firing)
	sortAlerts(report.Resolved)
	sortAlerts(report.Suppressed)
	sortAlerts(report.Silenced)

	eligible := make([]*Alert, 0, len(report.Firing))
	for _, alert := range report.Firing {
		if !alert.Suppressed && !alert.Silenced {
			eligible = append(eligible, alert)
		}
	}
	report.Groups = e.router.Route(eligible)

	for service, store := range e.stores {
		report.StoreMetrics[service] = store.Metrics()
	}
	return report
}
