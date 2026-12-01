package lora

import (
	"fmt"
	"sort"
)

// Sentinel errors for admission blocking.
var (
	// ErrAllVRAMPinned means every VRAM slot is occupied by a Loading or
	// request-pinned Ready adapter, so no safe eviction victim exists.
	ErrAllVRAMPinned = fmt.Errorf("lora: all VRAM slots are pinned or loading")
	// ErrHostPinned means every CPU host-cache slot is pinned by an ongoing
	// transfer.
	ErrHostPinned = fmt.Errorf("lora: all CPU host cache slots are pinned")
)

type vramSlot struct {
	index    int
	adapter  AdapterID
	state    AdapterState
	refCount int
	lastUsed Tick
	loadEnd  Tick
}

type hostSlot struct {
	adapter  AdapterID
	lastUsed Tick
	pins     int
}

type adapterRuntime struct {
	spec        AdapterSpec
	state       AdapterState
	slot        *vramSlot // nil while Unloaded
	hostIndex   int       // -1 when absent from CPU host cache
	transitions []Transition
	loadStart   Tick
	loadDur     Tick
}

// LoadStartResult describes a successful load admission.
type LoadStartResult struct {
	Adapter   AdapterID
	Slot      int
	Start     Tick
	End       Tick
	Duration  Tick
	FromHost  bool
	Evicted   AdapterID // victim recycled, if any
	EvictSlot int
}

// Pool owns the fixed VRAM and CPU host-cache slots plus per-adapter state
// machines and request reference counts. It is not safe for concurrent use;
// the Scheduler drives it from a single deterministic step loop.
type Pool struct {
	cfg      Config
	vram     []*vramSlot
	host     []*hostSlot
	adapters map[AdapterID]*adapterRuntime
	emit     func(Event)

	peakVRAM int
	peakHost int
}

func newPool(cfg Config, emit func(Event)) *Pool {
	p := &Pool{
		cfg:      cfg,
		adapters: make(map[AdapterID]*adapterRuntime),
		emit:     emit,
	}
	p.vram = make([]*vramSlot, cfg.MaxActiveLoRAs)
	for i := range p.vram {
		p.vram[i] = &vramSlot{index: i, state: AdapterUnloaded}
	}
	p.host = make([]*hostSlot, cfg.MaxHostLoRAs)
	for i := range p.host {
		p.host[i] = &hostSlot{}
	}
	return p
}

func (p *Pool) record(tick Tick, typ EventType, ev Event) {
	ev.Tick = tick
	ev.Type = typ
	if p.emit != nil {
		p.emit(ev)
	}
}

// Register adds an adapter specification to the node.
func (p *Pool) Register(spec AdapterSpec) error {
	if spec.ID == "" {
		return fmt.Errorf("lora: adapter ID must not be empty")
	}
	if spec.Rank <= 0 {
		return fmt.Errorf("lora: adapter %q rank must be positive, got %d", spec.ID, spec.Rank)
	}
	if _, exists := p.adapters[spec.ID]; exists {
		return fmt.Errorf("lora: adapter %q already registered", spec.ID)
	}
	p.adapters[spec.ID] = &adapterRuntime{
		spec:      spec,
		state:     AdapterUnloaded,
		hostIndex: -1,
	}
	p.record(0, EvAdapterRegistered, Event{
		Adapter: spec.ID,
		Detail:  fmt.Sprintf("rank=%d weightBytes=%d", spec.Rank, spec.WeightBytes),
	})
	return nil
}

func (p *Pool) runtime(id AdapterID) (*adapterRuntime, bool) {
	rt, ok := p.adapters[id]
	return rt, ok
}

// State returns the current VRAM state of an adapter.
func (p *Pool) State(id AdapterID) AdapterState {
	if rt, ok := p.adapters[id]; ok {
		return rt.state
	}
	return AdapterUnloaded
}

// RefCount returns the request reference count pinned on the adapter's VRAM
// slot (current batch requests plus in-flight batch requests).
func (p *Pool) RefCount(id AdapterID) int {
	rt, ok := p.adapters[id]
	if !ok || rt.slot == nil {
		return 0
	}
	return rt.slot.refCount
}

// History returns a copy of the adapter's explicit state transition log.
func (p *Pool) History(id AdapterID) []Transition {
	rt, ok := p.adapters[id]
	if !ok {
		return nil
	}
	out := make([]Transition, len(rt.transitions))
	copy(out, rt.transitions)
	return out
}

// PeakVRAMUsed returns the maximum number of occupied VRAM slots observed.
func (p *Pool) PeakVRAMUsed() int { return p.peakVRAM }

// PeakHostUsed returns the maximum number of occupied host slots observed.
func (p *Pool) PeakHostUsed() int { return p.peakHost }

func (p *Pool) trackPeaks() {
	used := 0
	for _, s := range p.vram {
		if s.adapter != "" {
			used++
		}
	}
	if used > p.peakVRAM {
		p.peakVRAM = used
	}
	hused := 0
	for _, h := range p.host {
		if h.adapter != "" {
			hused++
		}
	}
	if hused > p.peakHost {
		p.peakHost = hused
	}
}

// Pin increments the request reference count of a Ready adapter. It is called
// when requests join a dispatched batch; the count is per request so that
// overlapping in-flight batches accumulate precisely.
func (p *Pool) Pin(id AdapterID, count int, now Tick) {
	rt, ok := p.adapters[id]
	if !ok || rt.slot == nil || count <= 0 {
		return
	}
	rt.slot.refCount += count
	rt.slot.lastUsed = now
}

// Unpin decrements the reference count when a batch completes.
func (p *Pool) Unpin(id AdapterID, count int) {
	rt, ok := p.adapters[id]
	if !ok || rt.slot == nil || count <= 0 {
		return
	}
	rt.slot.refCount -= count
	if rt.slot.refCount < 0 {
		// This would indicate a scheduler accounting bug; keep the invariant
		// visible to ValidateInvariants instead of silently corrupting.
		rt.slot.refCount = 0
	}
}

// pickVRAMSlot chooses an empty slot or an LRU Ready victim with refcount 0
// and no queued demand (protected). It returns the slot to allocate and the
// victim slot to evict (nil when an empty slot is available).
func (p *Pool) pickVRAMSlot(protected map[AdapterID]bool) (alloc *vramSlot, victim *vramSlot) {
	for _, s := range p.vram {
		if s.adapter == "" {
			return s, nil
		}
	}
	for _, s := range p.vram {
		if s.state != AdapterReady || s.refCount != 0 {
			continue
		}
		if protected[s.adapter] {
			continue
		}
		if victim == nil || s.lastUsed < victim.lastUsed ||
			(s.lastUsed == victim.lastUsed && s.index < victim.index) {
			victim = s
		}
	}
	if victim != nil {
		return nil, victim
	}
	return nil, nil
}

func (p *Pool) evictVRAM(s *vramSlot, now Tick) AdapterID {
	victimID := s.adapter
	rt := p.adapters[victimID]

	s.state = AdapterEvicting
	if rt != nil {
		rt.state = AdapterEvicting
		rt.transitions = append(rt.transitions, Transition{
			Tick: now, From: AdapterReady, To: AdapterEvicting, Reason: "lru_eviction",
		})
	}
	p.record(now, EvEvictStarted, Event{
		Adapter: victimID, Slot: s.index, RefCount: s.refCount,
		From: AdapterReady, To: AdapterEvicting,
		Reason: "lru_eviction", Detail: fmt.Sprintf("refCount=%d lastUsed=%d", s.refCount, s.lastUsed),
	})

	// Eviction completes immediately in the deterministic model: the slot is
	// recycled and the adapter returns to Unloaded. The Evicting state is
	// preserved in the transition history and trace.
	s.adapter = ""
	s.state = AdapterUnloaded
	s.refCount = 0
	s.loadEnd = 0
	if rt != nil {
		rt.state = AdapterUnloaded
		rt.slot = nil
		rt.transitions = append(rt.transitions, Transition{
			Tick: now, From: AdapterEvicting, To: AdapterUnloaded, Reason: "eviction_completed",
		})
	}
	p.record(now, EvEvictCompleted, Event{
		Adapter: victimID, Slot: s.index, From: AdapterEvicting, To: AdapterUnloaded,
		Reason: "eviction_completed",
	})
	return victimID
}

// acquireHost ensures the adapter has a CPU host-cache slot and pins it for
// the duration of the upcoming VRAM transfer. Returns true when the weights
// were already host-resident (fast PCIe-only load).
func (p *Pool) acquireHost(id AdapterID, now Tick) (bool, error) {
	rt := p.adapters[id]
	if rt.hostIndex >= 0 {
		h := p.host[rt.hostIndex]
		h.lastUsed = now
		h.pins++
		return true, nil
	}

	var empty *hostSlot
	for _, h := range p.host {
		if h.adapter == "" {
			empty = h
			break
		}
	}
	if empty == nil {
		var victim *hostSlot
		for _, h := range p.host {
			if h.pins != 0 {
				continue
			}
			if victim == nil || h.lastUsed < victim.lastUsed ||
				(h.lastUsed == victim.lastUsed && p.hostIndex(h) < p.hostIndex(victim)) {
				victim = h
			}
		}
		if victim == nil {
			return false, ErrHostPinned
		}
		evicted := victim.adapter
		if evRT, ok := p.adapters[evicted]; ok {
			evRT.hostIndex = -1
		}
		p.record(now, EvHostCacheEvicted, Event{
			Adapter: evicted, Slot: p.hostIndex(victim), Reason: "host_lru",
			Detail: "CPU host cache LRU eviction",
		})
		victim.adapter = ""
		victim.pins = 0
		victim.lastUsed = 0
		empty = victim
	}
	idx := p.hostIndex(empty)
	empty.adapter = id
	empty.lastUsed = now
	empty.pins = 1
	rt.hostIndex = idx
	p.trackPeaks()
	return false, nil
}

func (p *Pool) hostIndex(h *hostSlot) int {
	for i, cand := range p.host {
		if cand == h {
			return i
		}
	}
	return -1
}

func (p *Pool) releaseHostPin(id AdapterID) {
	rt, ok := p.adapters[id]
	if !ok || rt.hostIndex < 0 {
		return
	}
	h := p.host[rt.hostIndex]
	if h.pins > 0 {
		h.pins--
	}
}

// StartLoad admits a cold adapter into a VRAM slot and drives the
// Unloaded -> Loading transition. It only evicts Ready slots with refcount
// zero (and no queued demand); when every slot is pinned or loading it
// returns ErrAllVRAMPinned and the caller must delay admission.
func (p *Pool) StartLoad(id AdapterID, now Tick, protected map[AdapterID]bool) (*LoadStartResult, error) {
	rt, ok := p.adapters[id]
	if !ok {
		return nil, fmt.Errorf("lora: unknown adapter %q", id)
	}
	if rt.state != AdapterUnloaded || rt.slot != nil {
		return nil, fmt.Errorf("lora: adapter %q is in state %s, cannot start load", id, rt.state)
	}

	alloc, victim := p.pickVRAMSlot(protected)
	if alloc == nil && victim == nil {
		return nil, ErrAllVRAMPinned
	}

	var evictedID AdapterID
	evictSlot := -1
	if victim != nil {
		evictSlot = victim.index
		evictedID = p.evictVRAM(victim, now)
		alloc = victim // the recycled slot is now empty
	}

	fromHost, err := p.acquireHost(id, now)
	if err != nil {
		// VRAM slot is already free (or a legal refcount-zero eviction ran);
		// the load simply remains delayed and retries on a later step.
		return nil, err
	}

	duration := p.cfg.loadDuration(rt.spec, fromHost)
	alloc.adapter = id
	alloc.state = AdapterLoading
	alloc.refCount = 0
	alloc.lastUsed = now
	alloc.loadEnd = now + duration

	rt.state = AdapterLoading
	rt.slot = alloc
	rt.loadStart = now
	rt.loadDur = duration
	rt.transitions = append(rt.transitions, Transition{
		Tick: now, From: AdapterUnloaded, To: AdapterLoading, Reason: "load_started",
	})
	p.trackPeaks()
	p.record(now, EvLoadStarted, Event{
		Adapter: id, Slot: alloc.index, From: AdapterUnloaded, To: AdapterLoading,
		Ticks: int64(duration), Reason: "pcie_load",
		Detail: fmt.Sprintf("duration=%d ticks fromHost=%v evicted=%s", duration, fromHost, evictedID),
	})
	return &LoadStartResult{
		Adapter:   id,
		Slot:      alloc.index,
		Start:     now,
		End:       now + duration,
		Duration:  duration,
		FromHost:  fromHost,
		Evicted:   evictedID,
		EvictSlot: evictSlot,
	}, nil
}

// CompleteLoadsDue advances every Loading adapter whose load end is <= now to
// Ready and records the load latency. Returns the completed adapter IDs in
// sorted order for deterministic event processing.
func (p *Pool) CompleteLoadsDue(now Tick) []AdapterID {
	var due []AdapterID
	for id, rt := range p.adapters {
		if rt.state == AdapterLoading && rt.slot != nil && now >= rt.slot.loadEnd {
			due = append(due, id)
		}
	}
	sort.Slice(due, func(i, j int) bool { return due[i] < due[j] })
	for _, id := range due {
		rt := p.adapters[id]
		slot := rt.slot
		latency := now - rt.loadStart
		if rt.loadDur > 0 {
			latency = rt.loadDur // scheduled duration is the tracked latency
		}
		slot.state = AdapterReady
		slot.loadEnd = 0
		slot.lastUsed = now
		rt.state = AdapterReady
		rt.transitions = append(rt.transitions, Transition{
			Tick: now, From: AdapterLoading, To: AdapterReady, Reason: "load_completed",
		})
		p.releaseHostPin(id)
		p.record(now, EvLoadCompleted, Event{
			Adapter: id, Slot: slot.index, From: AdapterLoading, To: AdapterReady,
			Ticks: int64(latency), Detail: fmt.Sprintf("load latency=%d ticks", latency),
		})
	}
	return due
}

// Snapshot returns a point-in-time copy of slot and cache state.
func (p *Pool) Snapshot(now Tick) Snapshot {
	snap := Snapshot{Tick: now}
	for _, s := range p.vram {
		snap.VRAM = append(snap.VRAM, SlotInfo{
			Index: s.index, Adapter: s.adapter, State: s.state,
			RefCount: s.refCount, LastUsed: s.lastUsed, LoadEnd: s.loadEnd,
		})
	}
	for i, h := range p.host {
		snap.Host = append(snap.Host, HostSlotInfo{
			Index: i, Adapter: h.adapter, Pins: h.pins, LastUsed: h.lastUsed,
		})
	}
	var ready []AdapterID
	for id, rt := range p.adapters {
		if rt.state == AdapterReady {
			ready = append(ready, id)
		}
	}
	sort.Slice(ready, func(i, j int) bool { return ready[i] < ready[j] })
	snap.ReadyAdapters = ready
	return snap
}

// checkConsistency validates slot/state/refcount invariants against the
// reference counts recomputed from active batches.
func (p *Pool) checkConsistency(expectedRefs map[AdapterID]int) error {
	var problems []string
	if len(p.vram) != p.cfg.MaxActiveLoRAs {
		problems = append(problems, fmt.Sprintf("vram slot count %d != config %d", len(p.vram), p.cfg.MaxActiveLoRAs))
	}
	for _, s := range p.vram {
		if s.refCount < 0 {
			problems = append(problems, fmt.Sprintf("slot %d adapter %s negative refcount %d", s.index, s.adapter, s.refCount))
		}
		switch s.state {
		case AdapterLoading, AdapterEvicting:
			if s.refCount != 0 {
				problems = append(problems, fmt.Sprintf("slot %d in state %s has refcount %d", s.index, s.state, s.refCount))
			}
		case AdapterUnloaded:
			if s.adapter != "" {
				problems = append(problems, fmt.Sprintf("slot %d Unloaded but holds adapter %s", s.index, s.adapter))
			}
		case AdapterReady:
			if s.adapter == "" {
				problems = append(problems, fmt.Sprintf("slot %d Ready without adapter", s.index))
			}
		}
		if s.adapter != "" {
			rt, ok := p.adapters[s.adapter]
			if !ok {
				problems = append(problems, fmt.Sprintf("slot %d references unknown adapter %s", s.index, s.adapter))
				continue
			}
			if rt.slot != s {
				problems = append(problems, fmt.Sprintf("adapter %s runtime slot mapping mismatch", s.adapter))
			}
			if rt.state != s.state {
				problems = append(problems, fmt.Sprintf("adapter %s state %s != slot state %s", s.adapter, rt.state, s.state))
			}
			if want := expectedRefs[s.adapter]; want != s.refCount {
				problems = append(problems, fmt.Sprintf("adapter %s refcount %d != active-batch references %d", s.adapter, s.refCount, want))
			}
		}
	}
	for id, rt := range p.adapters {
		if rt.state == AdapterUnloaded && rt.slot != nil {
			problems = append(problems, fmt.Sprintf("adapter %s Unloaded but still mapped to slot", id))
		}
		if rt.hostIndex >= 0 {
			if rt.hostIndex >= len(p.host) || p.host[rt.hostIndex].adapter != id {
				problems = append(problems, fmt.Sprintf("adapter %s host mapping mismatch", id))
			}
		}
	}
	hostUsed := 0
	for _, h := range p.host {
		if h.adapter != "" {
			hostUsed++
			if h.pins < 0 {
				problems = append(problems, fmt.Sprintf("host slot adapter %s negative pins", h.adapter))
			}
		}
	}
	if p.peakVRAM > p.cfg.MaxActiveLoRAs {
		problems = append(problems, fmt.Sprintf("peak VRAM usage %d exceeds cap %d", p.peakVRAM, p.cfg.MaxActiveLoRAs))
	}
	if p.peakHost > p.cfg.MaxHostLoRAs {
		problems = append(problems, fmt.Sprintf("peak host usage %d exceeds cap %d", p.peakHost, p.cfg.MaxHostLoRAs))
	}
	if len(problems) > 0 {
		return fmt.Errorf("lora invariant violation: %s", joinProblems(problems))
	}
	return nil
}

func joinProblems(ps []string) string {
	out := ""
	for i, p := range ps {
		if i > 0 {
			out += "; "
		}
		out += p
	}
	return out
}
