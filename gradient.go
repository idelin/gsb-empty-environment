package zero3

import (
	"fmt"
	"math"
	"sort"
	"sync"
)

// Gradients is a full, unsharded local gradient keyed by parameter name.
type Gradients map[string][]float64

// BucketState is the lifecycle of one contiguous reduce bucket.
type BucketState uint8

const (
	BucketOpen BucketState = iota
	BucketSealed
	BucketReducing
	BucketReady
)

func (s BucketState) String() string {
	switch s {
	case BucketOpen:
		return "OPEN"
	case BucketSealed:
		return "SEALED"
	case BucketReducing:
		return "REDUCING"
	case BucketReady:
		return "READY"
	default:
		return fmt.Sprintf("BucketState(%d)", uint8(s))
	}
}

// BucketEntry is one contiguous parameter range in a reduce bucket.
type BucketEntry struct {
	Name   string
	Offset int
	Numel  int
}

// ReduceBucket is a contiguous group of parameter gradients that are reduced
// together.  Params mirrors Entries for easy inspection.
type ReduceBucket struct {
	ID      int
	Cycle   int
	Entries []BucketEntry
	Params  []string

	Numel    int
	Capacity int
	State    BucketState
	Data     []float64

	Oversized bool
	Async     bool
	Reduced   bool
	Reducing  bool
	MicroStep int

	local map[string][]float64
}

// Names returns the bucket's parameter names in contiguous order.
func (b *ReduceBucket) Names() []string {
	return append([]string(nil), b.Params...)
}

// Full reports whether the bucket reached its configured capacity.
func (b *ReduceBucket) Full() bool {
	return b.Numel >= b.Capacity
}

type gradParam struct {
	name   string
	numel  int
	shards []Shard
	queued *ReduceBucket
}

// GradManager owns local gradient accumulation, contiguous reduce buckets,
// and the local owner shards produced by ReduceScatter.
type GradManager struct {
	mu sync.Mutex

	cfg  Config
	rank int
	dp   int

	params map[string]*gradParam
	order  []string

	capacity  int
	overlap   bool
	async     bool
	accumStep int

	microInCycle int
	cycle        int
	nextBucketID int

	open    *ReduceBucket
	buckets []*ReduceBucket

	local    map[string][]float64
	stepFull map[string][]float64
	reduced  map[string][]float64

	lastFull       map[string][]float64
	lastReduced    map[string][]float64
	lastMicroSteps int
	lastCycle      int
	lastValid      bool

	pending    int
	cond       *sync.Cond
	lastRedErr error

	group *DPGradientGroup
}

// MicroStepResult describes the state after a micro-step boundary.
type MicroStepResult struct {
	Cycle             int
	MicroSteps        int
	Final             bool
	PendingReductions int
}

// NewGradManager constructs a local gradient manager.  With DP > 1 and no
// group attached, ReduceScatter only partitions local gradients; use
// NewDPGradientGroup for genuine cross-rank reduction.
func NewGradManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	cfg = cfg.Normalized()
	return NewGradManagerForRank(cfg, cfg.Rank, specs, nil)
}

// NewGradientManager is an alias for NewGradManager.
func NewGradientManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return NewGradManager(cfg, specs)
}

// NewReduceBucketManager is an alias for NewGradManager.
func NewReduceBucketManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return NewGradManager(cfg, specs)
}

// NewBucketManager is an alias for NewGradManager.
func NewBucketManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return NewGradManager(cfg, specs)
}

// NewGradManagerForRank constructs a manager for one explicit rank.
func NewGradManagerForRank(cfg Config, rank int, specs []ParamSpec, group *DPGradientGroup) (*GradManager, error) {
	cfg = cfg.Normalized()
	if rank < 0 || rank >= cfg.DataParallelSize {
		return nil, fmt.Errorf("%w: rank %d is outside DP size %d", ErrInvalidConfig, rank, cfg.DataParallelSize)
	}
	m := &GradManager{
		cfg:       cfg,
		rank:      rank,
		dp:        cfg.DataParallelSize,
		params:    make(map[string]*gradParam),
		capacity:  cfg.bucketCapacity(),
		overlap:   cfg.OverlapComm,
		async:     cfg.AsyncReduce,
		accumStep: cfg.GradAccumSteps,
		local:     make(map[string][]float64),
		stepFull:  make(map[string][]float64),
		reduced:   make(map[string][]float64),
		group:     group,
	}
	m.cond = sync.NewCond(&m.mu)
	for _, spec := range specs {
		if err := m.RegisterParameter(spec.Name, spec.Numel); err != nil {
			return nil, err
		}
	}
	return m, nil
}

// RegisterParameter adds a parameter to the manager.
func (m *GradManager) RegisterParameter(name string, numel int) error {
	if name == "" {
		return fmt.Errorf("%w: parameter name must not be empty", ErrInvalidConfig)
	}
	if numel < 0 {
		return fmt.Errorf("%w: parameter %q has negative numel", ErrInvalidConfig, name)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.params[name]; exists {
		return fmt.Errorf("%w: %q", ErrDuplicateParameter, name)
	}
	m.params[name] = &gradParam{
		name:   name,
		numel:  numel,
		shards: Partition(numel, m.dp),
	}
	m.order = append(m.order, name)
	return nil
}

// Rank returns the local rank.
func (m *GradManager) Rank() int { return m.rank }

// DataParallelSize returns the DP size.
func (m *GradManager) DataParallelSize() int { return m.dp }

// AddGradient adds one full local gradient.  The gradient is accumulated
// across micro-steps and is placed in a contiguous bucket exactly once per
// active accumulation cycle.
func (m *GradManager) AddGradient(name string, grad []float64) error {
	m.mu.Lock()
	p, ok := m.params[name]
	if !ok {
		m.mu.Unlock()
		return fmt.Errorf("%w: %q", ErrUnknownParameter, name)
	}
	if len(grad) != p.numel {
		m.mu.Unlock()
		return fmt.Errorf("%w: %q has %d elements, gradient has %d", ErrGradientSize, name, p.numel, len(grad))
	}

	m.local[name] = addInto(m.local[name], grad, p.numel)
	m.stepFull[name] = addInto(m.stepFull[name], grad, p.numel)

	var submit []*ReduceBucket
	if p.numel > 0 {
		submit = m.enqueueLocked(p)
		if p.queued != nil && !p.queued.Reduced {
			if p.queued.local == nil {
				p.queued.local = make(map[string][]float64)
			}
			p.queued.local[name] = addInto(p.queued.local[name], grad, p.numel)
			for i := range p.queued.Entries {
				entry := p.queued.Entries[i]
				if entry.Name == name {
					for j := 0; j < p.numel; j++ {
						p.queued.Data[entry.Offset+j] += grad[j]
					}
					break
				}
			}
		}
	}
	m.mu.Unlock()

	if m.group == nil {
		for _, b := range submit {
			m.submit(b, m.async)
		}
	} else if m.overlap {
		for _, b := range submit {
			m.group.submitIfReady(m, b, m.async)
		}
	}
	return nil
}

// AccumulateGrad is an alias for AddGradient.
func (m *GradManager) AccumulateGrad(name string, grad []float64) error {
	return m.AddGradient(name, grad)
}

// AddGradients adds every entry in grads.
func (m *GradManager) AddGradients(grads Gradients) error {
	names := make([]string, 0, len(grads))
	for name := range grads {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		if err := m.AddGradient(name, grads[name]); err != nil {
			return err
		}
	}
	return nil
}

func (m *GradManager) enqueueLocked(p *gradParam) []*ReduceBucket {
	if p.queued != nil && p.queued.Cycle == m.cycle &&
		!p.queued.Reduced && p.queued.State != BucketReducing {
		return nil
	}
	p.queued = nil

	var submit []*ReduceBucket
	if p.numel > m.capacity {
		if m.open != nil && m.open.Numel > 0 {
			if sealed := m.sealOpenLocked(); sealed != nil {
				submit = append(submit, sealed)
			}
		}
		bucket := m.newBucketLocked()
		bucket.Oversized = true
		m.addEntryLocked(bucket, p)
		if sealed := m.sealOpenLocked(); sealed != nil {
			submit = append(submit, sealed)
		}
		if m.overlap {
			return submit
		}
		return nil
	}

	if m.open == nil {
		m.open = m.newBucketLocked()
	}
	if m.open.Numel > 0 && m.open.Numel+p.numel > m.capacity {
		if sealed := m.sealOpenLocked(); sealed != nil && m.overlap {
			submit = append(submit, sealed)
		}
		m.open = m.newBucketLocked()
	}

	m.addEntryLocked(m.open, p)
	if m.open.Numel >= m.capacity {
		if sealed := m.sealOpenLocked(); sealed != nil && m.overlap {
			submit = append(submit, sealed)
		}
	}
	if m.overlap {
		return submit
	}
	return nil
}

func (m *GradManager) newBucketLocked() *ReduceBucket {
	b := &ReduceBucket{
		ID:        m.nextBucketID,
		Cycle:     m.cycle,
		Capacity:  m.capacity,
		State:     BucketOpen,
		MicroStep: m.microInCycle,
		local:     make(map[string][]float64),
		Data:      make([]float64, 0),
	}
	m.nextBucketID++
	m.buckets = append(m.buckets, b)
	return b
}

func (m *GradManager) addEntryLocked(b *ReduceBucket, p *gradParam) {
	b.Entries = append(b.Entries, BucketEntry{Name: p.name, Offset: b.Numel, Numel: p.numel})
	b.Params = append(b.Params, p.name)
	b.Data = append(b.Data, make([]float64, p.numel)...)
	b.Numel += p.numel
	p.queued = b
}

func (m *GradManager) sealOpenLocked() *ReduceBucket {
	if m.open == nil {
		return nil
	}
	b := m.open
	b.State = BucketSealed
	m.open = nil
	return b
}

// Advance moves to the next micro-step.  Standalone managers force the final
// reduction themselves.  Managers attached to a DPGradientGroup only advance
// local state; the group performs the cross-rank barrier after every rank has
// supplied its gradients.
func (m *GradManager) Advance() (MicroStepResult, error) {
	if m.group != nil {
		return m.advanceCoordinated()
	}
	return m.advanceStandalone()
}

func (m *GradManager) advanceCoordinated() (MicroStepResult, error) {
	result, err := m.advanceLocal()
	if err != nil {
		return result, err
	}
	if result.Final {
		buckets, _ := m.sealAndCollect()
		for _, b := range buckets {
			m.submit(b, false)
		}
		m.group.Wait()
		if err := m.snapshotAndReset(); err != nil {
			return result, err
		}
		return result, nil
	}
	if m.overlap {
		for _, b := range m.overlapBuckets() {
			m.submit(b, m.async)
		}
	}
	return result, nil
}

func (m *GradManager) advanceLocal() (MicroStepResult, error) {
	m.mu.Lock()
	m.microInCycle++
	final := m.microInCycle >= m.accumStep
	if final {
		m.sealOpenLocked()
	}
	cycle := m.cycle
	steps := m.microInCycle
	m.mu.Unlock()
	return MicroStepResult{
		Cycle:             cycle,
		MicroSteps:        steps,
		Final:             final,
		PendingReductions: m.PendingReductions(),
	}, nil
}

func (m *GradManager) advanceStandalone() (MicroStepResult, error) {
	m.mu.Lock()
	m.microInCycle++
	final := m.microInCycle >= m.accumStep
	cycle := m.cycle
	steps := m.microInCycle
	if !final {
		var submission []*ReduceBucket
		if m.overlap {
			for _, b := range m.buckets {
				if !b.Reduced && b.State != BucketReducing && (b.State == BucketSealed || b.Full()) {
					submission = append(submission, b)
				}
			}
		}
		m.mu.Unlock()
		for _, b := range submission {
			m.submit(b, m.async)
		}
		return MicroStepResult{
			Cycle:             cycle,
			MicroSteps:        steps,
			Final:             false,
			PendingReductions: m.PendingReductions(),
		}, nil
	}

	m.sealOpenLocked()
	submission := make([]*ReduceBucket, 0, len(m.buckets))
	for _, b := range m.buckets {
		if !b.Reduced && b.State != BucketReducing {
			submission = append(submission, b)
		}
	}
	m.mu.Unlock()

	for _, b := range submission {
		m.submit(b, false)
	}
	m.Wait()

	return m.finalizeSnapshot(cycle, steps)
}

func (m *GradManager) finalizeSnapshot(cycle, steps int) (MicroStepResult, error) {
	m.mu.Lock()
	if m.lastRedErr != nil {
		err := m.lastRedErr
		m.lastRedErr = nil
		m.mu.Unlock()
		return MicroStepResult{Cycle: cycle, MicroSteps: steps, Final: true}, err
	}
	m.lastFull = cloneGradientMap(m.stepFull)
	m.lastReduced = cloneGradientMap(m.reduced)
	m.lastMicroSteps = m.microInCycle
	m.lastCycle = m.cycle
	m.lastValid = true
	m.resetCycleLocked()
	m.mu.Unlock()

	return MicroStepResult{Cycle: cycle, MicroSteps: steps, Final: true}, nil
}

// sealAndCollect seals any open bucket and returns every bucket that still
// needs a reduction.  The boolean is false when the manager has no work.
func (m *GradManager) sealAndCollect() ([]*ReduceBucket, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.sealOpenLocked()
	if len(m.buckets) == 0 && len(m.local) == 0 && len(m.stepFull) == 0 {
		return nil, false
	}
	if m.microInCycle == 0 {
		m.microInCycle = 1
	}
	out := make([]*ReduceBucket, 0, len(m.buckets))
	for _, b := range m.buckets {
		if !b.Reduced && b.State != BucketReducing {
			out = append(out, b)
		}
	}
	return out, true
}

func (m *GradManager) overlapBuckets() []*ReduceBucket {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]*ReduceBucket, 0, len(m.buckets))
	for _, b := range m.buckets {
		if !b.Reduced && b.State != BucketReducing && (b.State == BucketSealed || b.Full()) {
			out = append(out, b)
		}
	}
	return out
}

func (m *GradManager) snapshotAndReset() error {
	m.mu.Lock()
	cycle := m.cycle
	steps := m.microInCycle
	m.mu.Unlock()
	_, err := m.finalizeSnapshot(cycle, steps)
	return err
}

// EndMicroStep is the error-only form of Advance.
func (m *GradManager) EndMicroStep() error {
	_, err := m.Advance()
	return err
}

// Step adds grads and advances one micro-step.
func (m *GradManager) Step(grads Gradients) error {
	if err := m.AddGradients(grads); err != nil {
		return err
	}
	return m.EndMicroStep()
}

// BeginStep is a declarative no-op; accumulation state is created lazily.
func (m *GradManager) BeginStep() {}

// BeginMicroStep is a declarative no-op; accumulation state is created lazily.
func (m *GradManager) BeginMicroStep() {}

// Flush forces the current accumulation cycle to finish immediately,
// regardless of the configured grad_accum_steps.  It waits for every
// outstanding ReduceScatter, snapshots the result, and clears all buckets.
func (m *GradManager) Flush() error {
	if m.group != nil {
		return m.group.Flush()
	}
	return m.flushStandalone()
}

func (m *GradManager) flushStandalone() error {
	m.mu.Lock()
	m.sealOpenLocked()
	if len(m.buckets) == 0 && len(m.local) == 0 && len(m.stepFull) == 0 {
		m.mu.Unlock()
		return nil
	}
	submission := make([]*ReduceBucket, 0, len(m.buckets))
	for _, b := range m.buckets {
		if !b.Reduced && b.State != BucketReducing {
			submission = append(submission, b)
		}
	}
	if m.microInCycle == 0 {
		m.microInCycle = 1
	}
	m.mu.Unlock()

	for _, b := range submission {
		m.submit(b, false)
	}
	m.Wait()

	m.mu.Lock()
	cycle := m.cycle
	steps := m.microInCycle
	m.mu.Unlock()
	_, err := m.finalizeSnapshot(cycle, steps)
	return err
}

// FlushGradients is an alias for Flush.
func (m *GradManager) FlushGradients() error { return m.Flush() }

// EndOptimizerStep is an alias for Flush.
func (m *GradManager) EndOptimizerStep() error { return m.Flush() }

// EndStep is an alias for Flush.
func (m *GradManager) EndStep() error { return m.Flush() }

// FinishStep is an alias for Flush.
func (m *GradManager) FinishStep() error { return m.Flush() }

func (m *GradManager) resetCycleLocked() {
	m.local = make(map[string][]float64)
	m.stepFull = make(map[string][]float64)
	m.reduced = make(map[string][]float64)
	for _, name := range m.order {
		m.params[name].queued = nil
	}
	m.buckets = nil
	m.open = nil
	m.microInCycle = 0
	m.nextBucketID = 0
	m.cycle++
}

// Reset clears all working state without retaining a verification snapshot.
// It is used for exception rollback.
func (m *GradManager) Reset() {
	if m == nil {
		return
	}
	m.Wait()
	m.mu.Lock()
	m.resetCycleLocked()
	m.lastFull = nil
	m.lastReduced = nil
	m.lastMicroSteps = 0
	m.lastCycle = 0
	m.lastValid = false
	m.lastRedErr = nil
	m.mu.Unlock()
}

func (m *GradManager) submit(b *ReduceBucket, async bool) {
	m.mu.Lock()
	if b == nil || b.Reduced || b.Reducing || b.State == BucketReady {
		m.mu.Unlock()
		return
	}
	b.Reducing = true
	b.Async = async
	b.State = BucketReducing
	if async {
		m.pending++
	}
	m.mu.Unlock()

	run := func() {
		err := m.reduceBucket(b)
		m.mu.Lock()
		if err != nil {
			m.lastRedErr = err
			b.Reducing = false
			b.State = BucketSealed
		} else {
			b.Reducing = false
			b.Reduced = true
			b.State = BucketReady
		}
		if async {
			m.pending--
			m.cond.Broadcast()
		}
		m.mu.Unlock()
	}

	if async {
		go run()
		return
	}
	run()
}

func (m *GradManager) reduceBucket(b *ReduceBucket) error {
	if m.group != nil {
		return m.group.reduceScatter(m, b)
	}
	return m.reduceSingleRank(b)
}

func (m *GradManager) reduceSingleRank(b *ReduceBucket) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	for _, entry := range b.Entries {
		p := m.params[entry.Name]
		if p == nil {
			return fmt.Errorf("%w: %q", ErrUnknownParameter, entry.Name)
		}
		shard := p.shards[m.rank]
		grad := b.local[entry.Name]
		if grad == nil {
			grad = make([]float64, p.numel)
		}
		m.reduced[entry.Name] = addSlice(m.reduced[entry.Name], grad[shard.Start:shard.End], shard.Numel)
		delete(b.local, entry.Name)
		if p.queued != nil && p.queued.Cycle == b.Cycle && p.queued.ID == b.ID {
			p.queued = nil
		}
	}
	b.Reduced = true
	b.Reducing = false
	b.State = BucketReady
	return nil
}

func (m *GradManager) bucketByKeyLocked(cycle, id int) *ReduceBucket {
	for _, b := range m.buckets {
		if b.Cycle == cycle && b.ID == id {
			return b
		}
	}
	return nil
}

// Wait blocks until all asynchronous reduce operations have completed.
func (m *GradManager) Wait() {
	if m == nil {
		return
	}
	m.mu.Lock()
	for m.pending > 0 {
		m.cond.Wait()
	}
	m.mu.Unlock()
}

// PendingReductions reports the number of asynchronous reductions in flight.
func (m *GradManager) PendingReductions() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.pending
}

// Pending is an alias for PendingReductions.
func (m *GradManager) Pending() int { return m.PendingReductions() }

// ReduceAll is an alias for Flush.
func (m *GradManager) ReduceAll() error { return m.Flush() }

// Buckets returns the current accumulation cycle's buckets.
func (m *GradManager) Buckets() []*ReduceBucket {
	m.mu.Lock()
	defer m.mu.Unlock()
	return append([]*ReduceBucket(nil), m.buckets...)
}

// BucketCount returns the number of buckets in the active cycle.
func (m *GradManager) BucketCount() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.buckets)
}

// LastReduced returns a copy of the last completed cycle's local owner shards.
func (m *GradManager) LastReduced() Gradients {
	m.mu.Lock()
	defer m.mu.Unlock()
	return cloneGradientMap(m.lastReduced)
}

// LastFull returns a copy of the last completed cycle's local full gradients.
func (m *GradManager) LastFull() Gradients {
	m.mu.Lock()
	defer m.mu.Unlock()
	return cloneGradientMap(m.lastFull)
}

// LastStepValid reports whether a final/flush snapshot exists.
func (m *GradManager) LastStepValid() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.lastValid
}

// LastCycle returns the cycle captured by the last final/flush snapshot.
func (m *GradManager) LastCycle() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.lastCycle
}

// HasPending reports whether the manager has gradient state that has not yet
// been snapshotted by a final step or Flush.
func (m *GradManager) HasPending() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.buckets) > 0 || len(m.local) > 0 || len(m.stepFull) > 0 || m.microInCycle > 0
}

// LastMicroSteps returns the micro-step count captured by the last snapshot.
func (m *GradManager) LastMicroSteps() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.lastMicroSteps
}

// ReducedShard returns the local owner shard accumulated for name.
func (m *GradManager) ReducedShard(name string) ([]float64, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	grad, ok := m.reduced[name]
	if !ok && m.lastValid {
		grad, ok = m.lastReduced[name]
	}
	if !ok {
		return nil, false
	}
	return append([]float64(nil), grad...), true
}

// VerifyAgainst checks a single manager's concatenated owner shards against a
// full unsharded baseline.  For DP > 1 use DPGradientGroup.Verify.
func (m *GradManager) VerifyAgainst(full Gradients) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.dp != 1 {
		return fmt.Errorf("%w: single-manager verification requires DP=1", ErrInvalidConfig)
	}
	for _, name := range m.order {
		want := full[name]
		got := m.reduced[name]
		if len(want) != m.params[name].numel {
			return fmt.Errorf("%w: %q baseline has %d elements, want %d", ErrGradientSize, name, len(want), m.params[name].numel)
		}
		if !equalFloatSlices(want, got) {
			return fmt.Errorf("%w: %q gradient differs", ErrVerification, name)
		}
	}
	return nil
}

func addInto(dst, src []float64, n int) []float64 {
	if dst == nil {
		dst = make([]float64, n)
	}
	for i := 0; i < n; i++ {
		dst[i] += src[i]
	}
	return dst
}

func addSlice(dst, src []float64, n int) []float64 {
	if dst == nil {
		dst = make([]float64, n)
	}
	for i := 0; i < n; i++ {
		dst[i] += src[i]
	}
	return dst
}

func cloneGradientMap(in map[string][]float64) Gradients {
	if in == nil {
		return nil
	}
	out := make(Gradients, len(in))
	for name, grad := range in {
		out[name] = append([]float64(nil), grad...)
	}
	return out
}

func equalFloatSlices(a, b []float64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func maxAbsDiff(a, b []float64) float64 {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	max := 0.0
	for i := 0; i < n; i++ {
		d := math.Abs(a[i] - b[i])
		if d > max {
			max = d
		}
	}
	if len(a) != len(b) {
		return math.Inf(1)
	}
	return max
}
