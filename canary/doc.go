// Package canary is a zero-dependency canary progressive-delivery
// controller. It combines a declarative stage table, a traffic-weight
// state machine and automatic statistical rollout decisions suitable for
// continuous-delivery pipelines.
//
// # State machine
//
// A Controller moves through Initializing -> Warming -> Analyzing for
// every stage. A passing window switches to Promoting and either enters
// the next stage or reaches Completed. Weak evidence keeps the controller
// in Analyzing until MaxAnalyzeDuration, after which it goes Paused for
// human intervention. A failed hard guardrail or configured soft action
// switches to RollingBack and then Aborted, latching the canary weight
// at zero and rejecting every subsequent progress event as stale.
//
// # Statistics
//
// Distribution metrics use a one-sided Mann-Whitney U test with average
// ranks and full tie correction. Small pooled samples (N <= 30) support
// exact rank-sum enumeration; larger samples use the tie-corrected
// normal approximation. Error-rate metrics use a pooled two-sample
// proportion Z test, or an exact hypergeometric upper tail
// (Fisher's "greater" test) when UseExact is set.
//
// # Determinism
//
// Time is injected through the Clock interface and all randomness lives
// in the caller's samples, so replaying the same clock/sample script
// produces the identical event stream.
package canary
