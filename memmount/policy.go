package memmount

// Policy is the tightened protection policy applied at recovery time.
// MaxMask is the upper bound of bits a recoverable credential may carry;
// any bit outside it is a privilege-reflow violation.
type Policy struct {
	// MaxMask bounds the effective read/write/execute bits.
	MaxMask Mask
	// AllowedObjects, when non-nil, restricts recovery to the listed object
	// IDs (a denylist-free allowlist suitable for tightened policies).
	AllowedObjects map[ObjectID]bool
	// ForbidRanges lists sub-ranges that may no longer be served. A binding
	// overlapping any entry is a policy violation.
	ForbidRanges map[ObjectID][]Range
}

// Allows reports whether binding (object, r, mask) satisfies the tightened
// policy without any relaxation or out-of-policy range.
func (p Policy) Allows(obj ObjectID, r Range, mask Mask) bool {
	if !mask.SubsetOf(p.MaxMask) {
		return false
	}
	if p.AllowedObjects != nil && !p.AllowedObjects[obj] {
		return false
	}
	for _, banned := range p.ForbidRanges[obj] {
		if banned.Overlaps(r) {
			return false
		}
	}
	return true
}

// RecoveryResult is the verdict for one target handle.
type RecoveryResult struct {
	Verdict     Verdict
	Path        string
	Resolved    string
	Object      ObjectID
	Range       Range
	Mask        Mask
	Propagation Propagation
	// Histories is the number of checkpoint-compatible worlds the reference
	// enumeration considered (zero when only the abstract engine ran).
	Histories int
	// Reason carries the first non-recoverable cause for diagnostics.
	Reason error
}

// Query identifies one recovery target.
type Query struct {
	Path    string
	Options ResolveOptions
}

// Engine drives reconstruction and recovery decisions.
type Engine struct {
	// MaxGapOps bounds operations per missing window for both engines.
	MaxGapOps int
	// BranchCap bounds enumerated worlds; zero means unlimited.
	BranchCap int
}

// DefaultEngine returns the standard tuning (two primitive operations per
// window, bounded enumeration only when requested).
func DefaultEngine() *Engine { return &Engine{MaxGapOps: defaultMaxGapOps} }

// Analyze runs the sound three-valued abstract engine. It never mistakes an
// in-gap alias re-pointing for safe inheritance: any cell the gap can reach
// but the signed exit boundary does not re-pin is variant for every query
// that resolves through it.
func (e *Engine) Analyze(initial *World, log Log, q Query, policy Policy) RecoveryResult {
	w := initial.Clone()
	abs := NewAbstractState(initial)
	gapCap := e.MaxGapOps
	if gapCap <= 0 {
		gapCap = defaultMaxGapOps
	}
	for _, step := range log.Steps {
		if step.Op != nil {
			if err := abs.ApplyConcrete(w, *step.Op); err != nil {
				return RecoveryResult{Verdict: VerdictUnknown, Path: q.Path, Reason: err}
			}
			continue
		}
		effective := gapCap
		if step.Gap.MaxOps > 0 {
			effective = step.Gap.MaxOps
		}
		uni := BuildUniverse(w, Log{Steps: []Step{step}})
		abs.ApplyGap(*step.Gap, uni, effective)
	}
	rp, node, err := abs.Resolve(q.Path, q.Options)
	return decide(rp, node, err, q.Path, policy, 0)
}

// AnalyzeReference enumerates every checkpoint-compatible history (the
// "short log full enumeration" reference) and intersects their resolved
// bindings. A single divergent or unresolvable history forces Unknown; a
// uniform binding that violates policy is Denied.
func (e *Engine) AnalyzeReference(initial *World, log Log, uni Universe, q Query, policy Policy) RecoveryResult {
	gapCap := e.MaxGapOps
	if gapCap <= 0 {
		gapCap = defaultMaxGapOps
	}
	gapped := tuneGaps(log, gapCap)
	histories, err := Reconstruct(initial, gapped, uni, e.BranchCap)
	if err != nil && err != ErrEnumerationCap {
		return RecoveryResult{Verdict: VerdictUnknown, Path: q.Path, Reason: err}
	}
	if len(histories) == 0 {
		return RecoveryResult{Verdict: VerdictUnknown, Path: q.Path, Reason: ErrNotFound}
	}
	var (
		uniform    = true
		resolved   string
		node       Node
		allResolve = true
		firstErr   error
	)
	for i, h := range histories {
		rp, rn, err := h.World.Resolve(q.Path, q.Options)
		if err != nil {
			allResolve = false
			if firstErr == nil {
				firstErr = err
			}
			uniform = false
			break
		}
		if i == 0 {
			resolved, node = rp, rn
			continue
		}
		if rp != resolved || rn != node {
			uniform = false
			break
		}
	}
	if !uniform || !allResolve {
		return RecoveryResult{
			Verdict:   VerdictUnknown,
			Path:      q.Path,
			Histories: len(histories),
			Reason:    firstErr,
		}
	}
	res := decideBindings(q.Path, resolved, node, policy, len(histories))
	if err == ErrEnumerationCap {
		res.Reason = ErrEnumerationCap
	}
	return res
}

func tuneGaps(log Log, maxGapOps int) Log {
	out := Log{Steps: make([]Step, len(log.Steps))}
	for i, s := range log.Steps {
		out.Steps[i] = s
		if s.Gap != nil && s.Gap.MaxOps == 0 {
			g := *s.Gap
			g.MaxOps = maxGapOps
			out.Steps[i].Gap = &g
		}
	}
	return out
}

func decide(rp string, n Node, err error, queryPath string, policy Policy, histories int) RecoveryResult {
	if err != nil {
		return RecoveryResult{
			Verdict:   VerdictUnknown,
			Path:      queryPath,
			Histories: histories,
			Reason:    err,
		}
	}
	return decideBindings(queryPath, rp, n, policy, histories)
}

func decideBindings(queryPath, resolved string, n Node, policy Policy, histories int) RecoveryResult {
	res := RecoveryResult{
		Path:        queryPath,
		Resolved:    resolved,
		Object:      n.Object,
		Range:       n.Range,
		Mask:        n.Mask,
		Propagation: n.Propagation,
		Histories:   histories,
	}
	if policy.Allows(n.Object, n.Range, n.Mask) {
		res.Verdict = VerdictRecoverable
		return res
	}
	res.Verdict = VerdictDenied
	res.Reason = ErrPolicy
	return res
}
