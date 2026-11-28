package zero3

import (
	"fmt"
	"math"
	"sort"
	"strings"
	"sync"
)

// EventType identifies an observable lifecycle transition.
type EventType string

const (
	EventAllGather EventType = "all_gather"
	EventAvailable EventType = "available"
	EventPartition EventType = "partition"
	EventPrefetch  EventType = "prefetch"
	EventEvict     EventType = "evict"
	EventAcquire   EventType = "acquire"
	EventRollback  EventType = "rollback"
)

// Event is emitted for lifecycle transitions.  Observations happen while the
// engine lock is held; an observer must not call back into the engine.
type Event struct {
	Type         EventType
	Parameter    string
	Rank         int
	State        ParamState
	Reason       string
	LiveElements int
	LiveParams   int
}

// Layer describes one scheduler entry.  Forward traversal visits layers in
// registration order and backward traversal visits them in reverse order.
type Layer struct {
	Index  int
	Name   string
	Params []string
}

// EngineStats is a point-in-time lifecycle snapshot.
type EngineStats struct {
	LiveParamElements int
	LiveParameters    int
	Available         int
	Inflight          int
	ActiveReferences  int
	PrefetchReserved  int
	Gathers           int
	Releases          int
	Evictions         int
}

type hookFrame struct {
	key      string
	layerIdx int
	names    []string
	grads    map[string][]float64
}

// Engine is a per-rank ZeRO-3 parameter lifecycle coordinator.
type Engine struct {
	mu sync.Mutex

	cfg  Config
	rank int
	dp   int

	params  map[string]*Parameter
	order   []string
	layers  []*Layer
	byLayer map[string]*Layer

	forwardPos  int
	backwardPos int
	phase       Phase

	framesForward  []*hookFrame
	framesBackward []*hookFrame

	liveElements int
	liveParams   int
	prefetchQ    []string
	useSeq       int

	gathers   int
	releases  int
	evictions int

	grads *GradManager

	// OnEvent, when set, receives lifecycle transitions.  It is called with
	// the engine lock held.
	OnEvent func(Event)
}

// New creates an engine using cfg.
func New(cfg Config) (*Engine, error) {
	return NewWithRank(cfg, cfg.Rank)
}

// NewEngine is an alias for New.
func NewEngine(cfg Config) (*Engine, error) { return New(cfg) }

// NewZeRO3 is an alias for New.
func NewZeRO3(cfg Config) (*Engine, error) { return New(cfg) }

// NewWithRank creates an engine for an explicit data-parallel rank.
func NewWithRank(cfg Config, rank int) (*Engine, error) {
	cfg = cfg.Normalized()
	if rank < 0 || rank >= cfg.DataParallelSize {
		return nil, fmt.Errorf("%w: rank %d is outside DP size %d", ErrInvalidConfig, rank, cfg.DataParallelSize)
	}
	grads, err := NewGradManagerForRank(cfg, rank, nil, nil)
	if err != nil {
		return nil, err
	}
	return &Engine{
		cfg:         cfg,
		rank:        rank,
		dp:          cfg.DataParallelSize,
		params:      make(map[string]*Parameter),
		byLayer:     make(map[string]*Layer),
		forwardPos:  0,
		backwardPos: -1,
		grads:       grads,
	}, nil
}

// Config returns the normalized engine configuration.
func (e *Engine) Config() Config { return e.cfg }

// Rank returns the local data-parallel rank.
func (e *Engine) Rank() int { return e.rank }

// DataParallelSize returns the size of the data-parallel group.
func (e *Engine) DataParallelSize() int { return e.dp }

// RegisterParameter registers a parameter.  Accepted forms are
// RegisterParameter(ParamSpec), RegisterParameter(name, numel), and
// RegisterParameter(*Parameter).  A missing numel defaults to one element.
func (e *Engine) RegisterParameter(args ...any) (*Parameter, error) {
	spec, p, err := parseParamRegistration(args...)
	if err != nil {
		return nil, err
	}

	e.mu.Lock()
	defer e.mu.Unlock()

	if _, ok := e.params[spec.Name]; ok {
		return nil, fmt.Errorf("%w: %q", ErrDuplicateParameter, spec.Name)
	}
	if spec.Name == "" {
		return nil, fmt.Errorf("%w: parameter name must not be empty", ErrInvalidConfig)
	}
	if spec.Numel < 0 {
		return nil, fmt.Errorf("%w: parameter %q has negative numel", ErrInvalidConfig, spec.Name)
	}

	if p == nil {
		p = NewParameter(spec.Name, spec.Numel, e.dp)
	} else {
		p.Name = spec.Name
		p.Numel = spec.Numel
		p.OwnerShards = Partition(spec.Numel, e.dp)
		if len(p.OwnerShards) > e.rank {
			p.LocalShard = p.OwnerShards[e.rank]
			p.OwnerRank = e.rank
		}
		p.State = NOT_AVAILABLE
		p.ReuseDistance = math.MaxInt
		p.LastUseSeq = -1
	}

	e.params[spec.Name] = p
	e.order = append(e.order, spec.Name)

	if err := e.grads.RegisterParameter(spec.Name, spec.Numel); err != nil {
		delete(e.params, spec.Name)
		e.order = e.order[:len(e.order)-1]
		return nil, err
	}
	return p, nil
}

// AddParameter is a convenience wrapper for RegisterParameter.
func (e *Engine) AddParameter(name string, numel int) (*Parameter, error) {
	return e.RegisterParameter(name, numel)
}

// RegisterParam is an alias for RegisterParameter.
func (e *Engine) RegisterParam(args ...any) (*Parameter, error) {
	return e.RegisterParameter(args...)
}

// MustAddParameter panics when registration fails.
func (e *Engine) MustAddParameter(name string, numel int) *Parameter {
	p, err := e.AddParameter(name, numel)
	if err != nil {
		panic(err)
	}
	return p
}

func parseParamRegistration(args ...any) (ParamSpec, *Parameter, error) {
	if len(args) == 0 {
		return ParamSpec{}, nil, fmt.Errorf("%w: no parameter supplied", ErrInvalidConfig)
	}
	switch v := args[0].(type) {
	case ParamSpec:
		return v, nil, nil
	case *ParamSpec:
		if v == nil {
			return ParamSpec{}, nil, fmt.Errorf("%w: nil parameter spec", ErrInvalidConfig)
		}
		return *v, nil, nil
	case *Parameter:
		if v == nil {
			return ParamSpec{}, nil, fmt.Errorf("%w: nil parameter", ErrInvalidConfig)
		}
		return ParamSpec{Name: v.Name, Numel: v.Numel}, v, nil
	case string:
		numel := 1
		if len(args) > 1 {
			n, ok := toInt(args[1])
			if !ok {
				return ParamSpec{}, nil, fmt.Errorf("%w: parameter numel must be an integer", ErrInvalidConfig)
			}
			numel = n
		}
		return ParamSpec{Name: v, Numel: numel}, nil, nil
	default:
		return ParamSpec{}, nil, fmt.Errorf("%w: unsupported parameter registration %T", ErrInvalidConfig, args[0])
	}
}

// Param looks up a parameter by name.
func (e *Engine) Param(name string) (*Parameter, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	p, ok := e.params[name]
	return p, ok
}

// GetParameter looks up a parameter and returns a descriptive error.
func (e *Engine) GetParameter(name string) (*Parameter, error) {
	p, ok := e.Param(name)
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
	}
	return p, nil
}

// MustParameter panics when a parameter is unknown.
func (e *Engine) MustParameter(name string) *Parameter {
	p, err := e.GetParameter(name)
	if err != nil {
		panic(err)
	}
	return p
}

// Parameters returns handles in registration order.
func (e *Engine) Parameters() []*Parameter {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]*Parameter, 0, len(e.order))
	for _, name := range e.order {
		out = append(out, e.params[name])
	}
	return out
}

// NumParameters returns the number of registered parameters.
func (e *Engine) NumParameters() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.order)
}

// TotalParameterElements returns the unsharded element count of the model.
func (e *Engine) TotalParameterElements() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	total := 0
	for _, name := range e.order {
		total += e.params[name].Numel
	}
	return total
}

// ParamsInState returns handles currently in state.
func (e *Engine) ParamsInState(state ParamState) []*Parameter {
	e.mu.Lock()
	defer e.mu.Unlock()
	var out []*Parameter
	for _, name := range e.order {
		if e.params[name].State == state {
			out = append(out, e.params[name])
		}
	}
	return out
}

// RegisterLayer registers a scheduler layer.  Accepted forms include
// RegisterLayer(name, params...), RegisterLayer([]string{...}), and
// RegisterLayer(*Layer).
func (e *Engine) RegisterLayer(args ...any) (*Layer, error) {
	layer, err := parseLayerRegistration(args...)
	if err != nil {
		return nil, err
	}

	e.mu.Lock()
	defer e.mu.Unlock()

	if layer.Name == "" {
		layer.Name = fmt.Sprintf("layer-%d", len(e.layers))
	}
	if _, ok := e.byLayer[layer.Name]; ok {
		return nil, fmt.Errorf("%w: %q", ErrDuplicateLayer, layer.Name)
	}
	for _, name := range layer.Params {
		if _, ok := e.params[name]; !ok {
			return nil, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
		}
	}

	layer.Index = len(e.layers)
	e.layers = append(e.layers, layer)
	e.byLayer[layer.Name] = layer
	e.backwardPos = len(e.layers) - 1
	return layer, nil
}

// AddLayer is a convenience wrapper around RegisterLayer.
func (e *Engine) AddLayer(name string, params ...string) *Layer {
	layer, err := e.RegisterLayer(name, params)
	if err != nil {
		panic(err)
	}
	return layer
}

// RegisterLayerSpec is an alias for RegisterLayer.
func (e *Engine) RegisterLayerSpec(args ...any) (*Layer, error) {
	return e.RegisterLayer(args...)
}

func parseLayerRegistration(args ...any) (*Layer, error) {
	if len(args) == 1 {
		switch v := args[0].(type) {
		case *Layer:
			if v == nil {
				return nil, fmt.Errorf("%w: nil layer", ErrInvalidConfig)
			}
			out := *v
			out.Params = append([]string(nil), v.Params...)
			return &out, nil
		case Layer:
			out := v
			out.Params = append([]string(nil), v.Params...)
			return &out, nil
		case []string:
			return &Layer{Params: dedupeStrings(v)}, nil
		}
	}

	out := &Layer{}
	start := 0
	if len(args) > 0 {
		if name, ok := args[0].(string); ok && len(args) > 1 {
			out.Name = name
			start = 1
		}
	}
	for _, arg := range args[start:] {
		switch v := arg.(type) {
		case string:
			out.Params = append(out.Params, v)
		case []string:
			out.Params = append(out.Params, v...)
		case *Layer:
			if v != nil {
				out.Params = append(out.Params, v.Params...)
			}
		default:
			return nil, fmt.Errorf("%w: unsupported layer parameter %T", ErrInvalidConfig, arg)
		}
	}
	out.Params = dedupeStrings(out.Params)
	return out, nil
}

// Layers returns the registered scheduler layers.
func (e *Engine) Layers() []*Layer {
	e.mu.Lock()
	defer e.mu.Unlock()
	return append([]*Layer(nil), e.layers...)
}

// PreHook schedules a forward pre-hook.  It acquires the current layer's
// parameters and starts look-ahead prefetch.  With no arguments it targets the
// current forward layer.
func (e *Engine) PreHook(args ...any) error {
	_, err := e.hook(PhaseForward, PreHookKind, args...)
	return err
}

// PostHook schedules a forward post-hook.  It releases module references and
// partitions parameters that are neither active nor prefetched.
func (e *Engine) PostHook(args ...any) error {
	_, err := e.hook(PhaseForward, PostHookKind, args...)
	return err
}

// PreHookForward is an explicit alias for PreHook.
func (e *Engine) PreHookForward(args ...any) error { return e.PreHook(args...) }

// PostHookForward is an explicit alias for PostHook.
func (e *Engine) PostHookForward(args ...any) error { return e.PostHook(args...) }

// ForwardPreHook is an alias for PreHook.
func (e *Engine) ForwardPreHook(args ...any) error { return e.PreHook(args...) }

// ForwardPostHook is an alias for PostHook.
func (e *Engine) ForwardPostHook(args ...any) error { return e.PostHook(args...) }

// PreHookBackward acquires parameters for a backward layer and prefetches the
// next lower layers.
func (e *Engine) PreHookBackward(args ...any) error {
	_, err := e.hook(PhaseBackward, PreHookKind, args...)
	return err
}

// PostHookBackward submits any gradient carried by args, releases the module
// reference, and only then partitions the parameter.
func (e *Engine) PostHookBackward(args ...any) error {
	_, err := e.hook(PhaseBackward, PostHookKind, args...)
	return err
}

// BackwardPreHook is an alias for PreHookBackward.
func (e *Engine) BackwardPreHook(args ...any) error { return e.PreHookBackward(args...) }

// BackwardPostHook is an alias for PostHookBackward.
func (e *Engine) BackwardPostHook(args ...any) error { return e.PostHookBackward(args...) }

// ForwardHook runs one complete forward layer hook.
func (e *Engine) ForwardHook(layer any) error {
	if err := e.PreHook(layer); err != nil {
		return err
	}
	return e.PostHook(layer)
}

// Forward is an alias for ForwardHook.
func (e *Engine) Forward(layer any) error { return e.ForwardHook(layer) }

// BackwardHook runs one complete backward layer hook.  Gradients are submitted
// before the post-hook releases the parameter.
func (e *Engine) BackwardHook(layer any, gradMaps ...map[string][]float64) error {
	if err := e.PreHookBackward(layer); err != nil {
		return err
	}
	for _, grads := range gradMaps {
		for name, grad := range grads {
			if err := e.AddGradient(name, grad); err != nil {
				return err
			}
		}
	}
	return e.PostHookBackward(layer)
}

// Backward is an alias for BackwardHook.
func (e *Engine) Backward(layer any, gradMaps ...map[string][]float64) error {
	return e.BackwardHook(layer, gradMaps...)
}

type parsedHook struct {
	names    []string
	layerIdx int
	grads    map[string][]float64
}

func (e *Engine) hook(phase Phase, kind HookKind, args ...any) ([]string, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.phase = phase

	parsed, err := e.parseHookArgsLocked(args...)
	if err != nil {
		return nil, err
	}

	var stack *[]*hookFrame
	if phase == PhaseForward {
		stack = &e.framesForward
	} else {
		stack = &e.framesBackward
	}

	if kind == PreHookKind {
		if parsed.layerIdx >= 0 {
			if phase == PhaseForward {
				e.forwardPos = parsed.layerIdx
			} else {
				e.backwardPos = parsed.layerIdx
			}
		} else if len(parsed.names) == 0 {
			idx := e.forwardPos
			if phase == PhaseBackward {
				idx = e.backwardPos
			}
			if idx >= 0 && idx < len(e.layers) {
				parsed.layerIdx = idx
				parsed.names = append([]string(nil), e.layers[idx].Params...)
			}
		}
		if len(parsed.names) == 0 {
			return nil, fmt.Errorf("%w: no parameters selected for %s %s-hook", ErrInvalidConfig, phase, kind)
		}

		parsed.names = dedupeStrings(parsed.names)
		if err := e.acquireLocked(parsed.names, phase); err != nil {
			return nil, err
		}

		frame := &hookFrame{
			key:      hookKey(parsed.names),
			layerIdx: parsed.layerIdx,
			names:    append([]string(nil), parsed.names...),
			grads:    parsed.grads,
		}
		*stack = append(*stack, frame)

		e.prefetchLocked(phase, parsed.layerIdx, parsed.names)
		return parsed.names, nil
	}

	// Post-hook: match an outstanding pre-hook frame when possible.
	var frame *hookFrame
	if len(parsed.names) > 0 {
		key := hookKey(dedupeStrings(parsed.names))
		for i := len(*stack) - 1; i >= 0; i-- {
			if (*stack)[i].key == key {
				frame = (*stack)[i]
				*stack = append((*stack)[:i], (*stack)[i+1:]...)
				break
			}
		}
	}
	if frame == nil && len(*stack) > 0 && len(parsed.names) == 0 {
		frame = (*stack)[len(*stack)-1]
		*stack = (*stack)[:len(*stack)-1]
	}
	if frame == nil && len(parsed.names) == 0 {
		idx := e.forwardPos
		if phase == PhaseBackward {
			idx = e.backwardPos
		}
		if idx >= 0 && idx < len(e.layers) {
			parsed.names = append([]string(nil), e.layers[idx].Params...)
			parsed.layerIdx = idx
		}
	}
	if len(parsed.names) == 0 && frame != nil {
		parsed.names = append([]string(nil), frame.names...)
		parsed.layerIdx = frame.layerIdx
	}
	if len(parsed.grads) == 0 && frame != nil && len(frame.grads) > 0 {
		parsed.grads = frame.grads
	}
	if len(parsed.names) == 0 && len(parsed.grads) > 0 {
		for name := range parsed.grads {
			if _, ok := e.params[name]; !ok {
				return nil, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
			}
			parsed.names = append(parsed.names, name)
		}
	}
	if len(parsed.names) == 0 {
		return nil, fmt.Errorf("%w: no parameters selected for %s %s-hook", ErrInvalidConfig, phase, kind)
	}
	if frame != nil {
		parsed.names = dedupeStrings(parsed.names)
	}

	if len(parsed.grads) > 0 {
		names := make([]string, 0, len(parsed.grads))
		for name := range parsed.grads {
			names = append(names, name)
		}
		sort.Strings(names)
		for _, name := range names {
			if err := e.addGradientLocked(name, parsed.grads[name]); err != nil {
				return nil, err
			}
		}
	}

	if err := e.releaseLocked(parsed.names, phase); err != nil {
		return nil, err
	}
	return parsed.names, nil
}

func (e *Engine) parseHookArgsLocked(args ...any) (parsedHook, error) {
	out := parsedHook{layerIdx: -1}
	for _, arg := range args {
		switch v := arg.(type) {
		case nil:
		case int:
			if v < 0 || v >= len(e.layers) {
				return out, fmt.Errorf("%w: layer index %d", ErrUnknownLayer, v)
			}
			out.layerIdx = v
			out.names = append(out.names, e.layers[v].Params...)
		case string:
			if layer, ok := e.byLayer[v]; ok {
				out.layerIdx = layer.Index
				out.names = append(out.names, layer.Params...)
			} else if _, ok := e.params[v]; ok {
				out.names = append(out.names, v)
			} else {
				return out, fmt.Errorf("%w: %q", ErrUnknownParameter, v)
			}
		case *Layer:
			if v == nil {
				return out, fmt.Errorf("%w: nil layer", ErrUnknownLayer)
			}
			out.layerIdx = v.Index
			out.names = append(out.names, v.Params...)
		case Layer:
			out.layerIdx = v.Index
			out.names = append(out.names, v.Params...)
		case *Parameter:
			if v == nil {
				return out, fmt.Errorf("%w: nil parameter", ErrUnknownParameter)
			}
			if _, ok := e.params[v.Name]; !ok {
				return out, fmt.Errorf("%w: %q", ErrUnknownParameter, v.Name)
			}
			out.names = append(out.names, v.Name)
		case []string:
			for _, name := range v {
				if _, ok := e.params[name]; !ok {
					return out, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
				}
				out.names = append(out.names, name)
			}
		case []*Parameter:
			for _, p := range v {
				if p == nil {
					continue
				}
				if _, ok := e.params[p.Name]; !ok {
					return out, fmt.Errorf("%w: %q", ErrUnknownParameter, p.Name)
				}
				out.names = append(out.names, p.Name)
			}
		case map[string][]float64:
			if out.grads == nil {
				out.grads = make(map[string][]float64, len(v))
			}
			for name, grad := range v {
				out.grads[name] = grad
			}
		case Gradients:
			if out.grads == nil {
				out.grads = make(map[string][]float64, len(v))
			}
			for name, grad := range v {
				out.grads[name] = grad
			}
		default:
			return out, fmt.Errorf("%w: unsupported hook argument %T", ErrInvalidConfig, arg)
		}
	}
	out.names = dedupeStrings(out.names)
	return out, nil
}

func (e *Engine) acquireLocked(names []string, phase Phase) error {
	// Complete any prefetches first so the budget calculation sees exactly the
	// final set of resident full parameters.
	e.waitGatherLocked()

	exclude := make(map[string]bool, len(names))
	for _, name := range names {
		exclude[name] = true
	}

	for _, name := range names {
		p := e.params[name]
		if p.State == NOT_AVAILABLE {
			if err := e.startGatherLocked(p, -1, exclude); err != nil {
				return err
			}
		}
	}
	e.waitGatherLocked()

	for _, name := range names {
		p := e.params[name]
		if p.State != AVAILABLE {
			return fmt.Errorf("%w: %q is %s", ErrParameterNotAvailable, name, p.State)
		}
		p.ActiveSubModuleCount++
		p.PrefetchRefCount = 0
		e.removePrefetchLocked(name)
		p.LastUseSeq = e.useSeq
		e.useSeq++
		if phase == PhaseForward {
			p.LastForwardSeq = p.LastUseSeq
		} else {
			p.LastBackwardSeq = p.LastUseSeq
		}
		p.ReuseDistance = e.reuseDistanceLocked(name, phase)
		e.emitLocked(EventAcquire, p, "module reference")
	}
	return nil
}

func (e *Engine) releaseLocked(names []string, phase Phase) error {
	for _, name := range names {
		p := e.params[name]
		if p.ActiveSubModuleCount > 0 {
			p.ActiveSubModuleCount--
		}
		p.ReuseDistance = e.reuseDistanceLocked(name, phase)
		e.emitLocked(EventPartition, p, "module released")
		if p.ActiveSubModuleCount == 0 && p.PrefetchRefCount == 0 {
			e.releaseIfIdleLocked(p, phase, "post-hook")
		}
	}
	return nil
}

func (e *Engine) releaseIfIdleLocked(p *Parameter, phase Phase, reason string) {
	if p.State != AVAILABLE || p.ActiveSubModuleCount > 0 || p.PrefetchRefCount > 0 {
		return
	}
	distance := e.reuseDistanceLocked(p.Name, phase)
	p.ReuseDistance = distance
	if e.cfg.MaxReuseDistance > 0 && distance != math.MaxInt && distance <= e.cfg.MaxReuseDistance {
		return
	}
	e.partitionLocked(p, reason)
}

func (e *Engine) partitionLocked(p *Parameter, reason string) {
	if p.State == NOT_AVAILABLE {
		return
	}
	if p.State == AVAILABLE || p.State == INFLIGHT {
		e.liveElements -= p.Numel
		e.liveParams--
	}
	if e.liveElements < 0 {
		e.liveElements = 0
	}
	if e.liveParams < 0 {
		e.liveParams = 0
	}
	p.State = NOT_AVAILABLE
	p.PrefetchRefCount = 0
	p.ReleaseCount++
	e.releases++
	e.removePrefetchLocked(p.Name)
	e.emitLocked(EventPartition, p, reason)
}

func (e *Engine) startGatherLocked(p *Parameter, minEvictDistance int, exclude map[string]bool) error {
	if p.State != NOT_AVAILABLE {
		return nil
	}
	if p.Numel == 0 {
		if err := e.makeRoomLocked(0, minEvictDistance, exclude); err != nil {
			return err
		}
		p.State = AVAILABLE
		e.liveParams++
		e.gathers++
		p.GatherCount++
		e.emitLocked(EventAllGather, p, "zero-sized")
		return nil
	}
	if err := e.makeRoomLocked(p.Numel, minEvictDistance, exclude); err != nil {
		return err
	}
	p.State = INFLIGHT
	e.liveElements += p.Numel
	e.liveParams++
	e.gathers++
	p.GatherCount++
	e.emitLocked(EventAllGather, p, "all-gather")
	return nil
}

func (e *Engine) makeRoomLocked(needElements, minEvictDistance int, exclude map[string]bool) error {
	if needElements < 0 {
		return fmt.Errorf("%w: negative gather size", ErrInvalidConfig)
	}
	if limit := e.cfg.liveElementLimit(); limit > 0 && needElements > limit {
		return fmt.Errorf("%w: parameter needs %d elements, limit is %d", ErrLiveParameterBudget, needElements, limit)
	}

	for {
		needCount := 0
		overElements := e.cfg.liveElementLimit() > 0 && e.liveElements+needElements > e.cfg.liveElementLimit()
		if e.cfg.MaxLiveParamCount > 0 && e.liveParams+1 > e.cfg.MaxLiveParamCount {
			needCount = 1
		}
		if !overElements && needCount == 0 {
			return nil
		}

		candidate := e.selectEvictionLocked(minEvictDistance, exclude)
		if candidate == nil {
			return fmt.Errorf("%w: need %d elements, live %d, no idle eviction candidate",
				ErrLiveParameterBudget, needElements, e.liveElements)
		}
		e.evictions++
		candidate.EvictionCount++
		e.emitLocked(EventEvict, candidate, fmt.Sprintf("reuse_distance=%d", candidate.ReuseDistance))
		e.partitionLocked(candidate, "budget eviction")
	}
}

func (e *Engine) selectEvictionLocked(minEvictDistance int, exclude map[string]bool) *Parameter {
	var best *Parameter
	bestDistance := -1
	bestOrder := -1
	for idx, name := range e.order {
		if exclude != nil && exclude[name] {
			continue
		}
		p := e.params[name]
		if p.State != AVAILABLE || p.ActiveSubModuleCount > 0 {
			continue
		}
		distance := e.reuseDistanceLocked(name, e.currentPhaseLocked())
		if minEvictDistance >= 0 && distance <= minEvictDistance {
			continue
		}
		if distance > bestDistance ||
			(distance == bestDistance && best != nil && p.LastUseSeq < best.LastUseSeq) ||
			(distance == bestDistance && best == nil) ||
			(distance == bestDistance && best != nil && p.LastUseSeq == best.LastUseSeq && idx > bestOrder) {
			best = p
			bestDistance = distance
			bestOrder = idx
		}
	}
	if best != nil {
		best.ReuseDistance = bestDistance
	}
	return best
}

func (e *Engine) currentPhaseLocked() Phase {
	return e.phase
}

func (e *Engine) prefetchLocked(phase Phase, currentLayer int, current []string) {
	maxCount := e.cfg.PrefetchBucketSize
	maxElements := e.cfg.PrefetchBucketElements
	if maxCount == 0 && maxElements == 0 {
		// Even with no prefetch window, a future use of an actively held tied
		// weight gets a reservation so a sibling module cannot release it.
		e.reserveTiedLocked(phase, currentLayer)
		return
	}

	currentExclude := make(map[string]bool, len(current))
	for _, name := range current {
		currentExclude[name] = true
	}

	count := 0
	elements := 0
	for _, name := range e.upcomingLocked(phase, currentLayer) {
		p := e.params[name]
		distance := e.reuseDistanceLocked(name, phase)
		if e.cfg.MaxReuseDistance > 0 && distance != math.MaxInt && distance > e.cfg.MaxReuseDistance {
			continue
		}

		// A tied parameter already active in a sibling module is pinned until
		// its later use.  The reservation does not consume look-ahead budget.
		if p.ActiveSubModuleCount > 0 {
			if p.PrefetchRefCount == 0 {
				p.PrefetchRefCount = 1
				e.prefetchQ = append(e.prefetchQ, name)
				e.emitLocked(EventPrefetch, p, "tied reservation")
			}
			continue
		}
		if p.PrefetchRefCount > 0 {
			continue
		}
		if maxCount > 0 && count >= maxCount {
			break
		}
		if maxElements > 0 && elements+p.Numel > maxElements {
			break
		}

		switch p.State {
		case AVAILABLE:
			if _, ok := e.params[name]; ok {
				p.PrefetchRefCount = 1
				e.prefetchQ = append(e.prefetchQ, name)
				count++
				elements += p.Numel
				e.emitLocked(EventPrefetch, p, "already available")
			}
		case INFLIGHT:
			p.PrefetchRefCount = 1
			e.prefetchQ = append(e.prefetchQ, name)
			count++
			elements += p.Numel
			e.emitLocked(EventPrefetch, p, "already in flight")
		case NOT_AVAILABLE:
			if err := e.startGatherLocked(p, distance, currentExclude); err != nil {
				// Prefetch is opportunistic.  Required gathers still return
				// ErrLiveParameterBudget.
				continue
			}
			p.PrefetchRefCount = 1
			e.prefetchQ = append(e.prefetchQ, name)
			count++
			elements += p.Numel
			e.emitLocked(EventPrefetch, p, "look-ahead")
		}
	}
}

func (e *Engine) reserveTiedLocked(phase Phase, currentLayer int) {
	current := e.currentNamesLocked(phase, currentLayer)
	active := make(map[string]bool, len(current))
	for _, name := range current {
		if p := e.params[name]; p.ActiveSubModuleCount > 0 {
			active[name] = true
		}
	}
	if len(active) == 0 {
		return
	}
	for _, name := range e.upcomingLocked(phase, currentLayer) {
		if !active[name] {
			continue
		}
		p := e.params[name]
		if p.PrefetchRefCount == 0 {
			p.PrefetchRefCount = 1
			e.prefetchQ = append(e.prefetchQ, name)
			e.emitLocked(EventPrefetch, p, "tied reservation")
		}
	}
}

func (e *Engine) currentNamesLocked(phase Phase, idx int) []string {
	if idx >= 0 && idx < len(e.layers) {
		return e.layers[idx].Params
	}
	return nil
}

func (e *Engine) upcomingLocked(phase Phase, currentLayer int) []string {
	if len(e.layers) == 0 {
		return nil
	}
	var out []string
	seen := make(map[string]bool)
	if phase == PhaseForward {
		start := currentLayer + 1
		if currentLayer < 0 {
			start = e.forwardPos
		}
		for i := start; i < len(e.layers); i++ {
			for _, name := range e.layers[i].Params {
				if !seen[name] {
					seen[name] = true
					out = append(out, name)
				}
			}
		}
		return out
	}
	start := currentLayer - 1
	if currentLayer < 0 {
		start = e.backwardPos
	}
	for i := start; i >= 0; i-- {
		for _, name := range e.layers[i].Params {
			if !seen[name] {
				seen[name] = true
				out = append(out, name)
			}
		}
	}
	return out
}

func (e *Engine) reuseDistanceLocked(name string, phase Phase) int {
	if len(e.layers) == 0 {
		return math.MaxInt
	}
	pos := e.forwardPos
	if phase == PhaseBackward {
		pos = e.backwardPos
	}
	if pos < 0 {
		return math.MaxInt
	}
	best := math.MaxInt
	if phase == PhaseForward {
		for i := pos + 1; i < len(e.layers); i++ {
			if containsString(e.layers[i].Params, name) {
				if d := i - pos; d < best {
					best = d
				}
			}
		}
		return best
	}
	for i := pos - 1; i >= 0; i-- {
		if containsString(e.layers[i].Params, name) {
			if d := pos - i; d < best {
				best = d
			}
		}
	}
	return best
}

// WaitGather completes every INFLIGHT AllGather and transitions parameters to
// AVAILABLE.  It is the AllGather stream barrier.
func (e *Engine) WaitGather() {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.waitGatherLocked()
}

// StartAllGather issues an AllGather for the named parameters (or every
// parameter when no name is supplied).  The copies remain INFLIGHT until
// WaitGather.
func (e *Engine) StartAllGather(names ...string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	targets, err := e.resolveNamesLocked(names)
	if err != nil {
		return err
	}
	exclude := make(map[string]bool, len(targets))
	for _, name := range targets {
		exclude[name] = true
	}
	for _, name := range targets {
		if err := e.startGatherLocked(e.params[name], -1, exclude); err != nil {
			return err
		}
	}
	return nil
}

// AllGather performs the gather and its completion barrier, leaving every
// named parameter AVAILABLE.  With no names it gathers the whole model.
func (e *Engine) AllGather(names ...string) error {
	if err := e.StartAllGather(names...); err != nil {
		return err
	}
	e.WaitGather()
	return nil
}

// Partition directly releases named parameters (or every idle parameter).
// Active, prefetched, and INFLIGHT parameters are never released.
func (e *Engine) Partition(names ...string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	targets, err := e.resolveNamesLocked(names)
	if err != nil {
		return err
	}
	for _, name := range targets {
		p := e.params[name]
		if p.ActiveSubModuleCount > 0 || p.PrefetchRefCount > 0 || p.State == INFLIGHT {
			return fmt.Errorf("%w: %q", ErrParameterInUse, name)
		}
	}
	for _, name := range targets {
		e.partitionLocked(e.params[name], "explicit partition")
	}
	return nil
}

func (e *Engine) resolveNamesLocked(names []string) ([]string, error) {
	if len(names) == 0 {
		return append([]string(nil), e.order...), nil
	}
	out := make([]string, 0, len(names))
	seen := make(map[string]bool, len(names))
	for _, name := range names {
		if _, ok := e.params[name]; !ok {
			return nil, fmt.Errorf("%w: %q", ErrUnknownParameter, name)
		}
		if !seen[name] {
			seen[name] = true
			out = append(out, name)
		}
	}
	return out, nil
}

// CompletePrefetch is an alias for WaitGather.
func (e *Engine) CompletePrefetch() { e.WaitGather() }

// Barrier is an alias for WaitGather.
func (e *Engine) Barrier() { e.WaitGather() }

func (e *Engine) waitGatherLocked() {
	for _, name := range e.order {
		p := e.params[name]
		if p.State == INFLIGHT {
			p.State = AVAILABLE
			e.emitLocked(EventAvailable, p, "all-gather complete")
		}
	}
}

func (e *Engine) removePrefetchLocked(name string) {
	for i, n := range e.prefetchQ {
		if n == name {
			e.prefetchQ = append(e.prefetchQ[:i], e.prefetchQ[i+1:]...)
			return
		}
	}
}

// PrefetchQueue returns the parameters currently held by look-ahead
// reservations, in reservation order.
func (e *Engine) PrefetchQueue() []string {
	e.mu.Lock()
	defer e.mu.Unlock()
	return append([]string(nil), e.prefetchQ...)
}

// Prefetch starts a look-ahead gather for the parameters after layer without
// acquiring a module reference.  With no argument it uses the current forward
// cursor.
func (e *Engine) Prefetch(args ...any) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	parsed, err := e.parseHookArgsLocked(args...)
	if err != nil {
		return err
	}
	idx := parsed.layerIdx
	if idx < 0 {
		idx = e.forwardPos
	}
	e.phase = PhaseForward
	e.prefetchLocked(PhaseForward, idx, nil)
	return nil
}

// PrefetchBackward is the backward-direction form of Prefetch.
func (e *Engine) PrefetchBackward(args ...any) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	parsed, err := e.parseHookArgsLocked(args...)
	if err != nil {
		return err
	}
	idx := parsed.layerIdx
	if idx < 0 {
		idx = e.backwardPos
	}
	e.phase = PhaseBackward
	e.prefetchLocked(PhaseBackward, idx, nil)
	return nil
}

// StateOf returns a parameter's state.
func (e *Engine) StateOf(name string) (ParamState, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	p, ok := e.params[name]
	if !ok {
		return NOT_AVAILABLE, false
	}
	return p.State, true
}

// State returns a parameter's state, or NOT_AVAILABLE when unknown.
func (e *Engine) State(name string) ParamState {
	state, _ := e.StateOf(name)
	return state
}

// ActiveCount returns the active sub-module reference count.
func (e *Engine) ActiveCount(name string) int {
	e.mu.Lock()
	defer e.mu.Unlock()
	if p, ok := e.params[name]; ok {
		return p.ActiveSubModuleCount
	}
	return 0
}

// PrefetchReserved reports whether a look-ahead reservation is held.
func (e *Engine) PrefetchReserved(name string) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	p, ok := e.params[name]
	return ok && p.PrefetchRefCount > 0
}

// LiveParamElements is the real-time ledger of full-parameter elements
// resident as AVAILABLE or INFLIGHT.
func (e *Engine) LiveParamElements() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.liveElements
}

// LiveParameters returns the count of full parameters resident.
func (e *Engine) LiveParameters() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.liveParams
}

// LiveParameterCount is an alias for LiveParameters.
func (e *Engine) LiveParameterCount() int { return e.LiveParameters() }

// LiveElements is an alias for LiveParamElements.
func (e *Engine) LiveElements() int { return e.LiveParamElements() }

// GetLiveParamElements is an accessor alias for LiveParamElements.
func (e *Engine) GetLiveParamElements() int { return e.LiveParamElements() }

// GetLiveParameters is an accessor alias for LiveParameters.
func (e *Engine) GetLiveParameters() int { return e.LiveParameters() }

// Stats returns a lifecycle snapshot.
func (e *Engine) Stats() EngineStats {
	e.mu.Lock()
	defer e.mu.Unlock()
	s := EngineStats{
		LiveParamElements: e.liveElements,
		LiveParameters:    e.liveParams,
		Gathers:           e.gathers,
		Releases:          e.releases,
		Evictions:         e.evictions,
	}
	for _, name := range e.order {
		p := e.params[name]
		switch p.State {
		case AVAILABLE:
			s.Available++
		case INFLIGHT:
			s.Inflight++
		}
		s.ActiveReferences += p.ActiveSubModuleCount
		if p.PrefetchRefCount > 0 {
			s.PrefetchReserved++
		}
	}
	return s
}

// Ledger returns the current lifecycle snapshot.
func (e *Engine) Ledger() EngineStats { return e.Stats() }

// AllNotAvailable reports whether every parameter has been partitioned.
func (e *Engine) AllNotAvailable() bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	for _, name := range e.order {
		if e.params[name].State != NOT_AVAILABLE {
			return false
		}
	}
	return true
}

// CheckInvariants verifies the live-element ledger and reference accounting.
func (e *Engine) CheckInvariants() error {
	e.mu.Lock()
	defer e.mu.Unlock()

	elements := 0
	count := 0
	for _, name := range e.order {
		p := e.params[name]
		if p.ActiveSubModuleCount < 0 || p.PrefetchRefCount < 0 {
			return fmt.Errorf("zero3: negative reference count on %q", name)
		}
		if p.State == AVAILABLE || p.State == INFLIGHT {
			elements += p.Numel
			count++
		} else if p.State != NOT_AVAILABLE {
			return fmt.Errorf("zero3: invalid state %d on %q", p.State, name)
		}
		if p.State == NOT_AVAILABLE && p.PrefetchRefCount > 0 {
			return fmt.Errorf("zero3: partitioned %q still has a prefetch reservation", name)
		}
	}
	if elements != e.liveElements {
		return fmt.Errorf("zero3: live element ledger is %d, actual %d", e.liveElements, elements)
	}
	if count != e.liveParams {
		return fmt.Errorf("zero3: live parameter ledger is %d, actual %d", e.liveParams, count)
	}
	if limit := e.cfg.liveElementLimit(); limit > 0 && e.liveElements > limit {
		return fmt.Errorf("zero3: live elements %d exceed max %d", e.liveElements, limit)
	}
	if e.cfg.MaxLiveParamCount > 0 && e.liveParams > e.cfg.MaxLiveParamCount {
		return fmt.Errorf("zero3: live params %d exceed max %d", e.liveParams, e.cfg.MaxLiveParamCount)
	}
	return nil
}

// ReleaseAll partitions every parameter and clears active/prefetch references.
// It is the cleanup primitive used by rollback.
func (e *Engine) ReleaseAll() {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.releaseAllLocked()
}

func (e *Engine) releaseAllLocked() {
	for _, name := range e.order {
		p := e.params[name]
		if p.State == AVAILABLE || p.State == INFLIGHT {
			p.ReleaseCount++
			e.releases++
			e.emitLocked(EventPartition, p, "release all")
		}
		p.State = NOT_AVAILABLE
		p.ActiveSubModuleCount = 0
		p.PrefetchRefCount = 0
		p.ReuseDistance = math.MaxInt
	}
	e.liveElements = 0
	e.liveParams = 0
	e.prefetchQ = nil
	e.framesForward = nil
	e.framesBackward = nil
}

// AbortStep rolls back the lifecycle and gradient state after an exception.
func (e *Engine) AbortStep() {
	e.mu.Lock()
	e.releaseAllLocked()
	e.forwardPos = 0
	if len(e.layers) > 0 {
		e.backwardPos = len(e.layers) - 1
	} else {
		e.backwardPos = -1
	}
	e.useSeq = 0
	for _, name := range e.order {
		e.params[name].GradReady = false
	}
	e.mu.Unlock()
	if e.grads != nil {
		e.grads.Reset()
	}
	e.mu.Lock()
	for _, name := range e.order {
		e.emitLocked(EventRollback, e.params[name], "step aborted")
	}
	e.mu.Unlock()
}

// RollbackStep is an alias for AbortStep.
func (e *Engine) RollbackStep() { e.AbortStep() }

// Reset clears both lifecycle and gradient working state after an exception.
func (e *Engine) Reset() { e.AbortStep() }

// ReleaseParameter force-partitions one parameter.  It is primarily a
// diagnostic/rollback helper; normal code should use post-hooks so active
// references are respected.
func (e *Engine) ReleaseParameter(name string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	p, ok := e.params[name]
	if !ok {
		return fmt.Errorf("%w: %q", ErrUnknownParameter, name)
	}
	p.ActiveSubModuleCount = 0
	p.PrefetchRefCount = 0
	e.partitionLocked(p, "explicit release")
	return nil
}

// RunStep executes fn and rolls the engine back if fn returns an error or
// panics.
func (e *Engine) RunStep(fn func() error) (err error) {
	defer func() {
		if r := recover(); r != nil {
			e.AbortStep()
			err = fmt.Errorf("zero3: step panicked: %v", r)
		} else if err != nil {
			e.AbortStep()
		}
	}()
	err = fn()
	return err
}

// Gradients returns the engine's gradient manager.
func (e *Engine) Gradients() *GradManager { return e.grads }

// AddGradient submits a full local gradient for a parameter.  When the engine
// owns the parameter lifecycle, the copy must be AVAILABLE unless
// AllowGradientWithoutLiveParameter is set.
func (e *Engine) AddGradient(name string, grad []float64) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.addGradientLocked(name, grad)
}

// AccumulateGrad is an alias for AddGradient.
func (e *Engine) AccumulateGrad(name string, grad []float64) error {
	return e.AddGradient(name, grad)
}

func (e *Engine) addGradientLocked(name string, grad []float64) error {
	p, ok := e.params[name]
	if !ok {
		return fmt.Errorf("%w: %q", ErrUnknownParameter, name)
	}
	if !e.cfg.AllowGradientWithoutLiveParameter && p.State != AVAILABLE {
		return fmt.Errorf("%w: gradient for %q while %s", ErrParameterNotAvailable, name, p.State)
	}
	if err := e.grads.AddGradient(name, grad); err != nil {
		return err
	}
	p.GradientAdds++
	p.GradReady = true
	return nil
}

func (e *Engine) emitLocked(kind EventType, p *Parameter, reason string) {
	if e.OnEvent == nil || p == nil {
		return
	}
	e.OnEvent(Event{
		Type:         kind,
		Parameter:    p.Name,
		Rank:         e.rank,
		State:        p.State,
		Reason:       reason,
		LiveElements: e.liveElements,
		LiveParams:   e.liveParams,
	})
}

func hookKey(names []string) string {
	cp := append([]string(nil), names...)
	sort.Strings(cp)
	return strings.Join(cp, "\x00")
}

func containsString(xs []string, target string) bool {
	for _, s := range xs {
		if s == target {
			return true
		}
	}
	return false
}

func dedupeStrings(in []string) []string {
	if len(in) < 2 {
		return in
	}
	out := make([]string, 0, len(in))
	seen := make(map[string]bool, len(in))
	for _, s := range in {
		if !seen[s] {
			seen[s] = true
			out = append(out, s)
		}
	}
	return out
}

func toInt(v any) (int, bool) {
	switch n := v.(type) {
	case int:
		return n, true
	case int8:
		return int(n), true
	case int16:
		return int(n), true
	case int32:
		return int(n), true
	case int64:
		return int(n), true
	case uint:
		return int(n), true
	case uint8:
		return int(n), true
	case uint16:
		return int(n), true
	case uint32:
		return int(n), true
	case uint64:
		return int(n), true
	default:
		return 0, false
	}
}
