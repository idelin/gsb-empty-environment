// Package pipeline generates deadlock-free micro-batch execution plans for
// pipeline-parallel model training and ships an embedded discrete-event
// simulator that validates them.
//
// Three scheduling strategies are supported:
//
//   - GPipe: every rank executes all M forwards before any backward.
//   - One-Forward-One-Backward (1F1B): standard bubble-optimal schedule with a
//     single virtual stage per rank (V == 1).
//   - Interleaved 1F1B: each rank owns V virtual stages (model chunks), which
//     shrinks the bubble fraction by a factor of V.
//
// The package has no third-party dependencies.
package pipeline

import (
	"errors"
	"fmt"
)

// Strategy selects a pipeline scheduling algorithm.
type Strategy int

const (
	// GPipe runs the full forward sweep of every micro-batch before the
	// backward sweep begins.
	GPipe Strategy = iota

	// OneF1B is the standard one-forward-one-backward schedule (V must be 1).
	OneF1B

	// Interleaved1F1B is the interleaved 1F1B schedule (V must be >= 2).
	Interleaved1F1B
)

// String returns the canonical name of the strategy.
func (s Strategy) String() string {
	switch s {
	case GPipe:
		return "GPipe"
	case OneF1B:
		return "1F1B"
	case Interleaved1F1B:
		return "Interleaved1F1B"
	default:
		return fmt.Sprintf("Strategy(%d)", int(s))
	}
}

// ActionKind enumerates the exact actions that appear in a rank's ordered plan.
type ActionKind int

const (
	// Forward computes micro-batch MB on virtual stage V.
	Forward ActionKind = iota
	// Backward computes the backward pass of micro-batch MB on virtual stage V.
	Backward
	// SendForward pushes activations toward the next (deeper) pipeline stage.
	SendForward
	// RecvForward receives activations from the previous (shallower) stage.
	RecvForward
	// SendBackward pushes input gradients toward the previous stage.
	SendBackward
	// RecvBackward receives input gradients from the next (deeper) stage.
	RecvBackward
)

// String returns the canonical name of an action kind.
func (k ActionKind) String() string {
	switch k {
	case Forward:
		return "Forward"
	case Backward:
		return "Backward"
	case SendForward:
		return "SendForward"
	case RecvForward:
		return "RecvForward"
	case SendBackward:
		return "SendBackward"
	case RecvBackward:
		return "RecvBackward"
	default:
		return fmt.Sprintf("ActionKind(%d)", int(k))
	}
}

// IsCommunication reports whether the action is a point-to-point rendezvous.
func (k ActionKind) IsCommunication() bool {
	switch k {
	case SendForward, RecvForward, SendBackward, RecvBackward:
		return true
	default:
		return false
	}
}

// Action is a single ordered step of a rank's execution plan.
//
// MB and V carry meaning only for Forward and Backward; they are -1 for
// communication actions. ChannelID matches the counterpart action on the
// adjacent rank for communication actions and is "" for compute actions.
type Action struct {
	Kind      ActionKind
	MB        int
	V         int
	ChannelID string
}

func (a Action) String() string {
	if a.Kind == Forward || a.Kind == Backward {
		return fmt.Sprintf("%s(mb=%d,v=%d)", a.Kind, a.MB, a.V)
	}
	return fmt.Sprintf("%s(channel=%s)", a.Kind, a.ChannelID)
}

// Config is the input of a plan generator.
//
// Stages is the number of pipeline stages P (one physical rank per stage).
// VirtualStages is the number V of model chunks owned by every rank.
// MicroBatches is the number M of micro-batches.
// ActivationMemory gives the activation memory (in arbitrary units, e.g. bytes)
// retained per in-flight micro-batch for each of the P*V global stages, in
// global stage order (rank r, virtual chunk v maps to index r*V+v).
type Config struct {
	Stages           int
	VirtualStages    int
	MicroBatches     int
	ActivationMemory []int
	Strategy         Strategy
}

// GlobalStages returns P*V, the total number of global virtual stages.
func (c Config) GlobalStages() int { return c.Stages * c.VirtualStages }

// Validate checks every input invariant and returns a descriptive error for
// the first violation.
func (c Config) Validate() error {
	if c.Stages < 1 {
		return errors.New("pipeline: Stages (P) must be >= 1")
	}
	if c.VirtualStages < 1 {
		return errors.New("pipeline: VirtualStages (V) must be >= 1")
	}
	if c.MicroBatches < 1 {
		return errors.New("pipeline: MicroBatches (M) must be >= 1")
	}
	if c.MicroBatches < c.Stages {
		return fmt.Errorf("pipeline: MicroBatches M=%d must be >= Stages P=%d", c.MicroBatches, c.Stages)
	}
	switch c.Strategy {
	case GPipe, OneF1B:
		if c.VirtualStages != 1 {
			return fmt.Errorf("pipeline: strategy %s requires VirtualStages V=1, got V=%d", c.Strategy, c.VirtualStages)
		}
	case Interleaved1F1B:
		if c.VirtualStages < 2 {
			return fmt.Errorf("pipeline: strategy %s requires VirtualStages V>=2, got V=%d", c.Strategy, c.VirtualStages)
		}
	default:
		return fmt.Errorf("pipeline: unknown strategy %d", int(c.Strategy))
	}
	if len(c.ActivationMemory) != c.GlobalStages() {
		return fmt.Errorf("pipeline: ActivationMemory length %d must equal P*V=%d", len(c.ActivationMemory), c.GlobalStages())
	}
	for i, mem := range c.ActivationMemory {
		if mem < 0 {
			return fmt.Errorf("pipeline: ActivationMemory[%d] must be non-negative, got %d", i, mem)
		}
	}
	return nil
}

// activationMemory returns the per-micro-batch activation footprint of rank r's
// virtual chunk v.
func (c Config) activationMemory(r, v int) int {
	return c.ActivationMemory[r*c.VirtualStages+v]
}

// Plan is the generated execution plan for a whole pipeline.
type Plan struct {
	Config Config
	// RankActions holds the ordered action list of every rank.
	RankActions [][]Action

	// compute holds the ordered compute actions of every rank without the
	// inserted communication rendezvous; it drives the timed simulator.
	compute [][]Action
	// computeTime[r][i] is the discrete time step of compute[r][i] under the
	// generator's authoritative event timing.
	computeTime [][]int
	// generatorMakespan is the maximum compute time step across all ranks.
	generatorMakespan int
	// inFlightBound is the structural upper bound on simultaneously retained
	// activation tensors per rank for the chosen strategy.
	inFlightBound []int
}

// Makespan returns the discrete compute-step makespan assigned by the
// generator's event builder.
func (p *Plan) Makespan() int { return p.generatorMakespan }

// RankReport summarizes the simulated execution of one rank.
type RankReport struct {
	Rank             int
	PeakInFlight     int
	PeakMemory       int
	ComputeActions   int
	CommActions      int
	TheoreticalBound int
}

// SimulationReport is the output of the discrete-event validators.
type SimulationReport struct {
	DeadlockFree bool
	Dependencies bool
	MemoryBounds bool
	Makespan     int
	IdleSlots    int
	// IdleFraction is sum(per-rank idle slots) / (P * 2M): the measured
	// fraction of total rank-time spent without a compute action.
	IdleFraction float64
	// BubbleFraction is the canonical literature bubble fraction:
	// (P-1)/M for GPipe/1F1B and (P-1)/(V*M) for interleaved 1F1B.
	BubbleFraction float64
	Ranks          []RankReport
}

// TheoreticalMakespan is the closed-form discrete compute-step makespan under
// blocking-rendezvous timing:
//
//	2VM + 2(PV - 1)
//
// The 2VM term is the useful compute (M forwards and M backwards per rank per
// virtual chunk) and 2(PV-1) is the pipeline fill/drain bubble measured in
// chunk-compute steps. V == 1 recovers the classic 2M + 2(P-1) value, which is
// exact. With V >= 2 the strided virtual-stage chain adds wrap-boundary
// synchronization steps; the authoritative makespan of a concrete plan is
// available from Plan.Makespan and reproduced exactly by Plan.Simulate.
func (c Config) TheoreticalMakespan() int {
	if c.Stages == 1 {
		return 2 * c.VirtualStages * c.MicroBatches
	}
	return 2*c.VirtualStages*c.MicroBatches + 2*(c.Stages*c.VirtualStages-1)
}

// TheoreticalBubbleFraction returns the bubble fraction as simulated: the
// total number of idle rank-steps P(PV-1) divided by the total useful
// rank-compute steps P*2VM. It simplifies algebraically to (PV-1)/(2VM), and
// for V == 1 to the textbook (P-1)/(2M) bubble fraction.
func (c Config) TheoreticalBubbleFraction() float64 {
	if c.Stages == 1 {
		return 0
	}
	return float64(c.Stages*c.VirtualStages-1) / float64(2*c.VirtualStages*c.MicroBatches)
}
