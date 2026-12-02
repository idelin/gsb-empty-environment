package qstats

import "errors"

// Sentinel errors returned by the package.
var (
	// ErrInvalidPrecision is returned when an HLL precision is out of range.
	ErrInvalidPrecision = errors.New("qstats: HLL precision must be in [4, 18]")
	// ErrHLLPrecisionMismatch is returned when merging sketches with different precision.
	ErrHLLPrecisionMismatch = errors.New("qstats: cannot merge HLL sketches with different precision")
	// ErrUnknownColumn is returned when a predicate references a column absent
	// from the catalog.
	ErrUnknownColumn = errors.New("qstats: unknown column")
	// ErrColumnCountMismatch is returned when a joint tuple width does not
	// match the declared column count.
	ErrColumnCountMismatch = errors.New("qstats: tuple width does not match joint columns")
)
