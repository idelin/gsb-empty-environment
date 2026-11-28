package zero3

import "errors"

var (
	// ErrInvalidConfig reports an impossible configuration value.
	ErrInvalidConfig = errors.New("zero3: invalid configuration")
	// ErrUnknownParameter reports a parameter that was never registered.
	ErrUnknownParameter = errors.New("zero3: unknown parameter")
	// ErrUnknownLayer reports a layer that was never registered.
	ErrUnknownLayer = errors.New("zero3: unknown layer")
	// ErrDuplicateParameter reports a duplicate parameter registration.
	ErrDuplicateParameter = errors.New("zero3: duplicate parameter")
	// ErrDuplicateLayer reports a duplicate layer registration.
	ErrDuplicateLayer = errors.New("zero3: duplicate layer")
	// ErrLiveParameterBudget reports that a required AllGather cannot fit
	// under max_live_parameters without evicting an active or in-flight
	// parameter.
	ErrLiveParameterBudget = errors.New("zero3: live parameter budget exhausted")
	// ErrParameterNotAvailable reports use of a parameter without a live full
	// copy.
	ErrParameterNotAvailable = errors.New("zero3: parameter is not available")
	// ErrParameterInUse reports a direct Partition attempt on a parameter that
	// is active, prefetched, or still gathering.
	ErrParameterInUse = errors.New("zero3: parameter is still in use")
	// ErrGradientSize reports a gradient whose length differs from Numel.
	ErrGradientSize = errors.New("zero3: gradient length mismatch")
	// ErrIncompleteReduction reports a verification attempt before all ranks
	// completed the optimizer step.
	ErrIncompleteReduction = errors.New("zero3: gradient step is incomplete")
	// ErrVerification reports a numerical or lifecycle conservation failure.
	ErrVerification = errors.New("zero3: verification failed")
)
