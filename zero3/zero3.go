package zero3

import base "prescreen.local/ps-e3f09bacce"

type (
	Engine              = base.Engine
	ZeRO3               = base.ZeRO3
	Zero3               = base.Zero3
	ParameterManager    = base.ParameterManager
	Zero3Manager        = base.Zero3Manager
	Config              = base.Config
	ZeroConfig          = base.ZeroConfig
	Parameter           = base.Parameter
	ParameterHandle     = base.ParameterHandle
	ParamSpec           = base.ParamSpec
	ParameterSpec       = base.ParameterSpec
	ParamState          = base.ParamState
	ParameterState      = base.ParameterState
	Shard               = base.Shard
	Layer               = base.Layer
	GradManager         = base.GradManager
	GradientManager     = base.GradientManager
	ReduceBucketManager = base.ReduceBucketManager
	BucketManager       = base.BucketManager
	Gradients           = base.Gradients
	ReduceBucket        = base.ReduceBucket
	BucketEntry         = base.BucketEntry
	BucketState         = base.BucketState
	DPGradientGroup     = base.DPGradientGroup
	DPGroup             = base.DPGroup
	MicroStepResult     = base.MicroStepResult
	VerificationReport  = base.VerificationReport
	EngineStats         = base.EngineStats
	Event               = base.Event
	EventType           = base.EventType
	Phase               = base.Phase
	HookKind            = base.HookKind
)

const (
	NOT_AVAILABLE = base.NOT_AVAILABLE
	INFLIGHT      = base.INFLIGHT
	AVAILABLE     = base.AVAILABLE

	NotAvailable = base.NotAvailable
	InFlight     = base.InFlight
	Inflight     = base.Inflight
	Available    = base.Available

	StateNotAvailable = base.StateNotAvailable
	StateInflight     = base.StateInflight
	StateAvailable    = base.StateAvailable

	ParamStateNotAvailable = base.ParamStateNotAvailable
	ParamStateInflight     = base.ParamStateInflight
	ParamStateAvailable    = base.ParamStateAvailable

	PhaseForward  = base.PhaseForward
	PhaseBackward = base.PhaseBackward

	PreHookKind  = base.PreHookKind
	PostHookKind = base.PostHookKind

	BucketOpen     = base.BucketOpen
	BucketSealed   = base.BucketSealed
	BucketReducing = base.BucketReducing
	BucketReady    = base.BucketReady

	BucketStateOpen     = base.BucketStateOpen
	BucketStateSealed   = base.BucketStateSealed
	BucketStateReducing = base.BucketStateReducing
	BucketStateReady    = base.BucketStateReady

	EventAllGather = base.EventAllGather
	EventAvailable = base.EventAvailable
	EventPartition = base.EventPartition
	EventPrefetch  = base.EventPrefetch
	EventEvict     = base.EventEvict
	EventAcquire   = base.EventAcquire
	EventRollback  = base.EventRollback
)

var (
	ErrInvalidConfig         = base.ErrInvalidConfig
	ErrUnknownParameter      = base.ErrUnknownParameter
	ErrUnknownLayer          = base.ErrUnknownLayer
	ErrDuplicateParameter    = base.ErrDuplicateParameter
	ErrDuplicateLayer        = base.ErrDuplicateLayer
	ErrLiveParameterBudget   = base.ErrLiveParameterBudget
	ErrParameterNotAvailable = base.ErrParameterNotAvailable
	ErrParameterInUse        = base.ErrParameterInUse
	ErrGradientSize          = base.ErrGradientSize
	ErrIncompleteReduction   = base.ErrIncompleteReduction
	ErrVerification          = base.ErrVerification
)

func New(cfg Config) (*Engine, error)                    { return base.New(cfg) }
func NewEngine(cfg Config) (*Engine, error)              { return base.NewEngine(cfg) }
func NewZeRO3(cfg Config) (*Engine, error)               { return base.NewZeRO3(cfg) }
func NewZero3Engine(cfg Config) (*Engine, error)         { return base.NewZero3Engine(cfg) }
func NewParameterManager(cfg Config) (*Engine, error)    { return base.NewParameterManager(cfg) }
func NewZero3Manager(cfg Config) (*Engine, error)        { return base.NewZero3Manager(cfg) }
func NewWithRank(cfg Config, rank int) (*Engine, error)  { return base.NewWithRank(cfg, rank) }
func NewParameter(name string, numel, dp int) *Parameter { return base.NewParameter(name, numel, dp) }
func NewReplicatedParam(name string, numel, dp int) *Parameter {
	return base.NewReplicatedParam(name, numel, dp)
}
func NewGradManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return base.NewGradManager(cfg, specs)
}
func NewGradientManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return base.NewGradientManager(cfg, specs)
}
func NewReduceBucketManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return base.NewReduceBucketManager(cfg, specs)
}
func NewBucketManager(cfg Config, specs []ParamSpec) (*GradManager, error) {
	return base.NewBucketManager(cfg, specs)
}
func NewGradManagerForRank(cfg Config, rank int, specs []ParamSpec, group *DPGradientGroup) (*GradManager, error) {
	return base.NewGradManagerForRank(cfg, rank, specs, group)
}
func NewDPGradientGroup(cfg Config, specs []ParamSpec) (*DPGradientGroup, error) {
	return base.NewDPGradientGroup(cfg, specs)
}
func NewDPGroup(cfg Config, specs []ParamSpec) (*DPGradientGroup, error) {
	return base.NewDPGroup(cfg, specs)
}
func NewDPSimulation(cfg Config, specs []ParamSpec) (*DPGroup, error) {
	return base.NewDPSimulation(cfg, specs)
}
func NewDPGroupWithEngines(cfg Config, specs []ParamSpec) (*DPGroup, error) {
	return base.NewDPGroupWithEngines(cfg, specs)
}
func Partition(numel, dp int) []Shard { return base.Partition(numel, dp) }
func RunDPStep(cfg Config, specs []ParamSpec, perRank []Gradients) (*VerificationReport, error) {
	return base.RunDPStep(cfg, specs, perRank)
}
func RunDPAccumulation(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	return base.RunDPAccumulation(cfg, specs, steps)
}
func VerifyDPNumerics(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	return base.VerifyDPNumerics(cfg, specs, steps)
}
func VerifyNumericalConservation(cfg Config, specs []ParamSpec, steps [][]Gradients) (*VerificationReport, error) {
	return base.VerifyNumericalConservation(cfg, specs, steps)
}
func RunConservationStep(cfg Config, specs []ParamSpec, perRank []Gradients) (*VerificationReport, error) {
	return base.RunConservationStep(cfg, specs, perRank)
}
