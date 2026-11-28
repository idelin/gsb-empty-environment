package zero3

// Common integration aliases.  They intentionally point at the same concrete
// types so observations and hooks are interchangeable with the base names.

// ZeRO3 is an alias for Engine.
type ZeRO3 = Engine

// Zero3 is an alias for Engine.
type Zero3 = Engine

// ParameterManager is an alias for Engine.
type ParameterManager = Engine

// Zero3Manager is an alias for Engine.
type Zero3Manager = Engine

// ParameterHandle is an alias for Parameter.
type ParameterHandle = Parameter

// GradientManager is an alias for GradManager.
type GradientManager = GradManager

// ReduceBucketManager is an alias for GradManager.
type ReduceBucketManager = GradManager

// BucketManager is an alias for GradManager.
type BucketManager = GradManager

// ZeroConfig is an alias for Config.
type ZeroConfig = Config

const (
	StateNotAvailable ParamState = NOT_AVAILABLE
	StateInflight     ParamState = INFLIGHT
	StateAvailable    ParamState = AVAILABLE

	ParamStateNotAvailable ParamState = NOT_AVAILABLE
	ParamStateInflight     ParamState = INFLIGHT
	ParamStateAvailable    ParamState = AVAILABLE
)

const (
	BucketStateOpen     = BucketOpen
	BucketStateSealed   = BucketSealed
	BucketStateReducing = BucketReducing
	BucketStateReady    = BucketReady
)

// NewZero3Engine is an alias for New.
func NewZero3Engine(cfg Config) (*Engine, error) { return New(cfg) }

// NewParameterManager is an alias for New.
func NewParameterManager(cfg Config) (*Engine, error) { return New(cfg) }

// NewZero3Manager is an alias for New.
func NewZero3Manager(cfg Config) (*Engine, error) { return New(cfg) }

// NewReplicatedParam is an alias for NewParameter.
func NewReplicatedParam(name string, numel, dp int) *Parameter {
	return NewParameter(name, numel, dp)
}
