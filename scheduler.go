package pagedattention

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

type Sequence struct {
	ID           string
	Group        *SequenceGroup
	Prompt       []TokenID
	Output       []TokenID
	MaxNewTokens int

	generated    int
	computed     int
	cacheMatched bool
	prefillDone  bool
	finished     bool
	table        *BlockTable
	forced       []TokenID
	forcedCursor int
}

func (s *Sequence) BlockTable() *BlockTable {
	return s.table
}

func (s *Sequence) GeneratedTokens() int {
	return s.generated
}

func (s *Sequence) NumComputedTokens() int {
	return s.computed
}

func (s *Sequence) PrefillDone() bool {
	return s.prefillDone
}

func (s *Sequence) Finished() bool {
	return s.finished
}

func (s *Sequence) ContextLen() int {
	return len(s.Prompt) + len(s.Output)
}

type SequenceGroup struct {
	ID        string
	Priority  int
	Arrival   uint64
	Sequences []*Sequence

	status        GroupStatus
	uniformPrompt bool
	prefillDone   bool
	resume        bool
}

func (g *SequenceGroup) Status() GroupStatus {
	return g.status
}

func (g *SequenceGroup) PrefillDone() bool {
	return g.prefillDone
}

func (g *SequenceGroup) IsResume() bool {
	return g.resume
}

func (g *SequenceGroup) LiveSequences() []*Sequence {
	live := make([]*Sequence, 0, len(g.Sequences))
	for _, seq := range g.Sequences {
		if !seq.finished {
			live = append(live, seq)
		}
	}
	return live
}

type Scheduler struct {
	mu  sync.Mutex
	cfg Config
	mgr *BlockManager

	waiting  []*SequenceGroup
	running  []*SequenceGroup
	swapped  []*SequenceGroup
	finished []*SequenceGroup
	groups   map[string]*SequenceGroup

	step    uint64
	arrival uint64
}

func NewScheduler(cfg Config) (*Scheduler, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	mgr, err := NewBlockManager(cfg)
	if err != nil {
		return nil, err
	}
	return &Scheduler{
		cfg:    cfg,
		mgr:    mgr,
		groups: make(map[string]*SequenceGroup),
	}, nil
}

func (s *Scheduler) BlockManager() *BlockManager {
	return s.mgr
}

func (s *Scheduler) AddRequest(req Request) (*SequenceGroup, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if req.ID == "" {
		return nil, fmt.Errorf("%w: request id is empty", ErrInvalidConfig)
	}
	if _, exists := s.groups[req.ID]; exists {
		return nil, fmt.Errorf("%w: duplicate request id %q", ErrInvalidConfig, req.ID)
	}
	if req.MaxNewTokens < 0 {
		return nil, fmt.Errorf("%w: max_new_tokens cannot be negative", ErrInvalidConfig)
	}
	beams := req.NumBeams
	if beams <= 0 {
		beams = 1
	}
	if len(req.ForcedTokens) != 0 && len(req.ForcedTokens) != 1 && len(req.ForcedTokens) != beams {
		return nil, fmt.Errorf("%w: forced token rows must be 1 or num_beams", ErrInvalidConfig)
	}
	if req.MaxNewTokens > 0 && beams > s.cfg.MaxNumBatchedTokens {
		return nil, fmt.Errorf("%w: %d beams exceed max_num_batched_tokens=%d",
			ErrInvalidConfig, beams, s.cfg.MaxNumBatchedTokens)
	}

	totalPrompt := blocksFor(len(req.Prompt), s.cfg.BlockSize)
	totalContext := blocksFor(len(req.Prompt)+req.MaxNewTokens, s.cfg.BlockSize)
	if totalPrompt > s.cfg.NumGPUBlocks {
		return nil, fmt.Errorf("%w: prompt needs %d blocks, pool has %d",
			ErrSequenceTooLarge, totalPrompt, s.cfg.NumGPUBlocks)
	}
	if totalContext > s.cfg.NumGPUBlocks {
		return nil, fmt.Errorf("%w: prompt plus max_new_tokens needs %d blocks, pool has %d",
			ErrSequenceTooLarge, totalContext, s.cfg.NumGPUBlocks)
	}
	if beams > 1 {
		groupNeed := groupBlocksNeeded(len(req.Prompt), req.MaxNewTokens, beams, s.cfg.BlockSize)
		if groupNeed > s.cfg.NumGPUBlocks {
			return nil, fmt.Errorf("%w: %d-beam group needs at most %d blocks, pool has %d",
				ErrGroupTooLarge, beams, groupNeed, s.cfg.NumGPUBlocks)
		}
		if s.cfg.PreemptionMode == PreemptRecompute && req.MaxNewTokens > 0 {
			worst := beams * blocksFor(len(req.Prompt)+req.MaxNewTokens, s.cfg.BlockSize)
			if worst > s.cfg.NumGPUBlocks {
				return nil, fmt.Errorf("%w: recompute-safe %d-beam group needs %d blocks, pool has %d",
					ErrGroupTooLarge, beams, worst, s.cfg.NumGPUBlocks)
			}
		}
	}

	s.arrival++
	g := &SequenceGroup{
		ID:            req.ID,
		Priority:      req.Priority,
		Arrival:       s.arrival,
		status:        GroupWaiting,
		uniformPrompt: true,
	}
	for i := 0; i < beams; i++ {
		seq := &Sequence{
			ID:           fmt.Sprintf("%s#%d", req.ID, i),
			Group:        g,
			Prompt:       append([]TokenID(nil), req.Prompt...),
			MaxNewTokens: req.MaxNewTokens,
			table:        s.mgr.NewBlockTable(),
		}
		if len(req.ForcedTokens) == 1 {
			seq.forced = append([]TokenID(nil), req.ForcedTokens[0]...)
		} else if len(req.ForcedTokens) == beams {
			seq.forced = append([]TokenID(nil), req.ForcedTokens[i]...)
		}
		g.Sequences = append(g.Sequences, seq)
	}

	s.groups[g.ID] = g
	s.waiting = append(s.waiting, g)
	return g, nil
}

func (s *Scheduler) Group(id string) (*SequenceGroup, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	g, ok := s.groups[id]
	return g, ok
}

func (s *Scheduler) WaitingGroups() []*SequenceGroup {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*SequenceGroup(nil), s.waiting...)
}

func (s *Scheduler) RunningGroups() []*SequenceGroup {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*SequenceGroup(nil), s.running...)
}

func (s *Scheduler) SwappedGroups() []*SequenceGroup {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*SequenceGroup(nil), s.swapped...)
}

func (s *Scheduler) FinishedGroups() []*SequenceGroup {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*SequenceGroup(nil), s.finished...)
}

func (s *Scheduler) Step() (*Batch, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.stepLocked(s.cfg.MaxNumBatchedTokens)
}

func (s *Scheduler) StepWithBudget(maxTokens int) (*Batch, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if maxTokens <= 0 {
		return nil, fmt.Errorf("%w: token budget must be positive", ErrInvalidConfig)
	}
	return s.stepLocked(maxTokens)
}

func (s *Scheduler) stepLocked(tokenBudget int) (*Batch, error) {
	batch := &Batch{Step: s.step + 1}
	if len(s.waiting)+len(s.running)+len(s.swapped) == 0 {
		batch.Step = s.step
		batch.GPU = s.mgr.GPUStats()
		batch.CPU = s.mgr.CPUStats()
		return batch, nil
	}
	if err := s.guardSequenceCapacity(); err != nil {
		return nil, err
	}

	s.step++
	batch.Step = s.step
	budget := tokenBudget
	protected := make(map[*SequenceGroup]bool)

	for _, g := range sortedGroups(s.running) {
		if g.status != GroupRunning || !g.prefillDone || groupDone(g) {
			continue
		}
		live := g.LiveSequences()
		if len(live) == 0 {
			if err := s.finishGroup(g, batch); err != nil {
				return nil, err
			}
			continue
		}
		if len(live) > budget {
			continue
		}

		need := 0
		for _, seq := range live {
			need += s.mgr.NeedForAppend(seq.table, 1)
		}
		ok, err := s.ensureDecodeCapacity(g, need, protected, batch)
		if err != nil {
			return nil, err
		}
		if !ok {
			continue
		}

		for _, seq := range live {
			tok, ok := nextToken(seq)
			if !ok {
				if err := s.finishSequence(seq); err != nil {
					return nil, err
				}
				continue
			}
			ops, err := s.mgr.AppendTokens(seq.table, []TokenID{tok})
			if err != nil {
				return nil, err
			}
			batch.CopyOps = append(batch.CopyOps, ops...)
			index := seq.generated
			seq.Output = append(seq.Output, tok)
			seq.generated++
			seq.computed++
			batch.Decode = append(batch.Decode, DecodeWork{
				Group:       g,
				Sequence:    seq,
				Token:       tok,
				OutputIndex: index,
			})
			batch.NumBatchedTokens++
			budget--
			if !sequenceWantsToken(seq) {
				if err := s.finishSequence(seq); err != nil {
					return nil, err
				}
			}
		}
		protected[g] = true
		if groupDone(g) {
			if err := s.finishGroup(g, batch); err != nil {
				return nil, err
			}
		}
	}

	if err := s.swapInGroups(batch); err != nil {
		return nil, err
	}

	prefillProtected := make(map[*SequenceGroup]bool)
	for _, g := range sortedGroups(s.running) {
		if g.status != GroupRunning || g.prefillDone || groupDone(g) {
			continue
		}
		for {
			used, _, err := s.prefillGroup(g, budget, batch, false)
			if err != nil {
				return nil, err
			}
			if used != 0 {
				budget -= used
				batch.NumBatchedTokens += used
				prefillProtected[g] = true
				break
			}
			if g.prefillDone || !s.canPrefillWithBudget(g, budget) {
				prefillProtected[g] = true
				break
			}
			victim := s.chooseVictim(g, prefillProtected)
			if victim == nil {
				prefillProtected[g] = true
				break
			}
			if err := s.preemptGroup(victim, "prefill high-water mark", batch); err != nil {
				return nil, err
			}
		}
		if err := s.finishIfComplete(g, batch); err != nil {
			return nil, err
		}
	}

	if len(s.swapped) != 0 || len(batch.SwapIns) != 0 {
		batch.GPU = s.mgr.GPUStats()
		batch.CPU = s.mgr.CPUStats()
		if err := s.mgr.CheckInvariant(); err != nil {
			return nil, err
		}
		return batch, nil
	}

	for {
		progress := false
		hasResume := false
		for _, g := range s.waiting {
			if g.resume {
				hasResume = true
				break
			}
		}
		for _, g := range sortedWaiting(s.waiting) {
			if g.status != GroupWaiting {
				continue
			}
			if hasResume && !g.resume {
				continue
			}
			used, admitted, err := s.prefillGroup(g, budget, batch, true)
			if err != nil {
				return nil, err
			}
			if !admitted {
				continue
			}
			progress = true
			budget -= used
			batch.NumBatchedTokens += used
			s.removeWaiting(g)
			g.status = GroupRunning
			g.resume = false
			s.running = append(s.running, g)
			if g.prefillDone {
				if err := s.finishIfComplete(g, batch); err != nil {
					return nil, err
				}
			}
		}
		if !progress {
			break
		}
	}

	batch.GPU = s.mgr.GPUStats()
	batch.CPU = s.mgr.CPUStats()
	if err := s.mgr.CheckInvariant(); err != nil {
		return nil, err
	}
	return batch, nil
}

func (s *Scheduler) guardSequenceCapacity() error {
	all := make([]*SequenceGroup, 0, len(s.waiting)+len(s.running)+len(s.swapped))
	all = append(all, s.waiting...)
	all = append(all, s.running...)
	all = append(all, s.swapped...)
	for _, g := range all {
		for _, seq := range g.Sequences {
			if seq.finished {
				continue
			}
			need := blocksFor(seq.ContextLen(), s.cfg.BlockSize)
			if need > s.cfg.NumGPUBlocks {
				return fmt.Errorf("%w: sequence %s needs %d blocks, pool has %d",
					ErrSequenceTooLarge, seq.ID, need, s.cfg.NumGPUBlocks)
			}
			if sequenceWantsToken(seq) {
				next := blocksFor(seq.ContextLen()+1, s.cfg.BlockSize)
				if next > s.cfg.NumGPUBlocks {
					return fmt.Errorf("%w: sequence %s next token needs %d blocks, pool has %d",
						ErrSequenceTooLarge, seq.ID, next, s.cfg.NumGPUBlocks)
				}
			}
			if seq.table != nil && seq.table.NumBlocks() > s.cfg.NumGPUBlocks {
				return fmt.Errorf("%w: sequence %s block table has %d blocks, pool has %d",
					ErrSequenceTooLarge, seq.ID, seq.table.NumBlocks(), s.cfg.NumGPUBlocks)
			}
		}
	}
	return nil
}

func (s *Scheduler) ensureDecodeCapacity(target *SequenceGroup, need int, protected map[*SequenceGroup]bool, batch *Batch) (bool, error) {
	for {
		if err := s.mgr.EnsureFree(need); err == nil {
			return true, nil
		}
		victim := s.chooseVictim(target, protected)
		if victim == nil {
			return false, nil
		}
		if err := s.preemptGroup(victim, "decode high-water mark", batch); err != nil {
			return false, err
		}
	}
}

func (s *Scheduler) chooseVictim(target *SequenceGroup, protected map[*SequenceGroup]bool) *SequenceGroup {
	var victim *SequenceGroup
	for _, g := range s.running {
		if g == target || protected[g] || g.status != GroupRunning || groupDone(g) {
			continue
		}
		if g.Priority > target.Priority {
			continue
		}
		if g.Priority == target.Priority && g.Arrival < target.Arrival {
			continue
		}
		if victim == nil ||
			g.Priority < victim.Priority ||
			(g.Priority == victim.Priority && g.Arrival > victim.Arrival) {
			victim = g
		}
	}
	return victim
}

func (s *Scheduler) preemptGroup(g *SequenceGroup, reason string, batch *Batch) error {
	if g == nil || g.status != GroupRunning {
		return nil
	}
	live := g.LiveSequences()
	switch s.cfg.PreemptionMode {
	case PreemptSwap:
		tables := make([]*BlockTable, 0, len(live))
		for _, seq := range live {
			if seq.table != nil {
				if seq.table.IsSwapped() {
					return fmt.Errorf("%w: sequence %s already swapped", ErrInvalidBlockTable, seq.ID)
				}
				tables = append(tables, seq.table)
			}
		}
		gpuBefore := s.mgr.GPUStats().Allocated
		cpuBefore := s.mgr.CPUStats().Allocated
		ops, err := s.mgr.SwapOutGroup(tables)
		if err != nil {
			return fmt.Errorf("%w: group %s: %v", ErrSwapCapacity, g.ID, err)
		}
		batch.CopyOps = append(batch.CopyOps, ops...)
		s.removeRunning(g)
		g.status = GroupSwapped
		g.resume = true
		s.swapped = append(s.swapped, g)
		batch.Preemptions = append(batch.Preemptions, Preemption{
			Group:         g,
			Mode:          PreemptSwap,
			Reason:        reason,
			GPUFreed:      gpuBefore - s.mgr.GPUStats().Allocated,
			CPUSwapBlocks: s.mgr.CPUStats().Allocated - cpuBefore,
		})
	case PreemptRecompute:
		gpuBefore := s.mgr.GPUStats().Allocated
		for _, seq := range live {
			if len(seq.Output) != 0 {
				seq.Prompt = append(seq.Prompt, seq.Output...)
				seq.Output = nil
			}
			if seq.table != nil {
				if err := s.mgr.ReleaseTable(seq.table); err != nil {
					return err
				}
			}
			seq.computed = 0
			seq.cacheMatched = false
			seq.prefillDone = false
		}
		g.uniformPrompt = false
		g.prefillDone = false
		g.resume = true
		s.removeRunning(g)
		g.status = GroupWaiting
		s.waiting = append(s.waiting, g)
		batch.Preemptions = append(batch.Preemptions, Preemption{
			Group:    g,
			Mode:     PreemptRecompute,
			Reason:   reason,
			GPUFreed: gpuBefore - s.mgr.GPUStats().Allocated,
		})
	default:
		return fmt.Errorf("%w: unknown preemption mode", ErrInvalidConfig)
	}
	return nil
}

func (s *Scheduler) prefillGroup(g *SequenceGroup, budget int, batch *Batch, rollback bool) (int, bool, error) {
	if g.uniformPrompt {
		return s.prefillUniform(g, budget, batch, rollback)
	}
	return s.prefillNonUniform(g, budget, batch, rollback)
}

func (s *Scheduler) prefillUniform(g *SequenceGroup, budget int, batch *Batch, rollback bool) (int, bool, error) {
	if len(g.Sequences) == 0 {
		return 0, false, fmt.Errorf("%w: empty sequence group", ErrInvalidConfig)
	}
	leader := g.Sequences[0]
	if leader.finished || leader.prefillDone {
		g.prefillDone = true
		return 0, true, nil
	}
	if !leader.cacheMatched {
		matched, err := s.mgr.AttachPrefix(leader.table, leader.Prompt)
		if err != nil {
			return 0, false, err
		}
		leader.cacheMatched = true
		leader.computed = matched
		batch.NumCachedTokens += matched
	}
	remaining := len(leader.Prompt) - leader.computed
	if remaining == 0 {
		if err := s.completeUniformPrefill(g); err != nil {
			return 0, false, err
		}
		return 0, true, nil
	}

	chunk := prefillChunk(remaining, budget, s.cfg.BlockSize)
	if chunk == 0 {
		if rollback {
			batch.NumCachedTokens -= leader.computed
			s.rollbackUniformPrefill(g)
		}
		return 0, false, nil
	}
	need := s.mgr.NeedForAppend(leader.table, chunk)
	if err := s.mgr.EnsureFree(need); err != nil {
		if rollback {
			batch.NumCachedTokens -= leader.computed
			s.rollbackUniformPrefill(g)
		}
		return 0, false, nil
	}
	start := leader.computed
	end := start + chunk
	tokens := append([]TokenID(nil), leader.Prompt[start:end]...)
	ops, err := s.mgr.AppendTokens(leader.table, tokens)
	if err != nil {
		return 0, false, err
	}
	batch.CopyOps = append(batch.CopyOps, ops...)
	leader.computed = end
	batch.Prefill = append(batch.Prefill, PrefillWork{
		Group:        g,
		Sequence:     leader,
		Start:        start,
		End:          end,
		Tokens:       tokens,
		CachedTokens: start,
	})
	if end == len(leader.Prompt) {
		if err := s.completeUniformPrefill(g); err != nil {
			return chunk, false, err
		}
	}
	return chunk, true, nil
}

func (s *Scheduler) completeUniformPrefill(g *SequenceGroup) error {
	leader := g.Sequences[0]
	for i, seq := range g.Sequences {
		if i != 0 {
			if seq.table == nil || seq.table.NumBlocks() != 0 || seq.table.IsSwapped() {
				return fmt.Errorf("%w: beam %s already owns prefill blocks", ErrInvalidBlockTable, seq.ID)
			}
			forked, err := s.mgr.ForkTable(leader.table)
			if err != nil {
				return err
			}
			seq.table = forked
		}
		seq.computed = len(seq.Prompt)
		seq.prefillDone = true
		seq.cacheMatched = true
	}
	g.prefillDone = true
	return nil
}

func (s *Scheduler) rollbackUniformPrefill(g *SequenceGroup) {
	leader := g.Sequences[0]
	if leader.table != nil {
		_ = s.mgr.ReleaseTable(leader.table)
	}
	leader.cacheMatched = false
	leader.computed = 0
}

func (s *Scheduler) prefillNonUniform(g *SequenceGroup, budget int, batch *Batch, rollback bool) (int, bool, error) {
	used := 0
	progress := false
	cachedAdded := 0
	for _, seq := range g.Sequences {
		if seq.finished || seq.prefillDone {
			continue
		}
		if !seq.cacheMatched {
			matched, err := s.mgr.AttachPrefix(seq.table, seq.Prompt)
			if err != nil {
				return used, false, err
			}
			seq.cacheMatched = true
			seq.computed = matched
			batch.NumCachedTokens += matched
			cachedAdded += matched
		}
		remaining := len(seq.Prompt) - seq.computed
		if remaining == 0 {
			seq.prefillDone = true
			progress = true
			continue
		}
		if budget-used <= 0 {
			continue
		}
		chunk := prefillChunk(remaining, budget-used, s.cfg.BlockSize)
		if chunk == 0 {
			continue
		}
		need := s.mgr.NeedForAppend(seq.table, chunk)
		if err := s.mgr.EnsureFree(need); err != nil {
			continue
		}
		start := seq.computed
		end := start + chunk
		tokens := append([]TokenID(nil), seq.Prompt[start:end]...)
		ops, err := s.mgr.AppendTokens(seq.table, tokens)
		if err != nil {
			return used, false, err
		}
		batch.CopyOps = append(batch.CopyOps, ops...)
		seq.computed = end
		used += chunk
		progress = true
		batch.Prefill = append(batch.Prefill, PrefillWork{
			Group:        g,
			Sequence:     seq,
			Start:        start,
			End:          end,
			Tokens:       tokens,
			CachedTokens: start,
		})
		if end == len(seq.Prompt) {
			seq.prefillDone = true
		}
	}
	if groupPrefillComplete(g) {
		g.prefillDone = true
	}
	if rollback && used == 0 && !g.prefillDone {
		batch.NumCachedTokens -= cachedAdded
		s.rollbackWaitingPrefill(g)
		return 0, false, nil
	}
	return used, progress, nil
}

func (s *Scheduler) rollbackWaitingPrefill(g *SequenceGroup) {
	for _, seq := range g.Sequences {
		if seq.table != nil {
			_ = s.mgr.ReleaseTable(seq.table)
		}
		seq.computed = 0
		seq.cacheMatched = false
		seq.prefillDone = false
	}
	g.prefillDone = false
}

func (s *Scheduler) swapInGroups(batch *Batch) error {
	for _, g := range sortedGroups(s.swapped) {
		if g.status != GroupSwapped {
			continue
		}
		tables := make([]*BlockTable, 0, len(g.Sequences))
		for _, seq := range g.LiveSequences() {
			if seq.table != nil {
				tables = append(tables, seq.table)
			}
		}
		ops, err := s.mgr.SwapInGroup(tables)
		if err != nil {
			var oom *OutOfMemoryError
			if errors.As(err, &oom) && oom.Device == DeviceGPU && oom.Need <= oom.Total {
				break
			}
			return err
		}
		batch.CopyOps = append(batch.CopyOps, ops...)
		s.removeSwapped(g)
		g.status = GroupRunning
		g.resume = false
		s.running = append(s.running, g)
		batch.SwapIns = append(batch.SwapIns, g)
	}
	return nil
}

func (s *Scheduler) finishIfComplete(g *SequenceGroup, batch *Batch) error {
	if !g.prefillDone || !groupDoneByRequests(g) {
		return nil
	}
	return s.finishGroup(g, batch)
}

func (s *Scheduler) finishSequence(seq *Sequence) error {
	if seq.finished {
		return nil
	}
	seq.finished = true
	if seq.table != nil {
		return s.mgr.ReleaseTable(seq.table)
	}
	return nil
}

func (s *Scheduler) finishGroup(g *SequenceGroup, batch *Batch) error {
	if g.status == GroupFinished {
		return nil
	}
	for _, seq := range g.Sequences {
		if !seq.finished {
			seq.finished = true
		}
		if seq.table != nil {
			if err := s.mgr.ReleaseTable(seq.table); err != nil {
				return err
			}
		}
	}
	s.removeWaiting(g)
	s.removeRunning(g)
	s.removeSwapped(g)
	g.status = GroupFinished
	s.finished = append(s.finished, g)
	if batch != nil {
		batch.Finished = append(batch.Finished, g)
	}
	return nil
}

func (s *Scheduler) removeWaiting(g *SequenceGroup) {
	s.waiting = removeGroup(s.waiting, g)
}

func (s *Scheduler) removeRunning(g *SequenceGroup) {
	s.running = removeGroup(s.running, g)
}

func (s *Scheduler) removeSwapped(g *SequenceGroup) {
	s.swapped = removeGroup(s.swapped, g)
}

func removeGroup(groups []*SequenceGroup, target *SequenceGroup) []*SequenceGroup {
	for i, g := range groups {
		if g == target {
			copy(groups[i:], groups[i+1:])
			return groups[:len(groups)-1]
		}
	}
	return groups
}

func sequenceWantsToken(seq *Sequence) bool {
	if seq.finished || seq.generated >= seq.MaxNewTokens {
		return false
	}
	if seq.forced != nil && seq.forcedCursor >= len(seq.forced) {
		return false
	}
	return true
}

func nextToken(seq *Sequence) (TokenID, bool) {
	if !sequenceWantsToken(seq) {
		return 0, false
	}
	if seq.forced != nil {
		tok := seq.forced[seq.forcedCursor]
		seq.forcedCursor++
		return tok, true
	}
	var h uint64 = 1469598103934665603
	for i := 0; i < len(seq.ID); i++ {
		h ^= uint64(seq.ID[i])
		h *= 1099511628211
	}
	h ^= uint64(seq.generated + 1)
	h *= 1099511628211
	h ^= h >> 29
	return TokenID(int32(h)), true
}

func groupDoneByRequests(g *SequenceGroup) bool {
	for _, seq := range g.Sequences {
		if sequenceWantsToken(seq) {
			return false
		}
	}
	return true
}

func groupDone(g *SequenceGroup) bool {
	for _, seq := range g.Sequences {
		if !seq.finished {
			return false
		}
	}
	return true
}

func groupPrefillComplete(g *SequenceGroup) bool {
	for _, seq := range g.Sequences {
		if !seq.finished && !seq.prefillDone {
			return false
		}
	}
	return true
}

func prefillChunk(remaining, budget, blockSize int) int {
	if budget <= 0 || remaining <= 0 {
		return 0
	}
	if remaining <= budget {
		return remaining
	}
	return (budget / blockSize) * blockSize
}

func (s *Scheduler) canPrefillWithBudget(g *SequenceGroup, budget int) bool {
	if budget <= 0 {
		return false
	}
	for _, seq := range g.Sequences {
		if seq.finished || seq.prefillDone {
			continue
		}
		remaining := len(seq.Prompt) - seq.computed
		if remaining <= budget || budget >= s.cfg.BlockSize {
			return true
		}
	}
	return false
}

func groupBlocksNeeded(promptLen, maxNew, beams, blockSize int) int {
	if maxNew == 0 {
		return blocksFor(promptLen, blockSize)
	}
	fullPrefix := promptLen / blockSize
	remainder := promptLen % blockSize
	return fullPrefix + beams*blocksFor(remainder+maxNew, blockSize)
}

func sortedGroups(groups []*SequenceGroup) []*SequenceGroup {
	out := append([]*SequenceGroup(nil), groups...)
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Priority != out[j].Priority {
			return out[i].Priority > out[j].Priority
		}
		if out[i].Arrival != out[j].Arrival {
			return out[i].Arrival < out[j].Arrival
		}
		return out[i].ID < out[j].ID
	})
	return out
}

func sortedWaiting(groups []*SequenceGroup) []*SequenceGroup {
	out := sortedGroups(groups)
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].resume != out[j].resume {
			return out[i].resume
		}
		if out[i].Priority != out[j].Priority {
			return out[i].Priority > out[j].Priority
		}
		return out[i].Arrival < out[j].Arrival
	})
	return out
}

func (s *Scheduler) Stats() Stats {
	s.mu.Lock()
	defer s.mu.Unlock()
	stats := Stats{
		GPU:      s.mgr.GPUStats(),
		CPU:      s.mgr.CPUStats(),
		Steps:    s.step,
		Waiting:  len(s.waiting),
		Running:  len(s.running),
		Swapped:  len(s.swapped),
		Finished: len(s.finished),
	}
	stats.PrefixLen = stats.GPU.PrefixKeys
	return stats
}

func (s *Scheduler) CheckInvariant() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.mgr.CheckInvariant(); err != nil {
		return err
	}
	seen := make(map[*SequenceGroup]string)
	checkQueue := func(groups []*SequenceGroup, status GroupStatus, name string) error {
		for _, g := range groups {
			if g.status != status {
				return fmt.Errorf("%w: group %s in %s has status %s",
					ErrInvalidBlockTable, g.ID, name, g.status)
			}
			if prev, ok := seen[g]; ok {
				return fmt.Errorf("%w: group %s in both %s and %s",
					ErrInvalidBlockTable, g.ID, prev, name)
			}
			seen[g] = name
		}
		return nil
	}
	if err := checkQueue(s.waiting, GroupWaiting, "waiting"); err != nil {
		return err
	}
	if err := checkQueue(s.running, GroupRunning, "running"); err != nil {
		return err
	}
	if err := checkQueue(s.swapped, GroupSwapped, "swapped"); err != nil {
		return err
	}
	if err := checkQueue(s.finished, GroupFinished, "finished"); err != nil {
		return err
	}
	return nil
}
