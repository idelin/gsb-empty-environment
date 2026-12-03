// Package theta is the root import facade for the Theta Sketch implementation
// living in the ./theta subpackage.
//
// The canonical import path is "prescreen.local/ps-9e30909d60/theta"; this
// root package re-exports its complete API so that
// "prescreen.local/ps-9e30909d60" also works as an import path with package
// name theta.
package theta

import theta "prescreen.local/ps-9e30909d60/theta"

// Types.
type (
	Sketch   = theta.Sketch
	Option   = theta.Option
	HashFunc = theta.HashFunc
)

// Constants.
const (
	DefaultSeed = theta.DefaultSeed
	DefaultLGK  = theta.DefaultLGK
	MinLGK      = theta.MinLGK
	MaxLGK      = theta.MaxLGK
)

// Errors.
var (
	ErrInvalidLGK      = theta.ErrInvalidLGK
	ErrUnsupportedType = theta.ErrUnsupportedType
	ErrInvalidFormat   = theta.ErrInvalidFormat
)

// Constructors and hashing.
var (
	New         = theta.New
	NewChecked  = theta.NewChecked
	WithSeed    = theta.WithSeed
	WithHash    = theta.WithHash
	Hash64      = theta.Hash64
	HashString  = theta.HashString
	Unit        = theta.Unit
	SeedHash    = theta.SeedHash
	Serialize   = theta.Serialize
	Deserialize = theta.Deserialize
)

// Set algebra.
var (
	Union        = theta.Union
	Intersection = theta.Intersection
	AnotB        = theta.AnotB
	Difference   = theta.Difference
)
