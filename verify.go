package zero3

import (
	"fmt"
	"strings"
)

// VerificationReport is the result of an exact multi-rank conservation check.
type VerificationReport struct {
	DP              int
	MicroSteps      int
	AllNotAvailable bool
	ShardsMatch     bool
	PerParameter    map[string]bool
	MaxAbsDiff      float64
	Errors          []string
}

// OK reports whether lifecycle cleanup and numerical conservation both hold.
func (r *VerificationReport) OK() bool {
	return r != nil && r.AllNotAvailable && r.ShardsMatch && len(r.Errors) == 0
}

// Err returns a verification error, or nil when the report is clean.
func (r *VerificationReport) Err() error {
	if r.OK() {
		return nil
	}
	if r == nil {
		return fmt.Errorf("%w: nil report", ErrVerification)
	}
	if len(r.Errors) == 0 {
		return fmt.Errorf("%w: conservation check failed", ErrVerification)
	}
	return fmt.Errorf("%w: %s", ErrVerification, strings.Join(r.Errors, "; "))
}

func (r *VerificationReport) String() string {
	if r == nil {
		return "<nil>"
	}
	return fmt.Sprintf("dp=%d micro_steps=%d all_not_available=%v shards_match=%v max_abs_diff=%g",
		r.DP, r.MicroSteps, r.AllNotAvailable, r.ShardsMatch, r.MaxAbsDiff)
}

// DPGroup is a complete in-process data-parallel simulation: one lifecycle
// engine and one gradient manager per rank.
type DPGroup = DPGradientGroup

// NewDPSimulation constructs engines and gradient managers for every rank.
func NewDPSimulation(cfg Config, specs []ParamSpec) (*DPGroup, error) {
	group, err := NewDPGradientGroup(cfg, specs)
	if err != nil {
		return nil, err
	}
	engines := make([]*Engine, group.dp)
	for rank := 0; rank < group.dp; rank++ {
		e, err := NewWithRank(group.cfg, rank)
		if err != nil {
			return nil, err
		}
		for _, spec := range specs {
			if _, err := e.RegisterParameter(spec); err != nil {
				return nil, err
			}
		}
		engines[rank] = e
	}
	if err := group.AttachEngines(engines); err != nil {
		return nil, err
	}
	return group, nil
}

// NewDPGroupWithEngines is an alias for NewDPSimulation.
func NewDPGroupWithEngines(cfg Config, specs []ParamSpec) (*DPGroup, error) {
	return NewDPSimulation(cfg, specs)
}

// RegisterLayerAll registers the same scheduler layer on every attached
// engine.
func (g *DPGradientGroup) RegisterLayerAll(name string, params ...string) error {
	for _, e := range g.Engines() {
		if _, err := e.RegisterLayer(name, params); err != nil {
			return err
		}
	}
	return nil
}

func (g *DPGradientGroup) ensureLayerLayout() error {
	engines := g.Engines()
	if len(engines) == 0 {
		return nil
	}
	if len(engines[0].Layers()) > 0 {
		for rank, e := range engines[1:] {
			if len(e.Layers()) != len(engines[0].Layers()) {
				return fmt.Errorf("%w: rank %d layer count differs", ErrInvalidConfig, rank+1)
			}
		}
		return nil
	}
	names := make([]string, 0, len(g.specs))
	for _, spec := range g.specs {
		names = append(names, spec.Name)
	}
	for _, e := range engines {
		if _, err := e.RegisterLayer("all", names); err != nil {
			return err
		}
	}
	return nil
}

// RunFullStep drives one complete forward/backward micro-step on every
// attached engine and then advances the gradient accumulator.  perRank is
// indexed by rank.  A gradient map entry is the full local contribution for
// that parameter; tied uses are counted once because the map already
// represents the summed local gradient.
func (g *DPGradientGroup) RunFullStep(perRank []Gradients) (MicroStepResult, error) {
	if len(perRank) != g.dp {
		return MicroStepResult{}, fmt.Errorf("%w: got %d rank gradient maps, want %d",
			ErrInvalidConfig, len(perRank), g.dp)
	}
	engines := g.Engines()
	if len(engines) == 0 {
		return g.RunStep(perRank)
	}
	if err := g.ensureLayerLayout(); err != nil {
		return MicroStepResult{}, err
	}
	layers := engines[0].Layers()

	for rank, e := range engines {
		for i := range layers {
			if err := e.PreHook(i); err != nil {
				return MicroStepResult{}, fmt.Errorf("zero3: rank %d forward pre-hook %d: %w", rank, i, err)
			}
			if err := e.PostHook(i); err != nil {
				return MicroStepResult{}, fmt.Errorf("zero3: rank %d forward post-hook %d: %w", rank, i, err)
			}
		}
	}

	for rank, e := range engines {
		added := make(map[string]bool)
		for i := len(layers) - 1; i >= 0; i-- {
			if err := e.PreHookBackward(i); err != nil {
				return MicroStepResult{}, fmt.Errorf("zero3: rank %d backward pre-hook %d: %w", rank, i, err)
			}
			for _, name := range layers[i].Params {
				if added[name] {
					continue
				}
				if grad, ok := perRank[rank][name]; ok {
					if err := e.AddGradient(name, grad); err != nil {
						return MicroStepResult{}, fmt.Errorf("zero3: rank %d gradient %q: %w", rank, name, err)
					}
					added[name] = true
				}
			}
			if err := e.PostHookBackward(i); err != nil {
				return MicroStepResult{}, fmt.Errorf("zero3: rank %d backward post-hook %d: %w", rank, i, err)
			}
		}
	}

	result, err := g.Advance()
	if err != nil {
		return result, err
	}
	if result.Final {
		g.ReleaseAllEngines()
	}
	return result, nil
}

// RunLifecycleStep is an alias for RunFullStep.
func (g *DPGradientGroup) RunLifecycleStep(perRank []Gradients) (MicroStepResult, error) {
	return g.RunFullStep(perRank)
}

// FinishStep forces any unfinished accumulation cycle to flush, releases all
// engines, and verifies exact numerical conservation.
func (g *DPGradientGroup) FinishStep() (*VerificationReport, error) {
	pending := false
	for _, m := range g.Managers() {
		if m.HasPending() {
			pending = true
			break
		}
	}
	if pending {
		if err := g.Flush(); err != nil {
			return nil, err
		}
	}
	g.ReleaseAllEngines()
	return g.Verify()
}

// RunDPStep executes one complete data-parallel step and returns the exact
// conservation report.  The baseline is independently reconstructed by
// summing each rank's full local gradient snapshots; the observed value is the
// concatenation of the owner shards produced by ReduceScatter.
func RunDPStep(cfg Config, specs []ParamSpec, perRank []Gradients) (*VerificationReport, error) {
	group, err := NewDPSimulation(cfg, specs)
	if err != nil {
		return nil, err
	}
	if _, err := group.RunFullStep(perRank); err != nil {
		group.Reset()
		return nil, err
	}
	return group.FinishStep()
}

// RunDPAccumulation executes multiple micro-steps and verifies the optimizer
// step boundary.  steps is indexed by micro-step and then rank.
func RunDPAccumulation(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	group, err := NewDPSimulation(cfg, specs)
	if err != nil {
		return nil, err
	}
	for i, perRank := range steps {
		if _, err := group.RunFullStep(perRank); err != nil {
			group.Reset()
			return nil, fmt.Errorf("zero3: micro-step %d: %w", i, err)
		}
	}
	return group.FinishStep()
}

// VerifyDPNumerics is an alias for RunDPAccumulation.
func VerifyDPNumerics(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	return RunDPAccumulation(cfg, specs, steps)
}

// VerifyNumericalConservation is an alias for RunDPAccumulation.
func VerifyNumericalConservation(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	return RunDPAccumulation(cfg, specs, steps)
}

// RunConservationStep is an alias for RunDPStep.
func RunConservationStep(cfg Config, specs []ParamSpec, perRank []Gradients) (*VerificationReport, error) {
	return RunDPStep(cfg, specs, perRank)
}
