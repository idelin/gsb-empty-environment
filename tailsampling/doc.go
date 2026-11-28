// Package tailsampling is a zero-external-dependency OpenTelemetry-style
// tail sampling engine.
//
// Traces are buffered in memory until their decision_wait window elapses.
// Processor.Tick then evaluates whole-trace policies and records the final
// verdict in one of two bounded decision caches so late-arriving spans are
// routed consistently without reopening a half trace.
//
// The engine is driven by an injectable Clock and never starts a goroutine
// or calls time.Sleep: tests and embedders advance a VirtualClock and call
// Tick/Flush explicitly.
//
// Four-state verdicts follow the strict priority
// InvertNotSampled > Sampled > InvertSampled > NotSampled. An
// InvertNotSampled verdict therefore vetoes any positive Sampled verdict,
// which is the standard mechanism for dropping health checks such as
// /healthz while retaining slow business traces.
//
// The pending trace pool is bounded by NumTraces. When the pool is full the
// least-recently-used pending trace is decided immediately from the spans
// received so far instead of being silently dropped.
package tailsampling
