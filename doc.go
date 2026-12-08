// Package openmetrics implements a dependency-free incremental state machine
// for the OpenMetrics text exposition format.
//
// Use NewParser and call Feed with transport byte slices. Complete samples,
// metadata declarations, and line diagnostics are returned from Feed/Finish
// or delivered through WithSampleHandler, WithMetadataHandler, and
// WithLineErrorHandler. ParseBytes is the convenient whole-document entry
// point and is primarily useful for offline parsing and equivalence checks.
//
// The parser keeps only the current physical line (bounded by
// WithMaxLineBytes, default 16 KiB) and one active metric-family declaration;
// it does not retain the parsed sample stream.
package openmetrics
