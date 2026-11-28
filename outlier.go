package xdsbalancer

import (
	"context"
	"math"
	"math/rand"
	"sort"
	"sync"
	"time"
)

// EjectionReason identifies the outlier-detection algorithm that selected a
// host.
type EjectionReason string

const (
	ReasonSuccessRate       EjectionReason = "success_rate"
	ReasonFailurePercentage EjectionReason = "failure_percentage"
)

// HostStats is the sample window for one endpoint.
type HostStats struct {
	TotalRequests uint64
	Failures      uint64
}

// Successes returns the number of successful requests in the window.
func (s HostStats) Successes() uint64 {
	if s.Failures >= s.TotalRequests {
		return 0
	}
	return s.TotalRequests - s.Failures
}

// SuccessRate returns a value in [0, 1]. An empty sample window has rate 0.
func (s HostStats) SuccessRate() float64 {
	if s.TotalRequests == 0 {
		return 0
	}
	return float64(s.Successes()) / float64(s.TotalRequests)
}

// FailurePercentage returns a value in [0, 100].
func (s HostStats) FailurePercentage() float64 {
	if s.TotalRequests == 0 {
		return 0
	}
	failures := s.Failures
	if failures > s.TotalRequests {
		failures = s.TotalRequests
	}
	return float64(failures) * 100 / float64(s.TotalRequests)
}

// SuccessRateConfig configures the mean/stdev success-rate algorithm.
type SuccessRateConfig struct {
	// StdevFactor widens the ejection boundary below the cluster mean.
	StdevFactor float64
	// RequestVolume is the minimum per-host sample count.
	RequestVolume uint64
	// MinimumHosts is the minimum number of hosts with enough samples.
	MinimumHosts int
	// EnforcingPercentage scales the detector-level enforcement percentage.
	EnforcingPercentage float64
}

// FailurePercentageConfig configures the fixed failure-percentage algorithm.
type FailurePercentageConfig struct {
	// Threshold is a percentage in [0, 100].
	Threshold float64
	// RequestVolume is the minimum per-host sample count.
	RequestVolume uint64
	// MinimumHosts is the minimum number of hosts with enough samples.
	MinimumHosts int
	// EnforcingPercentage scales the detector-level enforcement percentage.
	EnforcingPercentage float64
}

// OutlierConfig controls periodic outlier detection. A zero EnforcingPercentage
// disables enforcement, which makes it possible to configure a dry-run mode.
// Use DefaultOutlierConfig for the usual active configuration.
type OutlierConfig struct {
	Interval            time.Duration
	BaseEjectionTime    time.Duration
	MaxEjectionTime     time.Duration
	MaxEjectionPercent  float64
	EnforcingPercentage float64
	// EjectionMultiplier is the linear multiplier step applied to consecutive
	// ejections. With the default value of 1, durations are base, 2*base,
	// 3*base, ... up to MaxEjectionTime.
	EjectionMultiplier float64
	SuccessRate        *SuccessRateConfig
	FailurePercentage  *FailurePercentageConfig
	RandomSeed         int64
}

// DefaultOutlierConfig returns an active, conservative dual-algorithm
// configuration.
func DefaultOutlierConfig() OutlierConfig {
	return OutlierConfig{
		Interval:            10 * time.Second,
		BaseEjectionTime:    30 * time.Second,
		MaxEjectionTime:     5 * time.Minute,
		MaxEjectionPercent:  10,
		EnforcingPercentage: 100,
		EjectionMultiplier:  1,
		SuccessRate: &SuccessRateConfig{
			StdevFactor:         1.9,
			RequestVolume:       100,
			MinimumHosts:        5,
			EnforcingPercentage: 100,
		},
		FailurePercentage: &FailurePercentageConfig{
			Threshold:           85,
			RequestVolume:       100,
			MinimumHosts:        5,
			EnforcingPercentage: 100,
		},
		RandomSeed: 1,
	}
}

// OutlierCandidate is a host selected by one detection algorithm.
type OutlierCandidate struct {
	HostID      string
	Reason      EjectionReason
	SuccessRate float64
	FailureRate float64
	Mean        float64
	Stddev      float64
	Threshold   float64
	SampleCount uint64
	Severity    float64
}

// EvaluateSuccessRate selects hosts whose success rate is below
// mean-stdevFactor*stddev. No host is selected unless the number of hosts with
// at least RequestVolume samples reaches MinimumHosts.
func EvaluateSuccessRate(stats map[string]HostStats, cfg SuccessRateConfig) []OutlierCandidate {
	minimumHosts := cfg.MinimumHosts
	if minimumHosts < 0 {
		minimumHosts = 0
	}

	eligible := make([]string, 0, len(stats))
	for host, sample := range stats {
		if sample.TotalRequests >= cfg.RequestVolume && sample.TotalRequests > 0 {
			eligible = append(eligible, host)
		}
	}
	if len(eligible) < minimumHosts || len(eligible) == 0 {
		return nil
	}
	sort.Strings(eligible)

	mean := 0.0
	for _, host := range eligible {
		mean += stats[host].SuccessRate()
	}
	mean /= float64(len(eligible))

	variance := 0.0
	for _, host := range eligible {
		delta := stats[host].SuccessRate() - mean
		variance += delta * delta
	}
	stddev := math.Sqrt(variance / float64(len(eligible)))
	boundary := mean - cfg.StdevFactor*stddev

	candidates := make([]OutlierCandidate, 0)
	for _, host := range eligible {
		rate := stats[host].SuccessRate()
		if rate+floatEpsilon >= boundary {
			continue
		}
		candidates = append(candidates, OutlierCandidate{
			HostID:      host,
			Reason:      ReasonSuccessRate,
			SuccessRate: rate,
			Mean:        mean,
			Stddev:      stddev,
			Threshold:   boundary,
			SampleCount: stats[host].TotalRequests,
			Severity:    boundary - rate,
		})
	}
	return candidates
}

// EvaluateFailurePercentage selects hosts whose failure percentage is strictly
// greater than cfg.Threshold after satisfying the sample gates.
func EvaluateFailurePercentage(stats map[string]HostStats, cfg FailurePercentageConfig) []OutlierCandidate {
	minimumHosts := cfg.MinimumHosts
	if minimumHosts < 0 {
		minimumHosts = 0
	}

	eligible := make([]string, 0, len(stats))
	for host, sample := range stats {
		if sample.TotalRequests >= cfg.RequestVolume && sample.TotalRequests > 0 {
			eligible = append(eligible, host)
		}
	}
	if len(eligible) < minimumHosts || len(eligible) == 0 {
		return nil
	}
	sort.Strings(eligible)

	candidates := make([]OutlierCandidate, 0)
	for _, host := range eligible {
		failureRate := stats[host].FailurePercentage()
		if failureRate+floatEpsilon <= cfg.Threshold {
			continue
		}
		candidates = append(candidates, OutlierCandidate{
			HostID:      host,
			Reason:      ReasonFailurePercentage,
			SuccessRate: stats[host].SuccessRate(),
			FailureRate: failureRate,
			Threshold:   cfg.Threshold,
			SampleCount: stats[host].TotalRequests,
			Severity:    failureRate - cfg.Threshold,
		})
	}
	return candidates
}

// EjectionEvent describes an ejection applied during Evaluate.
type EjectionEvent struct {
	HostID               string
	Reasons              []EjectionReason
	Duration             time.Duration
	EjectedUntil         time.Time
	ConsecutiveEjections int
	Multiplier           float64
}

// HostState is a point-in-time view of a host's ejection state.
type HostState struct {
	HostID               string
	Ejected              bool
	EjectedUntil         time.Time
	LastEjectedAt        time.Time
	ConsecutiveEjections int
	EjectionMultiplier   float64
	Recovering           bool
}

type hostRecord struct {
	id     string
	stats  HostStats
	state  HostState
	active bool
}

// OutlierDetector owns per-host sample windows and ejection state. Evaluate is
// normally called once per Interval, but it is safe to call manually.
type OutlierDetector struct {
	mu       sync.Mutex
	cfg      OutlierConfig
	hosts    map[string]*hostRecord
	rng      *rand.Rand
	lastEval time.Time
}

// NewOutlierDetector creates a detector. Duration and multiplier zero values
// are replaced with safe defaults; enforcement and ejection percentages are
// honored literally, including zero for dry-run mode.
func NewOutlierDetector(cfg OutlierConfig) *OutlierDetector {
	if cfg.Interval <= 0 {
		cfg.Interval = 10 * time.Second
	}
	if cfg.BaseEjectionTime <= 0 {
		cfg.BaseEjectionTime = 30 * time.Second
	}
	if cfg.MaxEjectionTime <= 0 {
		cfg.MaxEjectionTime = 5 * time.Minute
	}
	if cfg.MaxEjectionTime < cfg.BaseEjectionTime {
		cfg.MaxEjectionTime = cfg.BaseEjectionTime
	}
	if cfg.EjectionMultiplier <= 0 {
		cfg.EjectionMultiplier = 1
	}
	if cfg.SuccessRate != nil {
		copy := *cfg.SuccessRate
		cfg.SuccessRate = &copy
	}
	if cfg.FailurePercentage != nil {
		copy := *cfg.FailurePercentage
		cfg.FailurePercentage = &copy
	}
	return &OutlierDetector{
		cfg:   cfg,
		hosts: make(map[string]*hostRecord),
		rng:   rand.New(rand.NewSource(cfg.RandomSeed)),
	}
}

// Config returns a defensive copy of the detector configuration.
func (d *OutlierDetector) Config() OutlierConfig {
	d.mu.Lock()
	defer d.mu.Unlock()
	cfg := d.cfg
	if cfg.SuccessRate != nil {
		copy := *cfg.SuccessRate
		cfg.SuccessRate = &copy
	}
	if cfg.FailurePercentage != nil {
		copy := *cfg.FailurePercentage
		cfg.FailurePercentage = &copy
	}
	return cfg
}

// RegisterHost adds a host to the detector without resetting existing state.
func (d *OutlierDetector) RegisterHost(hostID string) {
	if hostID == "" {
		return
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil {
		d.hosts[hostID] = &hostRecord{id: hostID, active: true}
		return
	}
	record.active = true
}

// RegisterHosts registers a collection of endpoint IDs.
func (d *OutlierDetector) RegisterHosts(hostIDs []string) {
	for _, hostID := range hostIDs {
		d.RegisterHost(hostID)
	}
}

// UnregisterHost removes a host and all retained state.
func (d *OutlierDetector) UnregisterHost(hostID string) {
	d.mu.Lock()
	defer d.mu.Unlock()
	delete(d.hosts, hostID)
}

func (d *OutlierDetector) record(hostID string, total, failures uint64) {
	if hostID == "" {
		return
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil {
		record = &hostRecord{id: hostID, active: true}
		d.hosts[hostID] = record
	}
	record.stats.TotalRequests += total
	record.stats.Failures += failures
	if record.stats.Failures > record.stats.TotalRequests {
		record.stats.Failures = record.stats.TotalRequests
	}
}

// Record records one request outcome.
func (d *OutlierDetector) Record(hostID string, success bool) {
	if success {
		d.RecordSuccess(hostID)
		return
	}
	d.RecordFailure(hostID)
}

// RecordSuccess records one successful request.
func (d *OutlierDetector) RecordSuccess(hostID string) {
	d.record(hostID, 1, 0)
}

// RecordFailure records one failed request.
func (d *OutlierDetector) RecordFailure(hostID string) {
	d.record(hostID, 1, 1)
}

// RecordBatch adds a pre-aggregated sample.
func (d *OutlierDetector) RecordBatch(hostID string, total, failures uint64) {
	d.record(hostID, total, failures)
}

// SetStats replaces the current sample window for a host. It is useful when
// samples are collected by rolling counters outside the detector.
func (d *OutlierDetector) SetStats(hostID string, total, failures uint64) {
	if hostID == "" {
		return
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil {
		record = &hostRecord{id: hostID, active: true}
		d.hosts[hostID] = record
	}
	if failures > total {
		failures = total
	}
	record.stats = HostStats{TotalRequests: total, Failures: failures}
}

// Stats returns the current sample window.
func (d *OutlierDetector) Stats(hostID string) HostStats {
	d.mu.Lock()
	defer d.mu.Unlock()
	if record := d.hosts[hostID]; record != nil {
		return record.stats
	}
	return HostStats{}
}

// ClearStats clears every host's sample window without touching ejection state.
func (d *OutlierDetector) ClearStats() {
	d.mu.Lock()
	defer d.mu.Unlock()
	for _, record := range d.hosts {
		record.stats = HostStats{}
	}
}

// Evaluate runs both configured algorithms at now, applies enforcement
// percentages and max_ejection_percent, and returns the applied ejections.
// Sample windows are consumed by the evaluation.
func (d *OutlierDetector) Evaluate(now time.Time) []EjectionEvent {
	if now.IsZero() {
		now = time.Now()
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	d.lastEval = now
	d.expireLocked(now)

	stats := make(map[string]HostStats, len(d.hosts))
	for hostID, record := range d.hosts {
		if !record.active || record.state.Ejected {
			continue
		}
		if record.stats.TotalRequests > 0 {
			stats[hostID] = record.stats
		}
	}

	type candidate struct {
		host     string
		reasons  []EjectionReason
		severity float64
	}
	byHost := make(map[string]*candidate)
	detectedHosts := make(map[string]bool)
	addCandidate := func(c OutlierCandidate) {
		detectedHosts[c.HostID] = true
		item := byHost[c.HostID]
		if item == nil {
			item = &candidate{host: c.HostID}
			byHost[c.HostID] = item
		}
		item.reasons = append(item.reasons, c.Reason)
		if c.Severity > item.severity {
			item.severity = c.Severity
		}
	}

	if d.cfg.SuccessRate != nil {
		enforcement := d.effectiveEnforcement(d.cfg.SuccessRate.EnforcingPercentage)
		for _, c := range EvaluateSuccessRate(stats, *d.cfg.SuccessRate) {
			detectedHosts[c.HostID] = true
			if d.passEnforcement(enforcement, c.HostID, c.Reason, now) {
				addCandidate(c)
			}
		}
	}
	if d.cfg.FailurePercentage != nil {
		enforcement := d.effectiveEnforcement(d.cfg.FailurePercentage.EnforcingPercentage)
		for _, c := range EvaluateFailurePercentage(stats, *d.cfg.FailurePercentage) {
			detectedHosts[c.HostID] = true
			if d.passEnforcement(enforcement, c.HostID, c.Reason, now) {
				addCandidate(c)
			}
		}
	}

	// A host with a good sample window starts decaying its multiplier only
	// after it has actually returned to service.
	for hostID, record := range d.hosts {
		if !record.active || record.state.Ejected || record.stats.TotalRequests == 0 {
			continue
		}
		if detectedHosts[hostID] {
			continue
		}
		if record.state.ConsecutiveEjections > 0 {
			record.state.ConsecutiveEjections--
			record.state.EjectionMultiplier = 1 + float64(record.state.ConsecutiveEjections)*d.cfg.EjectionMultiplier
			if record.state.ConsecutiveEjections == 0 {
				record.state.Recovering = false
			}
		}
	}

	// Consume the interval's samples even when the ejection guard rejects a
	// host. This prevents an old violation from immediately ejecting a host in
	// the next interval.
	defer func() {
		for _, record := range d.hosts {
			record.stats = HostStats{}
		}
	}()

	if len(byHost) == 0 {
		return nil
	}
	candidates := make([]*candidate, 0, len(byHost))
	for _, item := range byHost {
		sort.Slice(item.reasons, func(i, j int) bool { return item.reasons[i] < item.reasons[j] })
		candidates = append(candidates, item)
	}
	sort.Slice(candidates, func(i, j int) bool {
		if candidates[i].severity != candidates[j].severity {
			return candidates[i].severity > candidates[j].severity
		}
		return candidates[i].host < candidates[j].host
	})

	limit := maxEjectionHosts(len(d.hosts), d.cfg.MaxEjectionPercent)
	current := 0
	for _, record := range d.hosts {
		if record.active && record.state.Ejected {
			current++
		}
	}
	slots := limit - current
	if slots <= 0 {
		return nil
	}
	if slots > len(candidates) {
		slots = len(candidates)
	}

	events := make([]EjectionEvent, 0, slots)
	for _, item := range candidates[:slots] {
		record := d.hosts[item.host]
		if record == nil {
			continue
		}
		event := d.ejectLocked(record, now)
		event.Reasons = append([]EjectionReason(nil), item.reasons...)
		events = append(events, event)
	}
	return events
}

// EvaluateAt is an alias for Evaluate.
func (d *OutlierDetector) EvaluateAt(now time.Time) []EjectionEvent {
	return d.Evaluate(now)
}

func (d *OutlierDetector) effectiveEnforcement(algorithmPercentage float64) float64 {
	global := d.cfg.EnforcingPercentage
	if global <= 0 {
		return 0
	}
	// Zero at the algorithm level means "inherit the detector-level setting".
	// This makes concise configurations useful while a zero detector value
	// remains an explicit dry-run switch.
	if algorithmPercentage <= 0 {
		algorithmPercentage = 100
	}
	value := global * algorithmPercentage / 100
	if value >= 100 {
		return 100
	}
	return value
}

func (d *OutlierDetector) passEnforcement(percentage float64, hostID string, reason EjectionReason, now time.Time) bool {
	if percentage <= 0 {
		return false
	}
	if percentage >= 100 {
		return true
	}
	// Advance the PRNG once for each host/algorithm decision. Ejection events
	// are sorted, so tests remain deterministic for a fixed seed.
	_ = hostID
	_ = reason
	_ = now
	return d.rng.Float64()*100 < percentage
}

func (d *OutlierDetector) expireLocked(now time.Time) {
	for _, record := range d.hosts {
		if !record.state.Ejected {
			continue
		}
		if !now.Before(record.state.EjectedUntil) {
			record.state.Ejected = false
			record.state.Recovering = true
		}
	}
}

func (d *OutlierDetector) ejectLocked(record *hostRecord, now time.Time) EjectionEvent {
	record.state.ConsecutiveEjections++
	multiplier := 1 + float64(record.state.ConsecutiveEjections-1)*d.cfg.EjectionMultiplier
	duration := time.Duration(float64(d.cfg.BaseEjectionTime) * multiplier)
	if multiplier > 0 && d.cfg.MaxEjectionTime > 0 && duration > d.cfg.MaxEjectionTime {
		duration = d.cfg.MaxEjectionTime
	}
	if duration <= 0 {
		duration = d.cfg.BaseEjectionTime
	}

	record.state.Ejected = true
	record.state.Recovering = false
	record.state.LastEjectedAt = now
	record.state.EjectedUntil = now.Add(duration)
	record.state.EjectionMultiplier = multiplier
	return EjectionEvent{
		HostID:               record.id,
		Duration:             duration,
		EjectedUntil:         record.state.EjectedUntil,
		ConsecutiveEjections: record.state.ConsecutiveEjections,
		Multiplier:           multiplier,
	}
}

// maxEjectionHosts implements the percentage guard. The floor is intentional:
// the ejected percentage must not exceed the configured percentage, except for
// the required one-host minimum whenever the percentage is positive.
func maxEjectionHosts(total int, percentage float64) int {
	if total <= 0 || percentage <= 0 || math.IsNaN(percentage) {
		return 0
	}
	if math.IsInf(percentage, 1) {
		return total
	}
	if percentage >= 100 {
		return total
	}
	limit := int(math.Floor(float64(total) * percentage / 100))
	if limit < 1 {
		limit = 1
	}
	if limit > total {
		limit = total
	}
	return limit
}

// MaxEjectionHosts returns the maximum number of simultaneously ejected hosts
// allowed by max_ejection_percent. A positive percentage always permits at
// least one host when total>0.
func MaxEjectionHosts(total int, percentage float64) int {
	return maxEjectionHosts(total, percentage)
}

// SweepExpired releases hosts whose ejection deadline has passed. It does not
// decay the consecutive-ejection multiplier; a healthy evaluation does that.
func (d *OutlierDetector) SweepExpired(now time.Time) []string {
	if now.IsZero() {
		now = time.Now()
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	released := make([]string, 0)
	for hostID, record := range d.hosts {
		if record.state.Ejected && !now.Before(record.state.EjectedUntil) {
			record.state.Ejected = false
			record.state.Recovering = true
			released = append(released, hostID)
		}
	}
	sort.Strings(released)
	return released
}

// IsEjected reports whether hostID is currently ejected at now.
func (d *OutlierDetector) IsEjected(hostID string, now time.Time) bool {
	if now.IsZero() {
		now = time.Now()
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil || !record.state.Ejected {
		return false
	}
	return now.Before(record.state.EjectedUntil)
}

// IsEjectedAt is an alias for IsEjected.
func (d *OutlierDetector) IsEjectedAt(hostID string, now time.Time) bool {
	return d.IsEjected(hostID, now)
}

// EjectedHosts returns the sorted set of hosts ejected at now.
func (d *OutlierDetector) EjectedHosts(now time.Time) []string {
	if now.IsZero() {
		now = time.Now()
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	hosts := make([]string, 0)
	for hostID, record := range d.hosts {
		if record.state.Ejected && now.Before(record.state.EjectedUntil) {
			hosts = append(hosts, hostID)
		}
	}
	sort.Strings(hosts)
	return hosts
}

// State returns a snapshot of one host's ejection state.
func (d *OutlierDetector) State(hostID string) HostState {
	d.mu.Lock()
	defer d.mu.Unlock()
	if record := d.hosts[hostID]; record != nil {
		state := record.state
		state.HostID = hostID
		return state
	}
	return HostState{HostID: hostID}
}

// States returns deterministic snapshots for all registered hosts.
func (d *OutlierDetector) States() []HostState {
	d.mu.Lock()
	defer d.mu.Unlock()
	hostIDs := make([]string, 0, len(d.hosts))
	for hostID := range d.hosts {
		hostIDs = append(hostIDs, hostID)
	}
	sort.Strings(hostIDs)
	states := make([]HostState, 0, len(hostIDs))
	for _, hostID := range hostIDs {
		state := d.hosts[hostID].state
		state.HostID = hostID
		states = append(states, state)
	}
	return states
}

// RecoverHost immediately clears a host's active ejection but retains its
// multiplier. The next healthy evaluation decays it by one step.
func (d *OutlierDetector) RecoverHost(hostID string) bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil {
		return false
	}
	record.state.Ejected = false
	record.state.Recovering = true
	return true
}

// DecayMultiplier decrements a non-ejected host's consecutive-ejection count by
// one step. It is useful for event-driven recovery outside Evaluate.
func (d *OutlierDetector) DecayMultiplier(hostID string) bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil || record.state.Ejected || record.state.ConsecutiveEjections == 0 {
		return false
	}
	record.state.ConsecutiveEjections--
	record.state.EjectionMultiplier = 1 + float64(record.state.ConsecutiveEjections)*d.cfg.EjectionMultiplier
	if record.state.ConsecutiveEjections == 0 {
		record.state.Recovering = false
	}
	return true
}

// ResetHost clears both samples and ejection state.
func (d *OutlierDetector) ResetHost(hostID string) {
	d.mu.Lock()
	defer d.mu.Unlock()
	record := d.hosts[hostID]
	if record == nil {
		return
	}
	record.stats = HostStats{}
	record.state = HostState{HostID: hostID}
}

// LastEvaluation returns the timestamp of the most recent Evaluate call.
func (d *OutlierDetector) LastEvaluation() time.Time {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.lastEval
}

// Run evaluates the detector every configured Interval until ctx is canceled.
// callback may be nil. Evaluation uses the wall clock.
func (d *OutlierDetector) Run(ctx context.Context, callback func([]EjectionEvent)) {
	if ctx == nil {
		ctx = context.Background()
	}
	interval := d.Config().Interval
	if interval <= 0 {
		interval = 10 * time.Second
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case now := <-ticker.C:
			events := d.Evaluate(now)
			if callback != nil && len(events) > 0 {
				callback(events)
			}
		}
	}
}

// EjectionDuration computes the uncapped/ capped linear duration for a
// consecutive ejection number. A consecutive value below one is treated as one.
func EjectionDuration(base, maximum time.Duration, consecutive int, multiplierStep float64) time.Duration {
	if consecutive < 1 {
		consecutive = 1
	}
	if multiplierStep <= 0 {
		multiplierStep = 1
	}
	multiplier := 1 + float64(consecutive-1)*multiplierStep
	duration := time.Duration(float64(base) * multiplier)
	if maximum > 0 && duration > maximum {
		return maximum
	}
	return duration
}
