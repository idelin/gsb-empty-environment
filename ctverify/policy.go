package ctverify

import (
	"bytes"
	"errors"
	"time"
)

// AlertCode classifies a monitor or policy alert severity.
type AlertCode string

const (
	// AlertFutureTimestamp rejects an SCT whose timestamp is ahead of the
	// client clock beyond the allowed skew.
	AlertFutureTimestamp AlertCode = "FUTURE_TIMESTAMP"
	// AlertDuplicateLog rejects two SCTs issued by the same log.
	AlertDuplicateLog AlertCode = "DUPLICATE_LOG_ID"
	// AlertUnknownLog rejects an SCT from a log outside the trusted store.
	AlertUnknownLog AlertCode = "UNKNOWN_LOG"
	// AlertBadSCTSignature rejects a cryptographically invalid SCT.
	AlertBadSCTSignature AlertCode = "BAD_SCT_SIGNATURE"
	// AlertInsufficientDiversity rejects a set with too few distinct operators.
	AlertInsufficientDiversity AlertCode = "INSUFFICIENT_OPERATOR_DIVERSITY"
	// AlertSTHNotMonotonic rejects a newer STH whose tree size shrank.
	AlertSTHNotMonotonic AlertCode = "STH_NOT_MONOTONIC"
	// AlertConsistencyFailed rejects a newer STH whose consistency proof
	// against the previously observed tree head does not verify.
	AlertConsistencyFailed AlertCode = "CONSISTENCY_PROOF_FAILED"
	// AlertSplitViewDetected is the critical alert raised whenever a log could
	// have served different, mutually inconsistent views of its history.
	AlertSplitViewDetected AlertCode = "SPLIT_VIEW_DETECTED"
)

// Sentinel errors returned directly by verification entry points.
var (
	// ErrFutureTimestamp is returned for an SCT timestamp in the future.
	ErrFutureTimestamp = errors.New("ctverify: SCT timestamp is in the future")
	// ErrDuplicateLog is returned when more than one SCT shares a LogID.
	ErrDuplicateLog = errors.New("ctverify: duplicate SCT LogID")
	// ErrInsufficientDiversity is returned when the distinct-operator count is
	// below the required threshold.
	ErrInsufficientDiversity = errors.New("ctverify: insufficient log operator diversity")
	// ErrSTHNotMonotonic is returned when an STH tree size decreases.
	ErrSTHNotMonotonic = errors.New("ctverify: STH tree size is not monotonic")
	// ErrSplitView is returned when successive STHs cannot be shown consistent.
	ErrSplitView = errors.New("ctverify: split view detected")
)

// Policy configures client-side multi-log SCT acceptance.
type Policy struct {
	// MinDistinctOperators is the minimum number of distinct log operators that
	// must contribute a valid SCT.
	MinDistinctOperators int
	// AllowedClockSkew permits SCT timestamps up to now+skew.
	AllowedClockSkew time.Duration
	// Now supplies the current time; nil uses time.Now.
	Now func() time.Time
}

// Alert is a structured policy or monitoring finding.
type Alert struct {
	Code    AlertCode
	Message string
}

// SCTReport records the per-SCT outcome of a policy evaluation.
type SCTReport struct {
	SCT      *SignedCertificateTimestamp
	Operator string
	Accepted bool
	Alert    *Alert
}

// PolicyResult is the aggregate outcome of evaluating an SCT set.
type PolicyResult struct {
	Reports            []SCTReport
	AcceptedCount      int
	DistinctOperators  map[string]struct{}
	Alerts             []Alert
	DiversitySatisfied bool
}

// SCTEntry pairs an SCT with the exact MerkleTreeLeaf it was issued for.
type SCTEntry struct {
	sct  *SignedCertificateTimestamp
	leaf *MerkleTreeLeaf
}

// NewSCTEntry binds an SCT to its MerkleTreeLeaf.
func NewSCTEntry(sct *SignedCertificateTimestamp, leaf *MerkleTreeLeaf) SCTEntry {
	return SCTEntry{sct: sct, leaf: leaf}
}

// EvaluateSCTSet validates the SCTs embedded in a certificate. Each SCT must
// verify against the MerkleTreeLeaf (x509_entry or precert_entry) it was
// issued for. The function enforces: no future timestamps beyond the configured
// skew, no duplicate LogID, every SCT signed by a trusted log, and at least
// MinDistinctOperators distinct operators.
func (s *LogStore) EvaluateSCTSet(policy Policy, entries []SCTEntry) PolicyResult {
	now := time.Now
	if policy.Now != nil {
		now = policy.Now
	}
	result := PolicyResult{DistinctOperators: map[string]struct{}{}}
	seenLogs := map[[32]byte]bool{}

	for _, entry := range entries {
		report := SCTReport{SCT: entry.sct}

		info, ok := s.Lookup(entry.sct.LogID)
		if !ok {
			report.Alert = &Alert{Code: AlertUnknownLog, Message: "no trusted log matches LogID"}
			result.Reports = append(result.Reports, report)
			result.Alerts = append(result.Alerts, *report.Alert)
			continue
		}
		report.Operator = info.Operator

		ts := time.UnixMilli(int64(entry.sct.Timestamp))
		if ts.After(now().Add(policy.AllowedClockSkew)) {
			report.Alert = &Alert{Code: AlertFutureTimestamp, Message: "SCT timestamp exceeds current time plus skew"}
			result.Reports = append(result.Reports, report)
			result.Alerts = append(result.Alerts, *report.Alert)
			continue
		}

		if seenLogs[entry.sct.LogID] {
			report.Alert = &Alert{Code: AlertDuplicateLog, Message: "multiple SCTs share the same LogID"}
			result.Reports = append(result.Reports, report)
			result.Alerts = append(result.Alerts, *report.Alert)
			continue
		}

		if err := s.VerifySCT(entry.sct, entry.leaf); err != nil {
			report.Alert = &Alert{Code: AlertBadSCTSignature, Message: err.Error()}
			result.Reports = append(result.Reports, report)
			result.Alerts = append(result.Alerts, *report.Alert)
			continue
		}

		seenLogs[entry.sct.LogID] = true
		report.Accepted = true
		result.AcceptedCount++
		result.DistinctOperators[info.Operator] = struct{}{}
		result.Reports = append(result.Reports, report)
	}

	result.DiversitySatisfied = len(result.DistinctOperators) >= policy.MinDistinctOperators
	if !result.DiversitySatisfied {
		result.Alerts = append(result.Alerts, Alert{
			Code:    AlertInsufficientDiversity,
			Message: "not enough distinct log operators",
		})
	}
	return result
}

// STHObservation is one collected signed tree head plus, when the tree grew,
// the RFC 6962 consistency proof against the previously observed STH.
type STHObservation struct {
	STH              *SignedTreeHead
	ConsistencyProof [][]byte
	VerifySignature  bool
}

// Monitor tracks successive STHs of a single log and enforces monotonic growth
// plus append-only consistency, emitting SPLIT_VIEW_DETECTED on any conflict.
type Monitor struct {
	store   *LogStore
	log     LogInfo
	last    *SignedTreeHead
	alerts  []Alert
	onAlert func(Alert)
}

// NewMonitor creates a split-view monitor for one trusted log.
func NewMonitor(store *LogStore, logID [32]byte, onAlert func(Alert)) (*Monitor, error) {
	info, ok := store.Lookup(logID)
	if !ok {
		return nil, ErrUnknownLog
	}
	return &Monitor{store: store, log: info, onAlert: onAlert}, nil
}

func (m *Monitor) raise(code AlertCode, message string) error {
	alert := Alert{Code: code, Message: message}
	m.alerts = append(m.alerts, alert)
	if m.onAlert != nil {
		m.onAlert(alert)
	}
	if code == AlertSplitViewDetected {
		return ErrSplitView
	}
	return errors.New(message)
}

// Alerts returns every alert raised so far, in order.
func (m *Monitor) Alerts() []Alert { return m.alerts }

// Last returns the most recently accepted STH, or nil.
func (m *Monitor) Last() *SignedTreeHead { return m.last }

// Observe ingests one STH. On the first observation only size/root sanity and,
// if requested, the signature are checked. Later observations must be monotonic
// and, whenever the tree grew, carry a valid consistency proof binding the new
// root to the previous one; any failure raises SPLIT_VIEW_DETECTED.
func (m *Monitor) Observe(obs STHObservation) error {
	sth := obs.STH
	if sth == nil {
		return m.raise(AlertSplitViewDetected, "nil STH")
	}
	if obs.VerifySignature {
		if err := verifySignature(m.log.PublicKey, sth.TreeHeadSignature, sth.treeHashInput()); err != nil {
			return m.raise(AlertSplitViewDetected, "STH signature invalid: "+err.Error())
		}
	}
	if m.last == nil {
		m.last = sth
		return nil
	}

	if sth.TreeSize < m.last.TreeSize {
		return m.raise(AlertSplitViewDetected, "STH tree size decreased")
	}

	if sth.TreeSize == m.last.TreeSize {
		// Same size must advertise an identical root, else two views exist.
		if !bytes.Equal(sth.SHA256RootHash[:], m.last.SHA256RootHash[:]) {
			return m.raise(AlertSplitViewDetected, "equal-size STHs advertise different roots")
		}
		if len(obs.ConsistencyProof) != 0 {
			return m.raise(AlertSplitViewDetected, "unexpected proof for equal-size STH")
		}
		m.last = sth
		return nil
	}

	err := VerifyConsistencyProof(
		m.last.TreeSize, sth.TreeSize,
		m.last.SHA256RootHash[:], sth.SHA256RootHash[:],
		obs.ConsistencyProof,
	)
	if err != nil {
		return m.raise(AlertSplitViewDetected, "consistency proof failed: "+err.Error())
	}
	m.last = sth
	return nil
}
