package peering

import (
	"fmt"
	"sort"
	"strings"
)

// State is the outcome of one peering round.
type State uint8

const (
	// StateUnknown is the zero value and never appears in a result.
	StateUnknown State = iota
	// StateActive means peering produced an authoritative log and a repair
	// plan for every reachable replica; the PG may start serving.
	StateActive
	// StateIncomplete means peering cannot prove that no acknowledged write
	// was lost, so the PG must not be activated.
	StateIncomplete
)

func (s State) String() string {
	switch s {
	case StateActive:
		return "active"
	case StateIncomplete:
		return "incomplete"
	}
	return "unknown"
}

func (s State) MarshalText() ([]byte, error) { return []byte(s.String()), nil }

func (s *State) UnmarshalText(text []byte) error {
	switch strings.ToLower(string(text)) {
	case "active":
		*s = StateActive
	case "incomplete":
		*s = StateIncomplete
	case "unknown", "":
		*s = StateUnknown
	default:
		return fmt.Errorf("peering: unknown state %q", string(text))
	}
	return nil
}

// Result is the decision for one peering round.
type Result struct {
	Epoch Epoch `json:"epoch"`
	State State `json:"state"`
	// Reasons explains an StateIncomplete decision.
	Reasons []string `json:"reasons,omitempty"`
	// Authority is set whenever peering could agree on a source of truth,
	// even if some other check failed afterwards.
	Authority *Authority `json:"authority,omitempty"`
	// Rejected lists acting OSDs that were reachable but could not serve as
	// the authority.
	Rejected []RejectedCandidate `json:"rejected,omitempty"`
	// Replicas holds one plan per acting OSD other than the authority.
	Replicas []ReplicaPlan `json:"replicas,omitempty"`
	// Unreachable lists acting OSDs that reported no pg_info.
	Unreachable []OSDID `json:"unreachable,omitempty"`
	// Committed is the set of provably committed versions, for auditing.
	Committed []CommittedVersion `json:"committed,omitempty"`
}

// Active reports whether the PG may be activated.
func (r Result) Active() bool { return r.State == StateActive }

// NeedsBackfill reports whether any replica requires a full backfill.
func (r Result) NeedsBackfill() bool {
	for _, p := range r.Replicas {
		if p.Mode == ModeBackfill {
			return true
		}
	}
	return false
}

// Run executes one peering round.
//
// It is a pure function: the same Input always yields the same Result. Nothing
// is mutated, and no I/O is performed, so it can be used as the decision core
// of a cluster coordination loop and replayed in tests or simulations.
func Run(in Input) (Result, error) {
	if err := in.Validate(); err != nil {
		return Result{}, err
	}

	ha := analyzeHistory(in)
	ci := buildCommitIndex(in)
	r := newRun(in, ci, ha)

	res := Result{
		Epoch:     in.Epoch,
		Committed: ci.Committed(),
	}
	res.Unreachable = r.unreachableActing()

	var reasons []string
	reasons = append(reasons, ha.reasons...)
	if len(in.Acting) < in.MinSize {
		reasons = append(reasons, fmt.Sprintf(
			"acting set has %d osds, fewer than min_size %d, so the PG cannot serve", len(in.Acting), in.MinSize))
	}
	if len(reasons) > 0 {
		res.State = StateIncomplete
		res.Reasons = reasons
		return res, nil
	}

	auth, rejected := r.selectAuthority()
	res.Rejected = rejected
	if auth == nil {
		res.State = StateIncomplete
		res.Reasons = []string{"no reachable acting osd has a log that can serve as the authoritative log"}
		for _, rj := range rejected {
			res.Reasons = append(res.Reasons, fmt.Sprintf("%s: %s", rj.OSD, rj.Reason))
		}
		return res, nil
	}

	res.State = StateActive
	res.Authority = &Authority{
		OSD:           auth.osd,
		Info:          auth.info,
		LastCommitted: ci.max,
		Rejected:      rejected,
		Reason:        authorityReason(auth, ci, ha),
	}
	for _, osd := range in.Acting {
		if osd == auth.osd {
			continue
		}
		rep, ok := r.byO[osd]
		if !ok {
			continue
		}
		res.Replicas = append(res.Replicas, planReplica(auth, rep))
	}
	return res, nil
}

func authorityReason(auth *candidate, ci commitIndex, ha historyAnalysis) string {
	var b strings.Builder
	fmt.Fprintf(&b, "highest last_update (%s) among logs that cover every committed version", auth.info.LastUpdate)
	if !ci.max.IsZero() {
		fmt.Fprintf(&b, "; last committed %s", ci.max)
	} else {
		b.WriteString("; no version is provably committed")
	}
	if ha.hasFloor && !ha.floor.IsZero() {
		fmt.Fprintf(&b, "; log_tail %s reaches the %s floor", auth.info.LogTail, ha.floor)
	}
	return b.String()
}

func (r *run) unreachableActing() []OSDID {
	out := make([]OSDID, 0, len(r.in.Acting))
	for _, osd := range r.in.Acting {
		if _, ok := r.in.Infos[osd]; !ok {
			out = append(out, osd)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Report renders the decision as text for logs and test failures.
func (r Result) Report() string {
	var b strings.Builder
	fmt.Fprintf(&b, "peering epoch %d: %s\n", r.Epoch, r.State)
	for _, reason := range r.Reasons {
		fmt.Fprintf(&b, "  reason: %s\n", reason)
	}
	if r.Authority != nil {
		a := r.Authority
		fmt.Fprintf(&b, "  authority: %s last_update=%s last_complete=%s log_tail=%s last_epoch_started=%d\n",
			a.OSD, a.Info.LastUpdate, a.Info.LastComplete, a.Info.LogTail, a.Info.LastEpochStarted)
		for _, rj := range a.Rejected {
			fmt.Fprintf(&b, "    rejected %s: %s\n", rj.OSD, rj.Reason)
		}
	}
	for _, p := range r.Replicas {
		fmt.Fprintf(&b, "  replica %s: %s (%s)\n", p.OSD, p.Mode, p.Reason)
		if p.DivergencePoint != nil {
			fmt.Fprintf(&b, "    divergence point: %s\n", *p.DivergencePoint)
		}
		for _, d := range p.Divergent {
			fmt.Fprintf(&b, "    divergent: %s\n", d.Entry)
		}
		for _, rb := range p.Rollbacks {
			restore := "remove"
			if rb.RestoreTo != nil {
				restore = rb.RestoreTo.String()
			}
			fmt.Fprintf(&b, "    rollback %q from %s to %s (repull=%t)\n",
				rb.Object, rb.FromVersion, restore, rb.Repull)
		}
		for _, m := range p.Missing {
			fmt.Fprintf(&b, "    missing %q %s\n", m.Object, m.Version)
		}
		for _, w := range p.Warnings {
			fmt.Fprintf(&b, "    warning: %s\n", w)
		}
	}
	if len(r.Unreachable) > 0 {
		names := make([]string, len(r.Unreachable))
		for i, o := range r.Unreachable {
			names[i] = o.String()
		}
		fmt.Fprintf(&b, "  unreachable: %s\n", strings.Join(names, ", "))
	}
	return b.String()
}
