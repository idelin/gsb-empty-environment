package xarscan

import "math"

// Default limits used by DefaultOptions. They are deliberately generous for
// legitimate multi-thousand-file packages while still bounding decompression
// work and memory.
const (
	DefaultMaxTOCCompressedBytes   int64 = 64 << 20  // 64 MiB
	DefaultMaxTOCUncompressedBytes int64 = 256 << 20 // 256 MiB
	DefaultMaxCompressionRatio           = 256.0
	DefaultMaxEntries              int   = 200000
	DefaultMaxFindings             int   = 2000
)

// Options configures a Scan. The zero value is usable and equivalent to
// DefaultOptions except that checksum verification stays enabled (the disable
// switches are opt-out booleans). Numeric limits equal to zero fall back to
// the defaults.
type Options struct {
	// MaxTOCCompressedBytes caps the header-declared compressed TOC length.
	MaxTOCCompressedBytes int64
	// MaxTOCUncompressedBytes caps the expanded XML TOC byte count.
	MaxTOCUncompressedBytes int64
	// MaxCompressionRatio caps uncompressed/compressed TOC size ratio.
	MaxCompressionRatio float64
	// MaxEntries caps the number of XML <file> nodes walked.
	MaxEntries int
	// MaxFindings caps the number of findings retained.
	MaxFindings int
	// DisableTOCChecksum turns off TOC self-digest verification.
	DisableTOCChecksum bool
	// DisableContentHashes turns off per-segment heap digest verification.
	DisableContentHashes bool
}

// DefaultOptions returns Options with all safety limits set to the defaults
// and all verification enabled.
func DefaultOptions() Options {
	return Options{
		MaxTOCCompressedBytes:   DefaultMaxTOCCompressedBytes,
		MaxTOCUncompressedBytes: DefaultMaxTOCUncompressedBytes,
		MaxCompressionRatio:     DefaultMaxCompressionRatio,
		MaxEntries:              DefaultMaxEntries,
		MaxFindings:             DefaultMaxFindings,
	}
}

// withDefaults fills zero numeric fields with defaults and clamps nonsensical
// values. It returns a normalized copy.
func (o Options) withDefaults() Options {
	if o.MaxTOCCompressedBytes <= 0 {
		o.MaxTOCCompressedBytes = DefaultMaxTOCCompressedBytes
	}
	if o.MaxTOCUncompressedBytes <= 0 {
		o.MaxTOCUncompressedBytes = DefaultMaxTOCUncompressedBytes
	}
	if o.MaxCompressionRatio <= 0 || math.IsNaN(o.MaxCompressionRatio) {
		o.MaxCompressionRatio = DefaultMaxCompressionRatio
	}
	if o.MaxEntries <= 0 {
		o.MaxEntries = DefaultMaxEntries
	}
	if o.MaxFindings <= 0 {
		o.MaxFindings = DefaultMaxFindings
	}
	// Hard upper bound so a caller-supplied limit cannot make internal size
	// arithmetic overflow when adding a one-byte probe.
	if o.MaxTOCUncompressedBytes > math.MaxInt64-1 {
		o.MaxTOCUncompressedBytes = math.MaxInt64 - 1
	}
	return o
}
