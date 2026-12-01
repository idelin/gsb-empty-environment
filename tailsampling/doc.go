// Package tailsampling implements a zero-dependency, importable tail-based
// sampling engine and memory-bounded Trace reassembly buffer for observability
// collection gateways.
//
// The engine consumes an unordered stream of Span values, aggregates them by
// TraceID and, after a configurable decisionWait window, evaluates a composite
// policy:
//
//   - traces carrying an error-status span are always kept;
//   - traces whose end-to-end duration reaches P99DurationThreshold are always
//     kept;
//   - traces matching any AttributeRule (a combination of attribute key/value
//     pairs merged across the whole trace) are always kept;
//   - every remaining trace is selected by a deterministic FNV-1a plus
//     avalanche-finalized hash of its TraceID against SamplingRatio;
//   - hash-selected traces additionally consume one token from a global
//     per-second TokenBucket quota (RateLimit). Mandatory rules bypass the
//     quota so the "must sample" guarantees never degrade.
//
// Memory safety: active pending traces are accounted with deterministic byte
// estimates. Once their total exceeds MaxMemoryBytes, the oldest pending
// traces are finalized early (in earliest-arrival order) instead of letting
// the process grow without bound. Every final verdict is stored in a
// fixed-capacity, TTL-bounded DecisionCache. Late spans for a cached kept
// decision are forwarded straight to the Sink; late spans for a cached
// dropped decision are discarded. A trace is therefore decided at most once and
// is never billed twice to the rate limiter.
//
// Time is injected through the Clock interface; FakeClock makes waiting
// windows and rate refill deterministic in tests. ProcessDue runs one decision
// scan at an explicit time and is the virtual-clock entry point; Run drives
// the same scan on a ticker for production use.
//
// Basic usage:
//
//	rec := tailsampling.NewRecorder()
//	cfg := tailsampling.DefaultConfig()
//	cfg.DecisionWait = 30 * time.Second
//	cfg.MaxMemoryBytes = 64 << 20
//	cfg.SamplingRatio = 0.1
//	cfg.P99DurationThreshold = time.Second
//	cfg.AttributeRules = []tailsampling.AttributeRule{
//	    {Name: "payment-5xx", All: map[string]any{"service.name": "payment", "http.status_code": 500}},
//	}
//	cfg.RateLimit = tailsampling.RateLimitConfig{TracesPerSecond: 1000, Burst: 2000}
//	cfg.Sink = rec
//	eng, err := tailsampling.NewEngine(cfg)
//	if err != nil { log.Fatal(err) }
//	go eng.Run(ctx)
//	// For every span received from the OTLP receiver:
//	eng.Ingest(span)
//
// The package depends only on the Go standard library.
package tailsampling
