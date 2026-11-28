package zero3

import (
	"fmt"
	"sort"
	"sync"
)

type reduceKey struct {
	cycle  int
	bucket int
}

// DPGradientGroup coordinates the reduce-scatter of a set of per-rank gradient
// managers.  Identity is keyed by (accumulation cycle, bucket ID), which makes
// overlapping asynchronous reductions idempotent even when ranks submit in a
// different wall-clock order.
type DPGradientGroup struct {
	mu sync.Mutex

	cfg      Config
	dp       int
	specs    []ParamSpec
	managers []*GradManager
	engines  []*Engine

	done map[reduceKey]bool
}

// NewDPGradientGroup constructs one gradient manager per data-parallel rank.
func NewDPGradientGroup(cfg Config, specs []ParamSpec) (*DPGradientGroup, error) {
	cfg = cfg.Normalized()
	if cfg.DataParallelSize <= 0 {
		return nil, fmt.Errorf("%w: data-parallel size must be positive", ErrInvalidConfig)
	}
	g := &DPGradientGroup{
		cfg:      cfg,
		dp:       cfg.DataParallelSize,
		specs:    append([]ParamSpec(nil), specs...),
		managers: make([]*GradManager, cfg.DataParallelSize),
		done:     make(map[reduceKey]bool),
	}
	for rank := 0; rank < cfg.DataParallelSize; rank++ {
		m, err := NewGradManagerForRank(cfg, rank, specs, g)
		if err != nil {
			return nil, err
		}
		g.managers[rank] = m
	}
	return g, nil
}

// NewDPGroup is an alias for NewDPGradientGroup.
func NewDPGroup(cfg Config, specs []ParamSpec) (*DPGradientGroup, error) {
	return NewDPGradientGroup(cfg, specs)
}

// DataParallelSize returns the number of ranks.
func (g *DPGradientGroup) DataParallelSize() int { return g.dp }

// Config returns the normalized group configuration.
func (g *DPGradientGroup) Config() Config { return g.cfg }

// Manager returns the manager for rank.
func (g *DPGradientGroup) Manager(rank int) (*GradManager, bool) {
	if rank < 0 || rank >= len(g.managers) {
		return nil, false
	}
	return g.managers[rank], true
}

// Managers returns all managers in rank order.
func (g *DPGradientGroup) Managers() []*GradManager {
	return append([]*GradManager(nil), g.managers...)
}

// AttachEngines links one lifecycle engine per rank to the gradient group.
// This makes Verify able to assert that every full parameter was partitioned
// by the end of the step.
func (g *DPGradientGroup) AttachEngines(engines []*Engine) error {
	if len(engines) != len(g.managers) {
		return fmt.Errorf("%w: got %d engines, want %d", ErrInvalidConfig, len(engines), len(g.managers))
	}
	for rank, e := range engines {
		if e == nil {
			return fmt.Errorf("%w: nil engine for rank %d", ErrInvalidConfig, rank)
		}
		if e.dp != g.dp {
			return fmt.Errorf("%w: engine rank %d DP=%d, group DP=%d", ErrInvalidConfig, rank, e.dp, g.dp)
		}
		e.mu.Lock()
		e.grads = g.managers[rank]
		e.mu.Unlock()
	}
	g.mu.Lock()
	g.engines = append([]*Engine(nil), engines...)
	g.mu.Unlock()
	return nil
}

// Engine returns the lifecycle engine for rank, if attached.
func (g *DPGradientGroup) Engine(rank int) (*Engine, bool) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if rank < 0 || rank >= len(g.engines) {
		return nil, false
	}
	return g.engines[rank], true
}

// Engines returns all attached engines in rank order.
func (g *DPGradientGroup) Engines() []*Engine {
	g.mu.Lock()
	defer g.mu.Unlock()
	return append([]*Engine(nil), g.engines...)
}

// AllNotAvailable reports whether every attached engine finished with all
// parameters partitioned.
func (g *DPGradientGroup) AllNotAvailable() bool {
	g.mu.Lock()
	engines := append([]*Engine(nil), g.engines...)
	g.mu.Unlock()
	for _, e := range engines {
		if !e.AllNotAvailable() {
			return false
		}
	}
	return true
}

// ReleaseAllEngines partitions every parameter on every attached engine.
func (g *DPGradientGroup) ReleaseAllEngines() {
	for _, e := range g.Engines() {
		e.ReleaseAll()
	}
}

// Specs returns the registered parameter specs.
func (g *DPGradientGroup) Specs() []ParamSpec {
	return append([]ParamSpec(nil), g.specs...)
}

// RegisterParameter registers a parameter on every rank.
func (g *DPGradientGroup) RegisterParameter(name string, numel int) error {
	for _, m := range g.managers {
		if err := m.RegisterParameter(name, numel); err != nil {
			return err
		}
	}
	g.specs = append(g.specs, ParamSpec{Name: name, Numel: numel})
	return nil
}

// AddGradient submits a local gradient for one rank.
func (g *DPGradientGroup) AddGradient(rank int, name string, grad []float64) error {
	if rank < 0 || rank >= len(g.managers) {
		return fmt.Errorf("%w: rank %d", ErrInvalidConfig, rank)
	}
	return g.managers[rank].AddGradient(name, grad)
}

// AddRankGradients submits every gradient for one rank.
func (g *DPGradientGroup) AddRankGradients(rank int, grads Gradients) error {
	if rank < 0 || rank >= len(g.managers) {
		return fmt.Errorf("%w: rank %d", ErrInvalidConfig, rank)
	}
	return g.managers[rank].AddGradients(grads)
}

// AddAll submits the same full gradient map on every rank.  This is useful for
// tied-weight tests and for gradients that are replicated by construction.
func (g *DPGradientGroup) AddAll(grads Gradients) error {
	for rank := range g.managers {
		if err := g.managers[rank].AddGradients(grads); err != nil {
			return err
		}
	}
	return nil
}

// Advance moves every rank through one micro-step boundary.  All ranks have
// supplied their gradients before any cross-rank reduction starts, which makes
// the in-process orchestration deterministic while retaining overlap behavior
// at the micro-step boundary.
func (g *DPGradientGroup) Advance() (MicroStepResult, error) {
	var result MicroStepResult
	for rank, m := range g.managers {
		r, err := m.advanceLocal()
		if err != nil {
			return result, fmt.Errorf("zero3: rank %d advance: %w", rank, err)
		}
		if rank == 0 {
			result = r
		} else if r.Final != result.Final {
			return result, fmt.Errorf("%w: rank %d final=%v, rank 0 final=%v",
				ErrIncompleteReduction, rank, r.Final, result.Final)
		}
	}

	if result.Final {
		var submissions []struct {
			m *GradManager
			b *ReduceBucket
		}
		for _, m := range g.managers {
			buckets, _ := m.sealAndCollect()
			for _, b := range buckets {
				submissions = append(submissions, struct {
					m *GradManager
					b *ReduceBucket
				}{m: m, b: b})
			}
		}
		for _, s := range submissions {
			s.m.submit(s.b, false)
		}
		g.Wait()
		for rank, m := range g.managers {
			if err := m.snapshotAndReset(); err != nil {
				return result, fmt.Errorf("zero3: rank %d finalize: %w", rank, err)
			}
		}
		return result, nil
	}

	if g.cfg.OverlapComm {
		for _, m := range g.managers {
			for _, b := range m.overlapBuckets() {
				m.submit(b, g.cfg.AsyncReduce)
			}
		}
	}
	return result, nil
}

// EndMicroStep is the error-only form of Advance.
func (g *DPGradientGroup) EndMicroStep() error {
	_, err := g.Advance()
	return err
}

// Flush forces every rank to finish the current accumulation cycle.
func (g *DPGradientGroup) Flush() error {
	type pending struct {
		m       *GradManager
		hasWork bool
		bucket  []*ReduceBucket
	}
	work := make([]pending, len(g.managers))
	anyWork := false
	for rank, m := range g.managers {
		buckets, hasWork := m.sealAndCollect()
		work[rank] = pending{m: m, hasWork: hasWork, bucket: buckets}
		anyWork = anyWork || hasWork
	}
	if !anyWork {
		return nil
	}
	for rank, m := range g.managers {
		if !work[rank].hasWork {
			continue
		}
		for _, b := range work[rank].bucket {
			m.submit(b, false)
		}
	}
	g.Wait()
	for rank, m := range g.managers {
		if err := m.snapshotAndReset(); err != nil {
			return fmt.Errorf("zero3: rank %d flush: %w", rank, err)
		}
	}
	return nil
}

// FlushGradients is an alias for Flush.
func (g *DPGradientGroup) FlushGradients() error { return g.Flush() }

// Wait waits for all outstanding asynchronous reductions on all ranks.
func (g *DPGradientGroup) Wait() {
	for _, m := range g.managers {
		m.Wait()
	}
}

// Reset rolls every manager back to an empty accumulation cycle.
func (g *DPGradientGroup) Reset() {
	for _, m := range g.managers {
		m.Reset()
	}
	for _, e := range g.Engines() {
		e.AbortStep()
	}
	g.mu.Lock()
	g.done = make(map[reduceKey]bool)
	g.mu.Unlock()
}

// Rollback is an alias for Reset.
func (g *DPGradientGroup) Rollback() { g.Reset() }

func (g *DPGradientGroup) reduceScatter(origin *GradManager, b *ReduceBucket) error {
	if origin == nil || b == nil {
		return nil
	}
	key := reduceKey{cycle: b.Cycle, bucket: b.ID}

	g.mu.Lock()
	defer g.mu.Unlock()
	if g.done[key] {
		return nil
	}

	type input struct {
		rank int
		data map[string][]float64
	}
	inputs := make([]input, len(g.managers))
	for rank, m := range g.managers {
		m.mu.Lock()
		data := make(map[string][]float64, len(b.Entries))
		localBucket := m.bucketByKeyLocked(b.Cycle, b.ID)
		for _, entry := range b.Entries {
			var grad []float64
			if localBucket != nil {
				grad = localBucket.local[entry.Name]
			}
			if grad == nil {
				grad = make([]float64, m.params[entry.Name].numel)
			}
			data[entry.Name] = append([]float64(nil), grad...)
			if localBucket != nil {
				delete(localBucket.local, entry.Name)
			}
			if gp := m.params[entry.Name]; gp != nil && gp.queued != nil &&
				gp.queued.Cycle == b.Cycle && gp.queued.ID == b.ID {
				gp.queued = nil
			}
		}
		// Consume the bucket atomically with the snapshot.  Any subsequent
		// micro-step contribution starts a new bucket instead of mutating the
		// data being reduced.
		if localBucket != nil {
			localBucket.Reduced = true
			localBucket.State = BucketReady
		}
		m.mu.Unlock()
		inputs[rank] = input{rank: rank, data: data}
	}

	for _, entry := range b.Entries {
		p := origin.params[entry.Name]
		if p == nil {
			return fmt.Errorf("%w: %q", ErrUnknownParameter, entry.Name)
		}
		for dest := 0; dest < g.dp; dest++ {
			shard := p.shards[dest]
			sum := make([]float64, shard.Numel)
			for _, in := range inputs {
				src := in.data[entry.Name]
				for i := 0; i < shard.Numel; i++ {
					sum[i] += src[shard.Start+i]
				}
			}
			destMgr := g.managers[dest]
			destMgr.mu.Lock()
			destMgr.reduced[entry.Name] = addSlice(destMgr.reduced[entry.Name], sum, shard.Numel)
			destMgr.mu.Unlock()
		}
	}

	g.done[key] = true
	return nil
}

// submitIfReady starts a bucket reduction as soon as every rank has the same
// (cycle, bucket ID) membership.  This lets a full bucket overlap the tail of
// the backward pass while keeping sequential in-process driving deterministic.
func (g *DPGradientGroup) submitIfReady(origin *GradManager, b *ReduceBucket, async bool) {
	if origin == nil || b == nil {
		return
	}
	g.mu.Lock()
	if g.done[reduceKey{cycle: b.Cycle, bucket: b.ID}] {
		g.mu.Unlock()
		return
	}
	for _, m := range g.managers {
		m.mu.Lock()
		ready := m.bucketByKeyLocked(b.Cycle, b.ID) != nil
		m.mu.Unlock()
		if !ready {
			g.mu.Unlock()
			return
		}
	}
	g.mu.Unlock()
	origin.submit(b, async)
}

// RunStep submits one micro-step for all ranks and advances the accumulation
// state.  grads is indexed by rank.
func (g *DPGradientGroup) RunStep(grads []Gradients) (MicroStepResult, error) {
	if len(grads) != len(g.managers) {
		return MicroStepResult{}, fmt.Errorf("%w: got %d rank gradient maps, want %d",
			ErrInvalidConfig, len(grads), len(g.managers))
	}
	for rank, byRank := range grads {
		if err := g.AddRankGradients(rank, byRank); err != nil {
			return MicroStepResult{}, err
		}
	}
	return g.Advance()
}

// RunAccumulation runs len(steps) micro-steps.  Each element contains one
// gradient map per rank.
func (g *DPGradientGroup) RunAccumulation(steps [][]Gradients) (MicroStepResult, error) {
	var last MicroStepResult
	for i, grads := range steps {
		result, err := g.RunStep(grads)
		if err != nil {
			return last, fmt.Errorf("zero3: micro-step %d: %w", i, err)
		}
		last = result
	}
	if !last.Final {
		if err := g.Flush(); err != nil {
			return last, err
		}
		last.Final = true
	}
	return last, nil
}

// Verify checks exact numerical conservation for the last completed step.
func (g *DPGradientGroup) Verify() (*VerificationReport, error) {
	report := &VerificationReport{
		DP:              g.dp,
		AllNotAvailable: true,
		ShardsMatch:     true,
		PerParameter:    make(map[string]bool),
	}

	g.mu.Lock()
	engines := append([]*Engine(nil), g.engines...)
	g.mu.Unlock()
	for _, e := range engines {
		if !e.AllNotAvailable() {
			report.AllNotAvailable = false
			report.Errors = append(report.Errors,
				fmt.Sprintf("rank %d still has a live full parameter", e.Rank()))
		}
	}

	g.mu.Lock()
	defer g.mu.Unlock()

	snapshots := make([]Gradients, len(g.managers))
	fullSnapshots := make([]Gradients, len(g.managers))
	for rank, m := range g.managers {
		m.mu.Lock()
		if !m.lastValid {
			m.mu.Unlock()
			return report, fmt.Errorf("%w: rank %d has no completed step", ErrIncompleteReduction, rank)
		}
		snapshots[rank] = cloneGradientMap(m.lastReduced)
		fullSnapshots[rank] = cloneGradientMap(m.lastFull)
		report.MicroSteps = m.lastMicroSteps
		m.mu.Unlock()
	}

	names := make([]string, 0, len(g.specs))
	specBy := make(map[string]int, len(g.specs))
	for _, spec := range g.specs {
		names = append(names, spec.Name)
		specBy[spec.Name] = spec.Numel
	}
	for _, m := range g.managers {
		m.mu.Lock()
		for _, name := range m.order {
			if _, ok := specBy[name]; !ok {
				specBy[name] = m.params[name].numel
				names = append(names, name)
			}
		}
		m.mu.Unlock()
	}
	sort.Strings(names)

	for _, name := range names {
		numel := specBy[name]
		want := make([]float64, numel)
		for _, full := range fullSnapshots {
			grad := full[name]
			if grad == nil {
				continue
			}
			if len(grad) != numel {
				report.ShardsMatch = false
				report.PerParameter[name] = false
				report.Errors = append(report.Errors,
					fmt.Sprintf("%s: baseline length %d, want %d", name, len(grad), numel))
				continue
			}
			for i := 0; i < numel; i++ {
				want[i] += grad[i]
			}
		}

		got := make([]float64, numel)
		shards := Partition(numel, g.dp)
		valid := true
		for rank, shard := range shards {
			local := snapshots[rank][name]
			if len(local) != shard.Numel {
				// A parameter with no gradients is represented by zeros.
				if len(local) == 0 {
					local = make([]float64, shard.Numel)
				} else {
					valid = false
					report.Errors = append(report.Errors,
						fmt.Sprintf("%s: rank %d shard length %d, want %d", name, rank, len(local), shard.Numel))
					continue
				}
			}
			copy(got[shard.Start:shard.End], local)
		}
		if !valid || !equalFloatSlices(want, got) {
			report.ShardsMatch = false
			report.PerParameter[name] = false
			report.Errors = append(report.Errors, fmt.Sprintf("%s: reduced shards differ from full baseline (want=%v got=%v)",
				name, want, got))
		} else {
			report.PerParameter[name] = true
		}
		if d := maxAbsDiff(want, got); d > report.MaxAbsDiff {
			report.MaxAbsDiff = d
		}
	}

	if len(report.Errors) > 0 {
		report.ShardsMatch = false
	}
	if !report.ShardsMatch || !report.AllNotAvailable {
		return report, fmt.Errorf("%w: %s", ErrVerification, report.Errors[0])
	}
	return report, nil
}

// VerifyAgainst checks the last completed step against an independently
// computed full unsharded baseline (the sum of all rank gradients).
func (g *DPGradientGroup) VerifyAgainst(full Gradients) (*VerificationReport, error) {
	report, err := g.Verify()
	if err != nil {
		return report, err
	}
	for name, want := range full {
		m, ok := g.Manager(0)
		if !ok {
			return report, fmt.Errorf("%w: no managers", ErrInvalidConfig)
		}
		p, ok := m.params[name]
		if !ok {
			return report, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
		}
		got := make([]float64, p.numel)
		shards := Partition(p.numel, g.dp)
		for rank, shard := range shards {
			rm, _ := g.Manager(rank)
			rm.mu.Lock()
			local := rm.lastReduced[name]
			rm.mu.Unlock()
			if len(local) != shard.Numel {
				report.ShardsMatch = false
				report.Errors = append(report.Errors, fmt.Sprintf("%s: rank %d shard length mismatch", name, rank))
				continue
			}
			copy(got[shard.Start:shard.End], local)
		}
		if !equalFloatSlices(want, got) {
			report.ShardsMatch = false
			report.PerParameter[name] = false
			report.Errors = append(report.Errors, fmt.Sprintf("%s: differs from supplied baseline", name))
		}
		report.MaxAbsDiff = mathMax(report.MaxAbsDiff, maxAbsDiff(want, got))
	}
	if !report.ShardsMatch {
		return report, fmt.Errorf("%w: %s", ErrVerification, report.Errors[0])
	}
	return report, nil
}

func mathMax(a, b float64) float64 {
	if a > b {
		return a
	}
	return b
}

// Baseline reconstructs the full unsharded gradient by summing every rank's
// last completed local gradient snapshot.
func (g *DPGradientGroup) Baseline() Gradients {
	g.mu.Lock()
	defer g.mu.Unlock()
	out := make(Gradients, len(g.specs))
	for _, spec := range g.specs {
		full := make([]float64, spec.Numel)
		for _, m := range g.managers {
			m.mu.Lock()
			grad := m.lastFull[spec.Name]
			m.mu.Unlock()
			for i := 0; i < len(full) && i < len(grad); i++ {
				full[i] += grad[i]
			}
		}
		out[spec.Name] = full
	}
	return out
}

// Reduced reconstructs the full unsharded gradient by concatenating the owner
// shards produced by the last completed ReduceScatter.
func (g *DPGradientGroup) Reduced() Gradients {
	g.mu.Lock()
	defer g.mu.Unlock()
	out := make(Gradients, len(g.specs))
	for _, spec := range g.specs {
		full := make([]float64, spec.Numel)
		shards := Partition(spec.Numel, g.dp)
		for rank, shard := range shards {
			m := g.managers[rank]
			m.mu.Lock()
			local := m.lastReduced[spec.Name]
			m.mu.Unlock()
			copy(full[shard.Start:shard.End], local)
		}
		out[spec.Name] = full
	}
	return out
}
